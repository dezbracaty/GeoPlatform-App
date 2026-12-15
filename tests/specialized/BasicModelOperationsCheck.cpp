#include "ApplicationModuleRegistration.hpp"
#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"
#include "ModelScaleWidgetDB.hpp"
#include "CameraDB.hpp"
#include "WindowDB.hpp"
#include "ViewportCoordinateSystem.hpp"
#include "InteractionRuntime.hpp"
#include "PickService.hpp"
#include "SelectionBridge.hpp"
#include "TestModelGraphFixture.hpp"
#include "TransactionManager.hpp"
#include "TransDBSerialization.hpp"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace {
using Triangle = std::array<Eigen::Vector3d, 3>;
using Mesh = std::vector<Triangle>;
using Points = std::multiset<std::array<long long, 3>>;
constexpr double coordinateTolerance = 1e-4;

void traceStage(const char* stage) {
    using namespace std::chrono;
    static const auto started = steady_clock::now();
    const auto elapsed = duration_cast<milliseconds>(steady_clock::now() - started).count();
    const auto epoch = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "BasicModelOperationsCheck epoch_ms=%lld elapsed_ms=%lld stage=%s\n",
                 static_cast<long long>(epoch), static_cast<long long>(elapsed), stage);
    std::fflush(stderr);
}

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot open fixture: " + path.toStdString());
    return file.readAll();
}

QJsonObject readJson(const QString& path) {
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(readFile(path), &error);
    require(error.error == QJsonParseError::NoError && document.isObject(), "Invalid fixture JSON");
    return document.object();
}

Eigen::Vector3d vector(const QJsonValue& value) {
    const auto array = value.toArray();
    require(array.size() == 3, "Expected three coordinates");
    return {array[0].toDouble(), array[1].toDouble(), array[2].toDouble()};
}

// Read these repository-owned ASCII fixtures in their source coordinates.
// This prepares the oracle's identity-transform precondition; it does not test
// file.import, whose centering and bed placement have separate acceptance.
std::vector<GeomTriangle> sourceTriangles(const QString& path) {
    const QString text = QString::fromUtf8(readFile(path));
    QRegularExpression pattern(R"(\bvertex\s+(\S+)\s+(\S+)\s+(\S+))");
    auto matches = pattern.globalMatch(text);
    std::vector<Vector3> vertices;
    while (matches.hasNext()) {
        const auto match = matches.next();
        vertices.emplace_back(match.captured(1).toFloat(), match.captured(2).toFloat(),
                              match.captured(3).toFloat());
    }
    require(!vertices.empty() && vertices.size() % 3 == 0, "Invalid ASCII mesh fixture");
    std::vector<GeomTriangle> triangles;
    for (std::size_t i = 0; i < vertices.size(); i += 3) {
        triangles.emplace_back(vertices[i], vertices[i + 1], vertices[i + 2]);
    }
    return triangles;
}

Mesh worldMesh(DBInstanceID id) {
    const auto instance = DocumentManager::instance()->getDB<ModelInstanceDB>(id);
    require(instance && instance->isValid(), "Invalid relation-backed model instance");
    Mesh mesh;
    for (const auto& part : instance->parts()) {
        const auto geometry = part->geometry()->read();
        require(static_cast<bool>(geometry), "Missing model geometry");
        auto& data = const_cast<vtkPolyData&>(geometry.polyData());
        const Eigen::Matrix4d matrix =
            (instance->getTransformMatrix() * part->getLocalTransform().getMatrix()).cast<double>();
        for (vtkIdType cell = 0; cell < data.GetNumberOfCells(); ++cell) {
            vtkIdType count = 0;
            const vtkIdType* ids = nullptr;
            data.GetCellPoints(cell, count, ids);
            require(count == 3, "Non-triangle model geometry");
            Triangle triangle;
            for (int corner = 0; corner < 3; ++corner) {
                double point[3];
                data.GetPoint(ids[corner], point);
                triangle[corner] = (matrix * Eigen::Vector4d(point[0], point[1], point[2], 1)).head<3>();
            }
            mesh.push_back(triangle);
        }
    }
    require(!mesh.empty(), "Empty model mesh");
    return mesh;
}

Points points(const Mesh& mesh) {
    Points result;
    for (const auto& triangle : mesh) for (const auto& vertex : triangle) {
        require(vertex.allFinite(), "Non-finite world vertex");
        result.insert({std::llround(vertex.x() / coordinateTolerance),
                       std::llround(vertex.y() / coordinateTolerance),
                       std::llround(vertex.z() / coordinateTolerance)});
    }
    return result;
}

