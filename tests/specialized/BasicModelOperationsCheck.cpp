#include <DocumentManager.hpp>
#include "ApplicationModuleRegistration.hpp"
#include <AppDBTypes.hpp>
#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"
#include "ModelScaleWidgetDB.hpp"
#include "CameraDB.hpp"
#include "WindowDB.hpp"
#include "ViewportCoordinateSystem.hpp"
#include "InteractionRuntime.hpp"
#include "../TestPickViewport.hpp"
#include "SelectionBridge.hpp"
#include "TestModelGraphFixture.hpp"
#include "TransDBSerialization.hpp"

#include <QDir>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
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

enum class Shape { Box, OffsetBox, Wedge };

TestModelGraphFixture createFixtureModel(Shape shape) {
    if (shape == Shape::Wedge) {
        const Vector3 a{0, 0, 0}, b{30, 0, 0}, c{0, 0, 10};
        const Vector3 d{0, 20, 0}, e{30, 20, 0}, f{0, 20, 10};
        return createTestModelGraph({
            {a, b, c}, {d, f, e}, {a, d, e}, {a, e, b},
            {a, c, f}, {a, f, d}, {b, e, f}, {b, f, c}}, "wedge");
    }
    const auto center = shape == Shape::OffsetBox ? Vector3(-5, 20, 27) : Vector3(10, 15, 20);
    return createTestBoxModel(center, {20, 30, 40});
}

struct Fixture {
    TestModelGraphFixture subject, control;
    Mesh source;
    explicit Fixture(Shape shape, bool group) {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Basic operation fixture").value();
        auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(200);
        definition->setHeight(200);
        definition->setPrintableArea({{0, 0}, {200, 0}, {200, 200}, {0, 200}});
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        subject = createFixtureModel(shape);
        control = group ? createFixtureModel(shape) : createTestModelGraph(testModelTriangle(), "control");
        require(subject && control, "Cannot prepare model graphs");
        subject.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        control.instance->setPosition(group ? Vector3(50, 0, 15) : Vector3(400, 400, 0));
        if (group) control.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        setup.commit();
        DocumentManager::instance()->transactionDocument().clearHistory();
        require(subject.instance->getTransformMatrix().isIdentity() &&
                subject.part->getLocalTransform().getMatrix().isIdentity(),
                "Fixture is not in source coordinates");
        source = worldMesh(subject.instance->getDBInstanceID());
    }
};

struct NumericReference {
    const char* id;
    Shape shape;
    std::array<double, 12> affine;
    Eigen::Vector3d minimum;
    Eigen::Vector3d maximum;
    Eigen::Vector3d dimensions;
    double volume;
};

// Analytic transforms and measurements for the generated solids in source coordinates.
const std::array<NumericReference, 6> numericReferences{{
    {"scale-uniform-2", Shape::Box,
     {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0},
     {0, 0, 0}, {40, 60, 80}, {40, 60, 80}, 192000},
    {"mirror-x", Shape::Wedge,
     {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0},
     {-30, 0, 0}, {0, 20, 10}, {30, 20, 10}, 3000},
    {"mirror-y", Shape::Wedge,
     {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0},
     {0, -20, 0}, {30, 0, 10}, {30, 20, 10}, 3000},
    {"mirror-z", Shape::Wedge,
     {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0},
     {0, 0, -10}, {30, 20, 0}, {30, 20, 10}, 3000},
    {"align-to-bed", Shape::OffsetBox,
     {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -7},
     {-15, 5, 0}, {5, 35, 40}, {20, 30, 40}, 24000},
    {"center-xy", Shape::OffsetBox,
     {1, 0, 0, 105, 0, 1, 0, 80, 0, 0, 1, 0},
     {90, 85, 7}, {110, 115, 47}, {20, 30, 40}, 24000},
}};

std::pair<QString, QVariantMap> operation(const QString& id) {
    if (id == "scale-uniform-2") return {"model.scale", {{"factor", 2}}};
    if (id.startsWith("mirror-")) return {"model.mirror", {{"axis", id.right(1)}}};
    if (id == "align-to-bed") return {"align.to_bed", {}};
    if (id == "center-xy") return {"align.center", {{"mode", "xy"}}};
    throw std::runtime_error("Unknown operation oracle");
}