void invoke(const QString& action, QVariantMap params = {}) {
    const auto receipt = ActionManager::getInstance()->invokeActionByAI(action, params);
    require(receipt.value("success").toBool() && receipt.value("status") == "completed",
            "Action failed: " + QJsonDocument(QJsonObject::fromVariantMap(receipt)).toJson().toStdString());
}

using State = std::map<qlonglong, trans::SerializedState>;
State graphState(const TestModelGraphFixture& graph) {
    State result;
    for (auto id : {graph.object->getDBInstanceID(), graph.part->getDBInstanceID(),
                    graph.geometry->getDBInstanceID(), graph.material->getDBInstanceID(),
                    graph.instance->getDBInstanceID()}) {
        const auto object = DocumentManager::instance()->getDBInstance(id);
        require(static_cast<bool>(object), "Missing graph object");
        result.emplace(id.getValue(), trans::serializeState(*object));
    }
    return result;
}

struct Fixture {
    TestModelGraphFixture subject, control;
    std::vector<GeomTriangle> source;
    explicit Fixture(const QString& path, bool group = false) : source(sourceTriangles(path)) {
        TransactionGuard setup("Basic operation fixture");
        auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(200);
        definition->setHeight(200);
        definition->setPrintableArea({{0, 0}, {200, 0}, {200, 200}, {0, 200}});
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        subject = createTestModelGraph(source, "subject");
        control = createTestModelGraph(group ? source : testModelTriangle(), "control");
        require(subject && control, "Cannot prepare model graphs");
        subject.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        control.instance->setPosition(group ? Vector3(50, 0, 15) : Vector3(400, 400, 0));
        if (group) control.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        setup.commit();
        TransactionManager::instance().clear();
    }
};

std::pair<QString, QVariantMap> operation(const QString& id) {
    if (id == "translate") return {"model.translate", {{"dx", 10}, {"dy", -5}, {"dz", 7}}};
    if (id.startsWith("rotate-")) return {"model.rotate", {{"axis", id.mid(7, 1)}, {"angleDeg", 90}}};
    if (id == "scale-uniform-2") return {"model.scale", {{"factor", 2}}};
    if (id == "scale-axis") return {"model.scale", {{"sx", 2}, {"sy", 1}, {"sz", 0.5}}};
    if (id.startsWith("mirror-")) return {"model.mirror", {{"axis", id.right(1)}}};
    if (id == "align-to-bed") return {"align.to_bed", {}};
    if (id == "center-xy") return {"align.center", {{"mode", "xy"}}};
    if (id == "smart-place") return {"align.smart", {}};
    throw std::runtime_error("Unknown operation oracle");
}

void checkOracle(const Fixture& fixture, const QJsonObject& oracle) {
    const auto actual = worldMesh(fixture.subject.instance->getDBInstanceID());
    Eigen::Vector3d minimum = actual.front()[0], maximum = minimum;
    double volume = 0;
    for (const auto& triangle : actual) {
        for (const auto& vertex : triangle) {
            minimum = minimum.cwiseMin(vertex);
            maximum = maximum.cwiseMax(vertex);
        }
        volume += triangle[0].dot(triangle[1].cross(triangle[2])) / 6.0;
    }
    const auto bounds = oracle["expectedBoundsMm"].toObject();
    require((minimum - vector(bounds["min"])).cwiseAbs().maxCoeff() <= coordinateTolerance,
            "World minimum differs from independent JSON oracle");
    require((maximum - vector(bounds["max"])).cwiseAbs().maxCoeff() <= coordinateTolerance,
            "World maximum differs from independent JSON oracle");
    require((maximum - minimum - vector(oracle["expectedDimensionsMm"])).cwiseAbs().maxCoeff() <= coordinateTolerance,
            "Dimensions differ from independent JSON oracle");
    const double expectedVolume = oracle["expectedVolumeMm3"].toDouble();
    // Stored transforms use float; allow a small relative roundoff as well as
    // the reference's absolute volume tolerance. Signed volume checks winding.
    require(std::abs(volume - expectedVolume) <= std::max(0.001, expectedVolume * 1e-6),
            "Signed volume or winding differs from independent JSON oracle");
    const auto worldBounds = fixture.subject.instance->worldBounds();
    require(worldBounds.valid &&
            (minimum - Eigen::Vector3d(worldBounds.min.x, worldBounds.min.y, worldBounds.min.z)).norm() < coordinateTolerance &&
            (maximum - Eigen::Vector3d(worldBounds.max.x, worldBounds.max.y, worldBounds.max.z)).norm() < coordinateTolerance,
            "DB bounds differ from actual world geometry");
    const auto values = oracle["matrixRowMajor"].toArray();
    require(values.size() == 16, "Missing oracle matrix");
    Eigen::Matrix4d matrix;
    for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) matrix(row, col) = values[row * 4 + col].toDouble();
    Mesh expected;
    for (const auto& triangle : fixture.source) {
        Triangle transformed;
        const Vector3 vertices[]{triangle.vertex1, triangle.vertex2, triangle.vertex3};
        for (int i = 0; i < 3; ++i) transformed[i] =
            (matrix * Eigen::Vector4d(vertices[i].x, vertices[i].y, vertices[i].z, 1)).head<3>();
        expected.push_back(transformed);
    }
    require(points(actual) == points(expected), "World vertices differ from independent reference transform");
}