void checkOracle(const Fixture& fixture, const NumericReference& reference) {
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
    require((minimum - reference.minimum).cwiseAbs().maxCoeff() <= coordinateTolerance,
            "World minimum differs from independent reference");
    require((maximum - reference.maximum).cwiseAbs().maxCoeff() <= coordinateTolerance,
            "World maximum differs from independent reference");
    require((maximum - minimum - reference.dimensions).cwiseAbs().maxCoeff() <= coordinateTolerance,
            "Dimensions differ from independent reference");
    // Stored transforms use float; allow a small relative roundoff as well as
    // the reference's absolute volume tolerance. Signed volume checks winding.
    require(std::abs(volume - reference.volume) <= std::max(0.001, reference.volume * 1e-6),
            "Signed volume or winding differs from independent reference");
    const auto worldBounds = fixture.subject.instance->worldBounds();
    require(worldBounds.valid &&
            (minimum - Eigen::Vector3d(worldBounds.min.x, worldBounds.min.y, worldBounds.min.z)).norm() < coordinateTolerance &&
            (maximum - Eigen::Vector3d(worldBounds.max.x, worldBounds.max.y, worldBounds.max.z)).norm() < coordinateTolerance,
            "DB bounds differ from actual world geometry");
    const Eigen::Map<const Eigen::Matrix<double, 3, 4, Eigen::RowMajor>> matrix(reference.affine.data());
    Mesh expected;
    for (const auto& triangle : fixture.source) {
        Triangle transformed;
        for (int i = 0; i < 3; ++i) transformed[i] = matrix * triangle[i].homogeneous();
        expected.push_back(transformed);
    }
    require(points(actual) == points(expected), "World vertices differ from independent reference transform");
}

void numericCase(const Fixture& fixture, const NumericReference& reference) {
    const auto id = fixture.subject.instance->getDBInstanceID();
    const auto original = trans::serializeState(*fixture.subject.instance);
    const auto originalMesh = points(worldMesh(id));
    const auto control = graphState(fixture.control);
    const auto controlMesh = points(worldMesh(fixture.control.instance->getDBInstanceID()));
    const QString operationId = QString::fromLatin1(reference.id);
    auto [action, params] = operation(operationId);
    params.insert("modelId", id.getValue());
    traceStage("numeric-action.begin");
    invoke(action, params);
    traceStage("numeric-action.end");
    traceStage("numeric-oracle.begin");
    checkOracle(fixture, reference);
    traceStage("numeric-oracle.end");
    const auto edited = trans::serializeState(*fixture.subject.instance);
    auto& history = DocumentManager::instance()->transactionDocument();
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
    checkOracle(fixture, reference);
    traceStage("numeric-redo-oracle.end");
    traceStage("numeric-redo.end");
    traceStage("numeric-control-check.begin");
    require(graphState(fixture.control) == control && points(worldMesh(fixture.control.instance->getDBInstanceID())) == controlMesh,
            "Operation or history modified the unselected control graph");
    require(DocumentManager::instance()->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB).size() == 2,
            "Operation unexpectedly changed instance count");
    if (operationId.startsWith("mirror-")) {
        traceStage("numeric-second-mirror.begin");
        invoke(action, params);
        require(points(worldMesh(id)) == originalMesh, "Mirroring twice did not restore the original shape");
        traceStage("numeric-second-mirror.end");
    }
    traceStage("numeric-control-check.end");
}

void smartPlaceGroup(const Fixture& fixture) {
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
    auto& history = DocumentManager::instance()->transactionDocument();
    require(history.getUndoStackSize() == 1, "Smart Place group was split across history entries");
    invoke("edit.undo");
    require(trans::serializeState(*fixture.subject.instance) == initialFirst &&
            trans::serializeState(*fixture.control.instance) == initialSecond &&
            points(worldMesh(first)) == initialFirstMesh && points(worldMesh(second)) == initialSecondMesh,
            "One Undo did not restore the whole Smart Place group");
    invoke("edit.redo");
    check();
}