void numericCase(const QJsonObject& oracle, const QString& path) {
    traceStage("numeric-fixture.begin");
    Fixture fixture(path);
    traceStage("numeric-fixture.end");
    const auto id = fixture.subject.instance->getDBInstanceID();
    const auto original = trans::serializeState(*fixture.subject.instance);
    const auto originalMesh = points(worldMesh(id));
    const auto control = graphState(fixture.control);
    const auto controlMesh = points(worldMesh(fixture.control.instance->getDBInstanceID()));
    auto [action, params] = operation(oracle["id"].toString());
    params.insert("modelId", id.getValue());
    traceStage("numeric-action.begin");
    invoke(action, params);
    traceStage("numeric-action.end");
    traceStage("numeric-oracle.begin");
    checkOracle(fixture, oracle);
    traceStage("numeric-oracle.end");
    const auto edited = trans::serializeState(*fixture.subject.instance);
    auto& history = TransactionManager::instance();
    require(history.getUndoStackSize() == 1 && history.getRedoStackSize() == 0,
            "One business operation did not produce exactly one history entry (undo=" +
            std::to_string(history.getUndoStackSize()) + ", redo=" +
            std::to_string(history.getRedoStackSize()) + ")");
    traceStage("numeric-undo.begin");
    invoke("edit.undo");
    require(trans::serializeState(*fixture.subject.instance) == original && points(worldMesh(id)) == originalMesh &&
            history.getUndoStackSize() == 0 && history.getRedoStackSize() == 1,
            "Undo did not restore original model data and geometry");
    traceStage("numeric-undo.end");
    traceStage("numeric-redo.begin");
    invoke("edit.redo");
    require(trans::serializeState(*fixture.subject.instance) == edited &&
            history.getUndoStackSize() == 1 && history.getRedoStackSize() == 0,
            "Redo did not restore edited model state");
    traceStage("numeric-redo-oracle.begin");
    checkOracle(fixture, oracle);
    traceStage("numeric-redo-oracle.end");
    traceStage("numeric-redo.end");
    traceStage("numeric-control-check.begin");
    require(graphState(fixture.control) == control && points(worldMesh(fixture.control.instance->getDBInstanceID())) == controlMesh,
            "Operation or history modified the unselected control graph");
    require(DocumentManager::instance()->getDBInstancesByType(TypeID::MODEL_INSTANCE_DB).size() == 2,
            "Operation unexpectedly changed instance count");
    if (oracle["id"].toString().startsWith("mirror-")) {
        traceStage("numeric-second-mirror.begin");
        invoke(action, params);
        require(points(worldMesh(id)) == originalMesh, "Mirroring twice did not restore the original shape");
        traceStage("numeric-second-mirror.end");
    }
    traceStage("numeric-control-check.end");
}

void smartPlaceGroup(const QString& path) {
    Fixture fixture(path, true);
    const auto first = fixture.subject.instance->getDBInstanceID();
    const auto second = fixture.control.instance->getDBInstanceID();
    const auto initialFirst = trans::serializeState(*fixture.subject.instance);
    const auto initialSecond = trans::serializeState(*fixture.control.instance);
    const auto initialFirstMesh = points(worldMesh(first));
    const auto initialSecondMesh = points(worldMesh(second));
    invoke("align.smart", {{"modelIds", QVariantList{first.getValue(), second.getValue()}}});
    // Offset boxes have combined source bounds (-15,5,7)-(55,35,62).
    // Centering XY at (100,100) and placing the lowest face at Z=0 means
    // exactly the same (80,80,-7) translation for both instances.
    const auto check = [&] {
        require(fixture.subject.instance->getPosition() == Vector3(80, 80, -7) &&
                fixture.control.instance->getPosition() == Vector3(130, 80, 8),
                "Smart Place changed group spacing or used the wrong group center/base");
        const auto a = fixture.subject.instance->worldBounds();
        const auto b = fixture.control.instance->worldBounds();
        require(a.valid && b.valid && a.min == Vector3(65, 85, 0) &&
                a.max == Vector3(85, 115, 40) && b.min == Vector3(115, 85, 15) &&
                b.max == Vector3(135, 115, 55), "Smart Place group bounds are incorrect");
    };
    check();
    auto& history = TransactionManager::instance();
    require(history.getUndoStackSize() == 1, "Smart Place group was split across history entries");
    invoke("edit.undo");
    require(trans::serializeState(*fixture.subject.instance) == initialFirst &&
            trans::serializeState(*fixture.control.instance) == initialSecond &&
            points(worldMesh(first)) == initialFirstMesh && points(worldMesh(second)) == initialSecondMesh,
            "One Undo did not restore the whole Smart Place group");
    invoke("edit.redo");
    check();
}

void compoundTransforms(const QString& path) {
    Fixture fixture(path);
    const auto id = fixture.subject.instance->getDBInstanceID();
    const auto control = graphState(fixture.control);
    const auto controlMesh = points(worldMesh(fixture.control.instance->getDBInstanceID()));
    auto& history = TransactionManager::instance();
    Eigen::Matrix4d expected = Eigen::Matrix4d::Identity();
    std::vector<trans::SerializedState> checkpoints{trans::serializeState(*fixture.subject.instance)};
    const auto check = [&] {
        require((fixture.subject.instance->getTransformMatrix().cast<double>() - expected).cwiseAbs().maxCoeff() < coordinateTolerance,
                "Compound transform differs from independent matrix composition");
        Eigen::Vector3d low = Eigen::Vector3d::Constant(std::numeric_limits<double>::max());
        Eigen::Vector3d high = -low;
        for (const auto& triangle : fixture.source)
            for (const auto& vertex : {triangle.vertex1, triangle.vertex2, triangle.vertex3}) {
                const Eigen::Vector3d point = (expected * Eigen::Vector4d(vertex.x,vertex.y,vertex.z,1)).head<3>();
                low = low.cwiseMin(point); high = high.cwiseMax(point);
            }
        const auto bounds = fixture.subject.instance->worldBounds();
        require(bounds.valid && (low-Eigen::Vector3d(bounds.min.x,bounds.min.y,bounds.min.z)).norm()<coordinateTolerance &&
                (high-Eigen::Vector3d(bounds.max.x,bounds.max.y,bounds.max.z)).norm()<coordinateTolerance,
                "Compound transform left stale world bounds");
        require(graphState(fixture.control)==control && points(worldMesh(fixture.control.instance->getDBInstanceID()))==controlMesh,
                "Compound transforms changed the unselected control");
    };
    for (int round=0; round<4; ++round) {
        const double sign=round%2 ? -1 : 1;
        invoke("model.translate", {{"modelIds",QVariantList{id.getValue(),id.getValue()}},{"dx",7*sign},{"dy",-3*sign},{"dz",2}});
        expected.block<3,1>(0,3)+=Eigen::Vector3d(7*sign,-3*sign,2); check();
        checkpoints.push_back(trans::serializeState(*fixture.subject.instance));
        const char* axis=round%3==0?"x":round%3==1?"y":"z";
        invoke("model.rotate", {{"modelId",id.getValue()},{"axis",axis},{"angleDeg",30*sign}});
        Eigen::Matrix4d rotation=Eigen::Matrix4d::Identity();
        const Eigen::Vector3d unit=round%3==0?Eigen::Vector3d::UnitX():round%3==1?Eigen::Vector3d::UnitY():Eigen::Vector3d::UnitZ();
        rotation.block<3,3>(0,0)=Eigen::AngleAxisd(30*sign*std::acos(-1.)/180.,unit).toRotationMatrix();
        // ActorDB::rotateX/Y/Z declares world-axis rotation about the instance
        // origin: rotate the linear part, but retain its world translation.
        expected.block<3,3>(0,0)=(rotation.block<3,3>(0,0)*expected.block<3,3>(0,0)).eval();
        check(); checkpoints.push_back(trans::serializeState(*fixture.subject.instance));
        invoke("model.scale", {{"modelId",id.getValue()},{"sx",1.25},{"sy",0.8},{"sz",1.1}});
        Eigen::Matrix4d scale=Eigen::Matrix4d::Identity(); scale(0,0)=1.25;scale(1,1)=.8;scale(2,2)=1.1;
        expected=expected*scale; check(); checkpoints.push_back(trans::serializeState(*fixture.subject.instance));
        require(history.getUndoStackSize()==checkpoints.size()-1,"Compound edit history contains extra entries");
    }
    for (size_t i=checkpoints.size()-1;i>0;--i) {
        invoke("edit.undo");
        require(trans::serializeState(*fixture.subject.instance)==checkpoints[i-1],"Compound undo checkpoint mismatch");
    }
    for (size_t i=1;i<checkpoints.size();++i) {
        invoke("edit.redo");
        require(trans::serializeState(*fixture.subject.instance)==checkpoints[i],"Compound redo checkpoint mismatch");
    }
    check();
    invoke("edit.undo"); invoke("model.translate",{{"modelId",id.getValue()},{"dx",-5}});
    require(history.getRedoStackSize()==0,"New compound edit retained an obsolete redo branch");
    const auto branch=trans::serializeState(*fixture.subject.instance);
    invoke("edit.redo"); require(trans::serializeState(*fixture.subject.instance)==branch,"Redo resurrected old compound branch");
    const auto controlId=fixture.control.instance->getDBInstanceID();
    const auto beforeGroupControl=graphState(fixture.control);
    const Vector3 beforePosition=fixture.subject.instance->getPosition();
    const Vector3 beforeControlPosition=fixture.control.instance->getPosition();
    invoke("model.translate",{{"modelIds",QVariantList{id.getValue(),controlId.getValue(),id.getValue()}},
        {"dx",3},{"dy",-2},{"dz",4}});
    require(fixture.subject.instance->getPosition()==beforePosition+Vector3(3,-2,4) &&
            fixture.control.instance->getPosition()==beforeControlPosition+Vector3(3,-2,4),
            "Multi-target translation missed an instance or applied duplicate ids twice");
    invoke("edit.undo");
    require(trans::serializeState(*fixture.subject.instance)==branch && graphState(fixture.control)==beforeGroupControl,
            "Multi-target undo failed to restore both instance graphs");
}