void compoundTransforms(const Fixture& fixture) {
    const auto id = fixture.subject.instance->getDBInstanceID();
    const auto control = graphState(fixture.control);
    const auto controlMesh = points(worldMesh(fixture.control.instance->getDBInstanceID()));
    auto& history = DocumentManager::instance()->transactionDocument();
    Eigen::Matrix4d expected = Eigen::Matrix4d::Identity();
    std::vector<trans::SerializedState> checkpoints{trans::serializeState(*fixture.subject.instance)};
    const auto check = [&] {
        require((fixture.subject.instance->getTransformMatrix().cast<double>() - expected).cwiseAbs().maxCoeff() < coordinateTolerance,
                "Compound transform differs from independent matrix composition");
        Eigen::Vector3d low = Eigen::Vector3d::Constant(std::numeric_limits<double>::max());
        Eigen::Vector3d high = -low;
        for (const auto& triangle : fixture.source)
            for (const auto& vertex : triangle) {
                const Eigen::Vector3d point = (expected * vertex.homogeneous()).head<3>();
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

void toolLifecycle(const Fixture& fixture) {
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
    for (auto type : {AppDBTypes::MODEL_TRANSLATE_WIDGET_DB,AppDBTypes::MODEL_ORIENTATION_WIDGET_DB,AppDBTypes::MODEL_SCALE_WIDGET_DB})
        require(DocumentManager::instance()->getDBInstancesByType(type).empty(),"Transform tool left an orphan widget");
    require(DocumentManager::instance()->transactionDocument().getUndoStackSize()==0,"Opening/closing transform tools polluted business undo history");
    require(DocumentManager::instance()->transactionDocument().getRedoStackSize()==1,"Opening/closing transform tools erased a pending redo branch");
    // Tool projections must neither replace an unrelated caller's transaction
    // nor leave queued notifications pointing at a deleted widget.
    for (const char* action : {"model.translate","model.rotate","model.scale"}) {
        auto external = DocumentManager::instance()->transactionDocument().beginTransaction("Unrelated material edit during tool lifecycle").value();
        fixture.subject.material->setAmbient(.42f);
        require(actions->triggerAction(action,{{"modelId",id.getValue()}}),"Cannot activate tool inside external transaction");
        actions->deactivateActiveHandler();
        require(external.isActive(),"Tool lifecycle replaced the external transaction");
        external.rollback();
        require(graphState(fixture.subject)==original,"Tool lifecycle committed the unrelated material edit");
        for (auto type : {AppDBTypes::MODEL_TRANSLATE_WIDGET_DB,AppDBTypes::MODEL_ORIENTATION_WIDGET_DB,AppDBTypes::MODEL_SCALE_WIDGET_DB})
            require(DocumentManager::instance()->getDBInstancesByType(type).empty(),"External rollback resurrected a deleted transform widget");
    }
    require(DocumentManager::instance()->transactionDocument().getRedoStackSize()==1,"Tool lifecycle consumed the external redo branch");
}

// Supplies only the picked part. Projection, input handling, DB edits and history
// are production code; actual renderer picking is covered by the App Journal.
class ScalePartPick final : public GeoPlatform::Rendering::IRenderPickCapability {
public:
    DBInstanceID widgetId;
    DBInstanceID viewId;
    int part = 0;
    GeoPlatform::Rendering::PickFeatures capabilities() const noexcept override {
        using namespace GeoPlatform::Rendering;
        return pickFeature(PickFeature::Object) | pickFeature(PickFeature::SubTarget);
    }
    void requestPick(const GeoPlatform::Rendering::RenderPickRequest& request) override {
        GeoPlatform::Rendering::RenderPickResult result;
        result.requestId = request.requestId;
        result.windowId = viewId;
        result.status = GeoPlatform::Rendering::PickStatus::Hit;
        result.payload.objectId = widgetId;
        result.payload.subTarget = part;
        emit pickCompleted(result);
    }
    void cancelPick(std::uint64_t) override {}
};

void worldScaleFrame(const Fixture& fixture) {
    const auto actor = fixture.subject.instance;
    const auto control = graphState(fixture.control);
    const auto sourceMesh = trans::serializeState(*fixture.subject.geometry);
    auto* actions = ActionManager::getInstance();
    auto& history = DocumentManager::instance()->transactionDocument();
    auto view = trans::TransDB::create<WindowDB>();
    auto camera = trans::TransDB::create<CameraDB>();
    DocumentManager::instance()->registerDBInstance(view, AppDBTypes::WINDOW_DB);
    require(view->bindCameraId(camera->getDBInstanceID()), "Cannot bind scale test camera");
    view->getCoordinateSystem()->setLogicalViewportSize({8000,6000});
    auto pick = std::make_shared<ScalePartPick>();
    pick->viewId = view->getDBInstanceID();
    TestPickViewport::Attachment attachment;
    attachment.viewId = view->getDBInstanceID();
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(8000,6000);
    attachment.pickCapability = pick;
    TestPickViewport::attach(attachment);
    const auto detach = qScopeGuard([&] { TestPickViewport::detach(attachment.viewId,1); });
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
            auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Rotated world scale frame fixture").value();
            actor->setTransform(pose);
            auto position = actor->getPosition();
            position.z -= actor->worldBounds().min.z;
            actor->setPosition(position);
            setup.commit();
        }
        history.clearHistory();
        const auto original = trans::serializeState(*actor);
        require(actions->triggerAction("model.scale",{{"modelId",actor->getDBInstanceID().getValue()}}),"Cannot open rotated scale widget");
        const auto widgets = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::MODEL_SCALE_WIDGET_DB);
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
            history.clearHistory();
            require(actions->triggerAction("model.scale",{{"modelId",actor->getDBInstanceID().getValue()}}),
                    "Cannot reopen scale tool after ESC");
            // ESC closes the tool; use its newly created widget on the next drag.
            const auto current = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::MODEL_SCALE_WIDGET_DB);
            require(current.size()==1,"World scale tool lifecycle left extra widgets");
            widget = std::dynamic_pointer_cast<ModelScaleWidgetDB>(current.front());
        }
        actions->deactivateActiveHandler();
        require(trans::serializeState(*actor)==original,"Opening world scale widget changed the model");
        require(graphState(fixture.control)==control,"World scaling modified the unselected model");
        require(trans::serializeState(*fixture.subject.geometry)==sourceMesh,"World scaling modified source mesh");
    }
}