void toolLifecycle(const QString& path) {
    Fixture fixture(path);
    const auto id=fixture.subject.instance->getDBInstanceID();
    const auto original=graphState(fixture.subject);
    auto* actions=ActionManager::getInstance();
    invoke("model.translate",{{"modelId",id.getValue()},{"dx",1}});
    invoke("edit.undo");
    for (const char* action : {"model.translate","model.rotate","model.scale","model.translate"}) {
        require(actions->triggerAction(action,{{"modelId",id.getValue()}}),"Cannot activate transform tool");
        require(graphState(fixture.subject)==original,"Opening a transform tool modified model data");
    }
    QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
    require(actions->onKeyPressEvent(&escape),"Transform tool did not consume Escape");
    require(graphState(fixture.subject)==original,"Closing transform tools modified model data");
    for (auto type : {TypeID::MODEL_TRANSLATE_WIDGET_DB,TypeID::MODEL_ORIENTATION_WIDGET_DB,TypeID::MODEL_SCALE_WIDGET_DB})
        require(DocumentManager::instance()->getDBInstancesByType(type).empty(),"Transform tool left an orphan widget");
    require(TransactionManager::instance().getUndoStackSize()==0,"Opening/closing transform tools polluted business undo history");
    require(TransactionManager::instance().getRedoStackSize()==1,"Opening/closing transform tools erased a pending redo branch");
    // Tool projections must neither replace an unrelated caller's transaction
    // nor leave queued notifications pointing at a deleted widget.
    for (const char* action : {"model.translate","model.rotate","model.scale"}) {
        TransactionGuard external("Unrelated material edit during tool lifecycle");
        fixture.subject.material->setAmbient(.42f);
        require(actions->triggerAction(action,{{"modelId",id.getValue()}}),"Cannot activate tool inside external transaction");
        actions->deactivateActiveHandler();
        require(TransactionManager::instance().isInTransaction(),"Tool lifecycle replaced the external transaction");
        external.rollback();
        require(graphState(fixture.subject)==original,"Tool lifecycle committed the unrelated material edit");
        for (auto type : {TypeID::MODEL_TRANSLATE_WIDGET_DB,TypeID::MODEL_ORIENTATION_WIDGET_DB,TypeID::MODEL_SCALE_WIDGET_DB})
            require(DocumentManager::instance()->getDBInstancesByType(type).empty(),"External rollback resurrected a deleted transform widget");
    }
    require(TransactionManager::instance().getRedoStackSize()==1,"Tool lifecycle consumed the external redo branch");
}

// Supplies only the picked part. Projection, input handling, DB edits and history
// are production code; actual renderer picking is covered by the App Journal.
class ScalePartPick final : public GPlatform::Rendering::IRenderPickCapability {
public:
    DBInstanceID widgetId;
    DBInstanceID viewId;
    int part = 0;
    GPlatform::Rendering::PickFeatures capabilities() const noexcept override {
        using namespace GPlatform::Rendering;
        return pickFeature(PickFeature::Object) | pickFeature(PickFeature::SubTarget);
    }
    void requestPick(const GPlatform::Rendering::RenderPickRequest& request) override {
        GPlatform::Rendering::RenderPickResult result;
        result.requestId = request.requestId;
        result.windowId = viewId;
        result.status = GPlatform::Rendering::PickStatus::Hit;
        result.payload.objectId = widgetId;
        result.payload.subTarget = part;
        emit pickCompleted(result);
    }
    void cancelPick(std::uint64_t) override {}
};

void worldScaleFrame(const QString& path) {
    Fixture fixture(path);
    const auto actor = fixture.subject.instance;
    const auto control = graphState(fixture.control);
    const auto sourceMesh = trans::serializeState(*fixture.subject.geometry);
    auto* actions = ActionManager::getInstance();
    auto& history = TransactionManager::instance();
    auto view = trans::TransDB::create<WindowDB>();
    auto camera = trans::TransDB::create<CameraDB>();
    DocumentManager::instance()->registerDBInstance(view, TypeID::WINDOW_DB);
    require(view->bindCameraId(camera->getDBInstanceID()), "Cannot bind scale test camera");
    view->getCoordinateSystem()->setLogicalViewportSize({8000,6000});
    auto pick = std::make_shared<ScalePartPick>();
    pick->viewId = view->getDBInstanceID();
    GPlatform::Rendering::RenderViewAttachment attachment;
    attachment.viewId = view->getDBInstanceID();
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(8000,6000);
    attachment.pickCapability = pick;
    interactionPickService().attachRenderView(attachment);
    const auto detach = qScopeGuard([&] { interactionPickService().detachRenderView(attachment.viewId,1); });
    const auto send = [&](QEvent::Type type, const Vector3& world, Qt::KeyboardModifiers mods) {
        const auto screen = view->getCoordinateSystem()->worldToScreen(world);
        QPointF point(std::round(screen.x),std::round(screen.y));
        QMouseEvent event(type,point,point,point,
            type==QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type==QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,mods);
        MouseInputEvent input{std::uint64_t(view->getDBInstanceID().getValue()),&event};
        const bool handled = type==QEvent::MouseButtonPress ? actions->onMousePressEvent(input) :
            type==QEvent::MouseButtonRelease ? actions->onMouseReleaseEvent(input) : actions->onMouseMoveEvent(input);
        require(handled,"Scale handler did not consume test input");
    };
    for (int poseIndex=0; poseIndex<6; ++poseIndex) {
        Transform pose;
        if (poseIndex!=1) pose.rotateX(45);
        if (poseIndex!=0) pose.rotateY(45);
        if (poseIndex>=3) pose.scale(poseIndex==4 ? -1.3f : 1.3f,.7f,1.8f);
        if (poseIndex==5) pose.getMatrix().row(0) *= 1.2f; // Existing world-scaled affine pose.
        pose.setPosition({100,100,50});
        {
            TransactionGuard setup("Rotated world scale frame fixture");
            actor->setTransform(pose);
            auto position = actor->getPosition();
            position.z -= actor->worldBounds().min.z;
            actor->setPosition(position);
        }
        history.clear();
        const auto original = trans::serializeState(*actor);
        require(actions->triggerAction("model.scale",{{"modelId",actor->getDBInstanceID().getValue()}}),"Cannot open rotated scale widget");
        const auto widgets = DocumentManager::instance()->getDBInstancesByType(TypeID::MODEL_SCALE_WIDGET_DB);
        require(widgets.size()==1,"Expected one rotated scale widget");
        auto widget = std::dynamic_pointer_cast<ModelScaleWidgetDB>(widgets.front());
        require(bool(widget),"Scale widget has incorrect DB type");
        const auto bounds = actor->worldBounds();
        for (const int part : {0,1,2,3,4,6,7,8,9}) {
            const auto point = widget->grabberWorldPosition(part);
            require(std::abs(point.z-bounds.min.z)<coordinateTolerance,
                    "Rotated scale widget bottom is not on the world bounding-box base: part="+
                    std::to_string(part)+" z="+std::to_string(point.z)+" expected="+std::to_string(bounds.min.z));
        }
        const auto x = widget->grabberWorldPosition(1)-widget->grabberWorldPosition(0);
        const auto y = widget->grabberWorldPosition(3)-widget->grabberWorldPosition(2);
        require(std::abs(x.y)<coordinateTolerance && std::abs(x.z)<coordinateTolerance &&
                std::abs(y.x)<coordinateTolerance && std::abs(y.z)<coordinateTolerance,
                "Scale axes do not use the world reference frame");
        require(std::abs(x.x-(bounds.max.x-bounds.min.x))<coordinateTolerance &&
                std::abs(y.y-(bounds.max.y-bounds.min.y))<coordinateTolerance,
                "Scale frame does not enclose world bounds");
        const auto initial = actor->getTransformMatrix().eval();
        const auto base = widget->grabberWorldPosition(4);
        require(std::abs(base.x-(bounds.min.x+bounds.max.x)*.5f)<coordinateTolerance &&
                std::abs(base.y-(bounds.min.y+bounds.max.y)*.5f)<coordinateTolerance &&
                std::abs(widget->grabberWorldPosition(0).x-bounds.min.x)<coordinateTolerance &&
                std::abs(widget->grabberWorldPosition(2).y-bounds.min.y)<coordinateTolerance &&
                std::abs(widget->grabberWorldPosition(5).z-bounds.max.z)<coordinateTolerance,
                "Scale handles do not share the world bounding-box center/extents");
        for (int part : {0,1,2,3,5,6,7,8,9}) for (bool ctrl : {false,true}) {
            pick->widgetId = widget->getDBInstanceID(); pick->part = part;
            const int opposite[]{1,0,3,2,5,4,8,9,6,7};
            const auto start = widget->grabberWorldPosition(part);
            const auto pivot = widget->grabberWorldPosition(ctrl ? opposite[part] : 4);
            const auto target = pivot + (start-pivot)*1.5f;
            {
                TransientUpdateGuard cameraUpdate;
                camera->setOrbitMode(false);
                camera->setTarget(pivot);
                camera->setPosition(pivot+(part==5 ? Vector3(0,-200,0) : Vector3(0,0,200)));
                camera->setUpVector(part==5 ? Vector3(0,0,1) : Vector3(0,1,0));
                camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
                camera->setOrthographicSize(300);
            }
            const Qt::KeyboardModifiers mods = Qt::ShiftModifier | (ctrl ? Qt::ControlModifier : Qt::NoModifier);
            const auto checkMatrix = [&] {
                Eigen::Matrix4f delta = Eigen::Matrix4f::Identity();
                for (int axis=0; axis<3; ++axis) {
                    const float factor = (part<6 ? axis==part/2 : !(ctrl && axis==2)) ? 1.5f : 1.f;
                    const float p = axis==0 ? pivot.x : axis==1 ? pivot.y : pivot.z;
                    delta(axis,axis)=factor; delta(axis,3)=(1-factor)*p;
                }
                require((actor->getTransformMatrix()-delta*initial).cwiseAbs().maxCoeff()<coordinateTolerance,
                        "World scale matrix/anchor mismatch: pose="+std::to_string(poseIndex)+
                        " part="+std::to_string(part)+" ctrl="+std::to_string(ctrl));
                require(std::abs(actor->worldBounds().min.z-bounds.min.z)<coordinateTolerance,
                        "World scaling moved the bottom height");
                require(std::abs(widget->grabberWorldPosition(0).z-bounds.min.z)<coordinateTolerance,
                        "Scale frame did not follow the drag");
            };
            send(QEvent::MouseButtonPress,start,mods);
            send(QEvent::MouseMove,target,mods);
            checkMatrix();
            send(QEvent::MouseButtonRelease,target,mods);
            checkMatrix();
            const auto edited = trans::serializeState(*actor);
            require(history.getUndoStackSize()==1,"Scale drag polluted business history");
            invoke("edit.undo");
            require(trans::serializeState(*actor)==original,"World scale undo did not restore affine pose");
            invoke("edit.redo");
            require(trans::serializeState(*actor)==edited,"World scale redo mismatch");
            invoke("edit.undo");
            // ESC must discard a second drag and preserve the pending redo branch.
            send(QEvent::MouseButtonPress,start,mods);
            send(QEvent::MouseMove,target,mods);
            checkMatrix();
            QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
            require(actions->onKeyPressEvent(&escape),"World scale ESC was not consumed");
            require(trans::serializeState(*actor)==original && history.getUndoStackSize()==0 &&
                    history.getRedoStackSize()==1,"Cancelled world scale changed model/history");
            history.clear();
            require(actions->triggerAction("model.scale",{{"modelId",actor->getDBInstanceID().getValue()}}),
                    "Cannot reopen scale tool after ESC");
            // ESC closes the tool; use its newly created widget on the next drag.
            const auto current = DocumentManager::instance()->getDBInstancesByType(TypeID::MODEL_SCALE_WIDGET_DB);
            require(current.size()==1,"World scale tool lifecycle left extra widgets");
            widget = std::dynamic_pointer_cast<ModelScaleWidgetDB>(current.front());
        }
        actions->deactivateActiveHandler();
        require(trans::serializeState(*actor)==original,"Opening world scale widget changed the model");
        require(graphState(fixture.control)==control,"World scaling modified the unselected model");
        require(trans::serializeState(*fixture.subject.geometry)==sourceMesh,"World scaling modified source mesh");
    }
}