void smartPlaceRejection(const Fixture& fixture) {
    {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Oversized Smart Place fixture").value();
        fixture.subject.instance->setScale({13, 1, 1});
        setup.commit();
    }
    DocumentManager::instance()->transactionDocument().clearHistory();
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
    require(DocumentManager::instance()->transactionDocument().getUndoStackSize() == 0 &&
            DocumentManager::instance()->transactionDocument().getRedoStackSize() == 0,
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
    app.setOrganizationName("GeoPlatformTests");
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
        require(args.size() == 2, "Supply one operation check ID");
        const QString id = args[1];
        const auto reference = std::find_if(numericReferences.begin(), numericReferences.end(),
            [&](const NumericReference& candidate) { return id == QLatin1String(candidate.id); });
        const bool hasReference = reference != numericReferences.end();
        const bool group = id == "smart-place-group";
        const bool rejection = id == "smart-place-rejection";
        const bool mirror = id == "mirror";
        auto shape = Shape::Box;
        if (group || rejection) shape = Shape::OffsetBox;
        else if (mirror) shape = Shape::Wedge;
        else if (hasReference) shape = reference->shape;
        traceStage("module-registration.begin");
        registerApplicationModules();
        traceStage("module-registration.end");
        traceStage("case-execution.begin");
        const Fixture fixture(shape, group);
        if (mirror) {
            for (const auto& axis : numericReferences) {
                if (!QString::fromLatin1(axis.id).startsWith("mirror-")) continue;
                std::cout << "Checking " << axis.id << std::endl;
                numericCase(fixture, axis);
                // Undo both mirror operations before reusing the original fixture.
                invoke("edit.undo");
                invoke("edit.undo");
                DocumentManager::instance()->transactionDocument().clearHistory();
            }
        } else if (hasReference) numericCase(fixture, *reference);
        else if (group) smartPlaceGroup(fixture);
        else if (rejection) smartPlaceRejection(fixture);
        else if (id == "transform-compound") compoundTransforms(fixture);
        else if (id == "transform-tool-lifecycle") toolLifecycle(fixture);
        else if (id == "transform-world-scale-frame") worldScaleFrame(fixture);
        else throw std::runtime_error("Unknown operation check: " + id.toStdString());
        traceStage("case-execution.end");
        std::cout << id.toStdString() << ": geometry, DB, history and control graph checks passed" << std::endl;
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