void smartPlaceRejection(const QString& path) {
    Fixture fixture(path);
    {
        TransactionGuard setup("Oversized Smart Place fixture");
        fixture.subject.instance->setScale({13, 1, 1});
    }
    TransactionManager::instance().clear();
    const auto original = trans::serializeState(*fixture.subject.instance);
    const auto originalMesh = points(worldMesh(fixture.subject.instance->getDBInstanceID()));
    const auto control = graphState(fixture.control);
    // Width 260 cannot be centered on the 200 mm bed. The old implementation
    // committed Z placement before discovering that centering must be rejected.
    const auto receipt = ActionManager::getInstance()->invokeActionByAI("align.smart",
        {{"modelId", fixture.subject.instance->getDBInstanceID().getValue()}});
    require(!receipt.value("success").toBool(), "Oversized Smart Place should be rejected");
    require(trans::serializeState(*fixture.subject.instance) == original &&
            points(worldMesh(fixture.subject.instance->getDBInstanceID())) == originalMesh &&
            graphState(fixture.control) == control,
            "Rejected Smart Place left a partially placed model");
    require(TransactionManager::instance().getUndoStackSize() == 0 &&
            TransactionManager::instance().getRedoStackSize() == 0,
            "Rejected Smart Place changed business history");
}
}

static int runCheck(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    traceStage("QGuiApplication.construct.begin");
    QGuiApplication app(argc, argv);
    traceStage("QGuiApplication.construct.end");
    const auto appDestructionTrace = qScopeGuard([] { traceStage("QGuiApplication.destruct.begin"); });
    app.setOrganizationName("GPlatformTests");
    app.setApplicationName("BasicOperations-" + QUuid::createUuid().toString(QUuid::Id128));
    const auto config = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const auto cleanup = qScopeGuard([&] {
        traceStage("config-directory-cleanup.begin");
        QDir(config).removeRecursively();
        traceStage("config-directory-cleanup.end");
    });
    int result = 0;
    try {
        const auto args = app.arguments();
        require(args.size() >= 2, "Supply an operation oracle ID");
        const QString root = QStringLiteral(BASIC_OPERATION_FIXTURES);
        const QString oracles = args.size() > 2 ? args[2] : root + "/operations.json";
        const auto cases = readJson(oracles)["cases"].toArray();
        QJsonObject oracle;
        const QString oracleId = args[1].startsWith("smart-place-") ? "smart-place" :
            args[1].startsWith("transform-") ? "translate" : args[1];
        for (const auto& entry : cases) if (entry.toObject()["id"] == oracleId) oracle = entry.toObject();
        require(!oracle.isEmpty(), "Operation oracle not found");
        QString path;
        for (const auto& entry : readJson(root + "/manifest.json")["fixtures"].toArray()) {
            const auto fixture = entry.toObject();
            if (fixture["id"] == oracle["fixture"]) path = QDir(root).filePath(fixture["path"].toString());
        }
        require(!path.isEmpty(), "Fixture ID not found");
        const auto source = readFile(path);
        traceStage("fixtures-read.end");
        traceStage("module-registration.begin");
        registerApplicationModules();
        traceStage("module-registration.end");
        traceStage("case-execution.begin");
        if (args[1] == "smart-place-group") smartPlaceGroup(path);
        else if (args[1] == "smart-place-rejection") smartPlaceRejection(path);
        else if (args[1] == "transform-compound") compoundTransforms(path);
        else if (args[1] == "transform-tool-lifecycle") toolLifecycle(path);
        else if (args[1] == "transform-world-scale-frame") worldScaleFrame(path);
        else numericCase(oracle, path);
        traceStage("case-execution.end");
        require(readFile(path) == source, "Operation modified its source fixture");
        std::cout << args[1].toStdString() << ": geometry, DB, history and control graph checks passed" << std::endl;
    } catch (const std::exception& error) {
        traceStage("case-execution.exception");
        std::cerr << error.what() << '\n';
        result = 1;
    }
    traceStage("action-cleanup.begin");
    ActionManager::getInstance()->cleanupBeforeShutdown();
    traceStage("action-cleanup.end");
    traceStage("handler-cache-cleanup.begin");
    ActionHandlerRegistry::instance().clearCache();
    traceStage("handler-cache-cleanup.end");
    return result;
}

int main(int argc, char** argv) {
    traceStage("main.enter");
    const int result = runCheck(argc, argv);
    traceStage("QGuiApplication.destruct.end");
    return result;
}
