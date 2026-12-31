#include "ApplicationModuleRegistration.hpp"
#include <AppDBTypes.hpp>
#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "DocumentManager.hpp"
#include "MenuData.hpp"
#include "ModelInstanceDB.hpp"
#include "ModelObjectDB.hpp"
#include "ModelLoaderUtil.hpp"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"
#include "TaskStateNotifier.hpp"
#include "TransDBSerialization.hpp"
#include "UnifiedModelImportHandler.hpp"
#include "CameraDB.hpp"
#include "SelectionBridge.hpp"
#include "TransientPolyDataActorDB.hpp"
#include "ViewportCoordinateSystem.hpp"
#include "WindowDB.hpp"
#include "TestModelGraphFixture.hpp"
#include "TestRoundMeshFixture.hpp"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <QtEndian>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QThreadPool>

#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

QString fixture(const QString& name) {
    return QStringLiteral(STL_IMPORT_FIXTURES) + '/' + name;
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot open STL fixture");
    return file.readAll();
}

QString writeFile(QTemporaryDir& directory, const QString& name, const QByteArray& bytes) {
    const auto path = directory.filePath(name);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(),
            "Cannot write temporary STL fixture");
    return path;
}

void setCount(QByteArray& bytes, quint32 count) {
    qToLittleEndian<quint32>(count, bytes.data() + 80);
}

void checkBox(const QString& path) {
    const auto source = readFile(path);
    const auto result = ModelLoaderUtil::loadModel(path);
    require(result.success && result.triangles.size() == 12 && result.faceCount == 12,
            "Valid STL did not produce the expected twelve faces");
    const auto size = result.boundingBoxMax - result.boundingBoxMin;
    require(std::abs(size.x - 20.0f) < 1e-5f &&
            std::abs(size.y - 30.0f) < 1e-5f &&
            std::abs(size.z - 40.0f) < 1e-5f,
            "Valid STL dimensions changed");
    require(source == readFile(path), "Loader modified its source STL");
}

void checkRejected(const QString& path) {
    const auto source = readFile(path);
    const auto result = ModelLoaderUtil::loadModel(path);
    if (result.success || result.errorMessage.isEmpty() || !result.triangles.empty()) {
        throw std::runtime_error("Corrupt STL accepted or returned partial geometry: " + path.toStdString());
    }
    require(source == readFile(path), "Rejected STL source was modified");
}

void loaderChecks() {
    checkBox(fixture("box_20x30x40.stl"));
    checkBox(fixture("box_20x30x40_binary.stl"));
    checkBox(fixture(QString::fromUtf8("中文 路径/长方体 20x30x40.stl")));
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create STL test directory");
    const auto binary = readFile(fixture("box_20x30x40_binary.stl"));
    auto solidHeader = binary;
    solidHeader.replace(0, 80, QByteArray("solid binary STL").leftJustified(80, ' '));
    checkBox(writeFile(directory, "solid-header.stl", solidHeader));

    // First negative reproduces the original bug before testing large declared
    // counts, so the unfixed VTK reader cannot allocate from an untrusted count.
    checkRejected(fixture("negative/truncated_binary.stl"));
    checkRejected(writeFile(directory, "partial-facet.stl", binary.left(binary.size() - 1)));
    checkRejected(writeFile(directory, "partial-header.stl", binary.left(83)));
    auto tooMany = binary;
    setCount(tooMany, 0xffffffffu);
    checkRejected(writeFile(directory, "overflow-count.stl", tooMany));
    auto tooFew = binary;
    setCount(tooFew, 1);
    checkRejected(writeFile(directory, "extra-facets.stl", tooFew));
    checkRejected(fixture("negative/empty.stl"));
    checkRejected(fixture("negative/not_a_mesh.stl"));
    auto malformedAscii = readFile(fixture("box_20x30x40.stl"));
    malformedAscii.replace("endfacet", "invalid-facet-token");
    checkRejected(writeFile(directory, "malformed-ascii.stl", malformedAscii));

    // An intact open/planar mesh remains valid: file integrity is independent
    // of watertightness or nonzero Z extent.
    auto planar = binary.left(184);
    setCount(planar, 2);
    const auto planarPath = writeFile(directory, "intact-planar.stl", planar);
    const auto result = ModelLoaderUtil::loadModel(planarPath);
    require(result.success && result.faceCount == 2 && result.triangles.size() == 2 &&
            std::abs(result.boundingBoxMax.z - result.boundingBoxMin.z) < 1e-5f,
            "Intact open planar STL was incorrectly rejected");
    std::cout << "STL integrity and compatible input checks passed\n";
}

struct ImportResult {
    QString id;
    bool success = false;
    QString error;
};

ImportResult importAndWait(const QString& path) {
    const auto importer = std::dynamic_pointer_cast<UnifiedModelImportHandler>(
        ActionHandlerRegistry::instance().getOrCreateHandler("import_mesh"));
    require(static_cast<bool>(importer), "Real model importer is unavailable");
    QEventLoop loop;
    ImportResult result;
    int completions = 0;
    bool cleaned = false;
    auto* actions = ActionManager::getInstance();
    const auto completed = QObject::connect(importer.get(), &UnifiedModelImportHandler::importCompleted,
        &loop, [&](const QString& id, bool success, const QString& error) {
            ++completions;
            result = {id, success, error};
        });
    const auto cleanup = QObject::connect(actions, &ActionManager::actionCompleted,
        &loop, [&](const QString& name, bool) {
            // Terminal notification follows concrete importer cleanup.
            if (name == "import_mesh") {
                cleaned = true;
                loop.quit();
            }
        });
    const auto disconnect = qScopeGuard([&] {
        QObject::disconnect(completed);
        QObject::disconnect(cleanup);
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    deadline.start(10000);
    require(actions->triggerAction("file.import", {{"filePath", path}}),
            "Import was rejected before reaching the real loader");
    if (!cleaned) loop.exec();
    require(cleaned && completions == 1 && !importer->isActive() &&
            !TaskStateNotifier::instance()->isBusy(),
            "Import did not complete exactly once and release its busy state");
    return result;
}

using State = std::map<qlonglong, std::vector<std::uint8_t>>;
State documentState() {
    State result;
    auto* document = DocumentManager::instance();
    for (auto id : document->getAllDBInstanceIds()) {
        result.emplace(id.getValue(), trans::serializeState(*document->getDBInstance(id)));
    }
    return result;
}

void flattenChecks() {
    registerApplicationModules();
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    std::shared_ptr<PrintBedDB> bed;
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Flatten bed fixture").value();
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setOrigin({0, 0, 7});
        transaction.commit();
    }
    // Existing importCompleted and foreground-cleanup signals own the wait.
    // No ActionManager tracking/cache or test-only production API is involved.
    const auto imported = importAndWait(fixture("box_20x30x40.stl"));
    require(imported.success && !imported.id.isEmpty(), "Flatten fixture import failed");
    const auto instance = document->getDB<ModelInstanceDB>(DBInstanceID(imported.id.toInt()));
    require(instance && instance->getParentPrintBedDBId() == bed->getDBInstanceID(), "Imported model is missing or belongs to the wrong bed");
    const auto initial = instance->getTransformMatrix();
    const auto bounds = instance->worldBounds();
    const auto size = bounds.max - bounds.min;
    require(bounds.valid && std::abs(size.x-20)<.001f && std::abs(size.y-30)<.001f && std::abs(size.z-40)<.001f,
            "Known box fixture did not import with its independent 20/30/40 dimensions");
    auto camera = trans::TransDB::create<CameraDB>();
    auto view = trans::TransDB::create<WindowDB>();
    document->registerDBInstance(view, AppDBTypes::WINDOW_DB);
    require(view->bindCameraId(camera->getDBInstanceID()), "Cannot bind flatten camera");
    view->getCoordinateSystem()->setLogicalViewportSize({800, 600});
    document->setActiveWindow(view->getDBInstanceID());
    const auto center = bounds.getCenter();
    camera->setOrbitMode(false);
    camera->setPosition({bounds.max.x+100, center.y, center.z});
    camera->setTarget(center);
    camera->setUpVector({0, 0, 1});
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
    camera->setOrthographicSize(80);
    camera->setAspectRatio(800.0f/600.0f);
    view->updateActiveCamera();
    require(actions->triggerAction("interaction.model"), "Cannot start model interaction");
    require(actions->triggerAction("selection.pick", {{"modelId", imported.id}}), "Cannot select imported flatten fixture");
    require(SelectionBridge::instance()->selectedId() == instance->getDBInstanceID(), "The actual imported model was not selected");
    State immutable;
    for (const auto& [id, state] : documentState()) {
        const auto type = document->getDBInstanceType(DBInstanceID(id));
        if (type == AppDBTypes::MODEL_OBJECT_DB || type == AppDBTypes::MODEL_PART_DB ||
            type == AppDBTypes::MODEL_GEOMETRY_DB || type == AppDBTypes::MATERIAL_DB)
            immutable.emplace(id, state);
    }
    transactions.clearHistory();
    require(actions->triggerAction("model.flatten"), "Cannot enter flatten tool");
    require(QTest::qWaitFor([&] {
        for (const auto id : document->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
            const auto preview = document->getDB<TransientPolyDataActorDB>(id);
            if (preview && preview->localBounds().valid) return true;
        }
        return false;
    }, 10000), "Flatten candidate geometry never became ready");
    QQmlEngine engine;
    QQmlComponent component(&engine);
    const auto qml = QString(R"(
import QtQuick
import "%1" as Workspace
Item {
    id: viewport
    width: 800; height: 600
    property int viewId: %2
    Workspace.ControlMouseArea { rendererItem: viewport }
}
)").arg(QUrl::fromLocalFile(QStringLiteral(STL_IMPORT_QML "/components")).toString())
    .arg(view->getDBInstanceID().getValue());
    component.setData(qml.toUtf8(), QUrl::fromLocalFile(QStringLiteral(STL_IMPORT_QML "/FlattenCheck.qml")));
    require(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QObject> input(component.create());
    require(input != nullptr, qPrintable(component.errorString()));
    auto* item = qobject_cast<QQuickItem*>(input.get());
    require(item != nullptr, "Production MouseArea fixture did not create an Item");
    QQuickWindow window;
    window.setGeometry(0, 0, 800, 600);
    item->setParentItem(window.contentItem());
    window.show();
    QTest::qWait(50);
    // Side camera sees the known +X face at the viewport center. Exercise
    // actual Qt input -> production MouseArea -> router -> FlattenHandler.
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(400, 300));
    require(QTest::qWaitFor([&] { return !instance->getTransformMatrix().isApprox(initial, 1e-5f); }, 3000),
            "Clicking the candidate did not change the actual model transform");
    const auto placed = instance->getTransformMatrix();
    const auto verifyPlacement = [&] {
        const auto current = instance->worldBounds();
        const Eigen::Vector3f normal = (instance->getTransformMatrix().block<3,3>(0,0) * Eigen::Vector3f::UnitX()).normalized();
        require(normal.dot(-Eigen::Vector3f::UnitZ()) > .9999f, "Clicked +X face did not point down after flattening");
        require(current.valid && std::abs(current.min.z-7)<.001f && std::abs(current.max.z-current.min.z-20)<.001f,
                "Flatten did not place the chosen face on the actual bed height");
        const auto currentCenter = current.getCenter();
        require(std::abs(currentCenter.x-center.x)<.001f && std::abs(currentCenter.y-center.y)<.001f,
                "Flatten shifted the original XY center");
        for (const auto& [id, state] : immutable) {
            const auto object = document->getDBInstance(DBInstanceID(id));
            require(object && trans::serializeState(*object) == state,
                    "Flatten changed source object/part/geometry/material instead of instance transform");
        }
    };
    verifyPlacement();
    require(transactions.getUndoStackSize() == 1 && transactions.getUndoTransactionSummary().changeCount == 1,
            "Flatten candidate previews polluted business history");
    require(actions->triggerAction("model.remove_flatten"), "Cannot exit flatten tool");
    QTest::qWait(20);
    require(actions->triggerAction("edit.undo") && instance->getTransformMatrix().isApprox(initial, 1e-5f),
            "Undo did not restore the original model transform");
    require(actions->triggerAction("edit.redo") && instance->getTransformMatrix().isApprox(placed, 1e-5f),
            "Redo did not restore the actual placed transform");
    verifyPlacement();
    std::cout << "Real import completion, production mouse face selection, normal/bed/center/source invariants and undo/redo passed\n";
    // The dedicated STL Action stays strict after generic 3MF import opens.
    // Neither ASCII nor Unicode 3MF paths may enter the STL loader.
    QCoreApplication::processEvents();
    const auto projectPath = QDir::cleanPath(QDir(QStringLiteral(STL_IMPORT_QML)).absoluteFilePath(
        QStringLiteral("../ThirdParty/OrcaSlicer/tests/data/test_3mf/Ger\u00e4te/B\u00fcchse.3mf")));
    const auto projectBytes = readFile(projectPath);
    const auto modelsBeforeProjectImports = document->getAllDBInstanceIds(AppDBTypes::MODEL_INSTANCE_DB).size();
    QTemporaryDir asciiDirectory;
    require(asciiDirectory.isValid(), "Cannot create ASCII-path 3MF rejection fixture");
    const auto asciiPath = writeFile(asciiDirectory, "same-content.3mf", projectBytes);
    for (const auto& path : {asciiPath, projectPath})
        require(!actions->triggerAction("import_stl", {{"filePath", path}}),
                "Dedicated STL action accepted a 3MF archive");
    require(document->getAllDBInstanceIds(AppDBTypes::MODEL_INSTANCE_DB).size() == modelsBeforeProjectImports,
            "Rejected STL import published a model");
    require(readFile(projectPath) == projectBytes, "Rejected project import changed its source fixture");
    std::cout << "Dedicated STL action rejects ASCII/Unicode 3MF without publishing or modifying data\n";

}

void roundFlattenChecks() {
    registerApplicationModules();
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    auto bed = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    bed->setOrigin({0, 0, 7});
    auto camera = trans::TransDB::create<CameraDB>();
    auto view = trans::TransDB::create<WindowDB>();
    document->registerDBInstance(view, AppDBTypes::WINDOW_DB);
    require(view->bindCameraId(camera->getDBInstanceID()), "Cannot bind round-mesh camera");
    view->getCoordinateSystem()->setLogicalViewportSize({800, 600});
    document->setActiveWindow(view->getDBInstanceID());
    camera->setOrbitMode(false);
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
    camera->setOrthographicSize(80);
    camera->setAspectRatio(800.f / 600.f);
    require(actions->triggerAction("interaction.model"), "Cannot start round-mesh interaction");

    QQmlEngine engine;
    QQmlComponent component(&engine);
    const auto qml = QString(R"(
import QtQuick
import "%1" as Workspace
Item {
    id: viewport
    width: 800; height: 600
    property int viewId: %2
    Workspace.ControlMouseArea { rendererItem: viewport }
}
)").arg(QUrl::fromLocalFile(QStringLiteral(STL_IMPORT_QML "/components")).toString())
    .arg(view->getDBInstanceID().getValue());
    component.setData(qml.toUtf8(), QUrl::fromLocalFile(QStringLiteral(STL_IMPORT_QML "/RoundFlattenCheck.qml")));
    require(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QObject> input(component.create());
    auto* item = qobject_cast<QQuickItem*>(input.get());
    require(item != nullptr, "Round-mesh production MouseArea is unavailable");
    QQuickWindow window;
    window.setGeometry(0, 0, 800, 600);
    item->setParentItem(window.contentItem());
    window.show();
    QTest::qWait(50);

    TestModelGraphFixture lastGraph;
    for (int sides : {32, 128, 512}) for (float top : {0.f, 10.f, 20.f}) for (int poseKind : {0, 1, 2, 3}) {
        const auto mesh = testRoundMesh(sides, 20.f, top, 40.f);
        std::vector<GeomTriangle> triangles;
        const auto point = [&](std::uint32_t i) {
            const auto& p = mesh.vertices[i];
            return Vector3(p.x, p.y, p.z);
        };
        for (const auto& face : mesh.triangles)
            triangles.emplace_back(point(face.vertex_a), point(face.vertex_b), point(face.vertex_c));
        const auto printableBoundsAt = [&](const Transform::Matrix4& matrix) {
            ActorDB::BoundingBox bounds;
            for (const auto& vertex : mesh.vertices) {
                const Eigen::Vector4f transformed = matrix * Eigen::Vector4f(vertex.x, vertex.y, vertex.z, 1.f);
                const Vector3 point(transformed.x(), transformed.y(), transformed.z());
                if (!bounds.valid) { bounds.min = bounds.max = point; bounds.valid = true; }
                else {
                    bounds.min = {std::min(bounds.min.x, point.x), std::min(bounds.min.y, point.y), std::min(bounds.min.z, point.z)};
                    bounds.max = {std::max(bounds.max.x, point.x), std::max(bounds.max.y, point.y), std::max(bounds.max.z, point.z)};
                }
            }
            return bounds;
        };
        TestModelGraphFixture graph;
        std::shared_ptr<ModelPartDB> supportPart;
        std::shared_ptr<ModelGeometryDB> supportGeometry;
        {
            auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Round flatten fixture").value();
            graph = createTestModelGraph(triangles, "round flatten");
            require(bool(graph), "Cannot construct round-mesh model graph");
            graph.instance->setParentPrintBedDBId(bed->getDBInstanceID());
            Transform pose;
            pose.setPosition({100, 100, 40});
            pose.rotateWXYZ(poseKind == 3 ? .5f : 30.f, {1, 0, 0});
            if (poseKind == 1) pose.scale(2.f, 1.f, .5f);
            if (poseKind == 2) pose.scale(-2.f, 1.f, -.5f);
            graph.instance->setTransform(pose);
            // A nonprinting part extends below and beside the printable body.
            // It must affect neither candidate generation nor bed placement.
            supportPart = trans::TransDB::create<ModelPartDB>();
            supportGeometry = trans::TransDB::create<ModelGeometryDB>();
            const auto supportMaterial = trans::TransDB::create<MaterialDB>();
            const auto copy = vtkSmartPointer<vtkPolyData>::New();
            const auto read = graph.geometry->read();
            copy->DeepCopy(const_cast<vtkPolyData*>(&read.polyData()));
            supportGeometry->replacePolyData(copy);
            supportPart->setRole(static_cast<int>(ModelPartRole::SupportBlocker));
            Transform supportPose;
            supportPose.setPosition({80, 0, -80});
            supportPart->setLocalTransform(supportPose);
            require(document->attachOwnedChild(graph.object->getDBInstanceID(), supportPart->getDBInstanceID(),
                                               ModelPartDB::kObjectRelation) &&
                    document->attachOwnedChild(supportPart->getDBInstanceID(), supportGeometry->getDBInstanceID(),
                                               ModelPartDB::kGeometryRelation) &&
                    document->attachOwnedChild(supportPart->getDBInstanceID(), supportMaterial->getDBInstanceID(),
                                               ModelPartDB::kMaterialRelation), "Cannot attach support modifier fixture");
            setup.commit();
        }
        const auto initial = graph.instance->getTransformMatrix();
        const auto center = printableBoundsAt(initial).getCenter();
        const Eigen::Vector3f bottomNormal = (initial.block<3,3>(0,0).inverse().transpose() * -Eigen::Vector3f::UnitZ()).normalized();
        const Vector3 capCenter(initial(0,3), initial(1,3), initial(2,3));
        // Fine cones retain only their base. Look through the cone from above
        // to exercise the original occluded-but-selectable gizmo case too.
        const Eigen::Vector3f viewDirection = top == 0.f && sides >= 128
            ? -bottomNormal : bottomNormal;
        camera->setPosition({capCenter.x + viewDirection.x() * 150,
                             capCenter.y + viewDirection.y() * 150,
                             capCenter.z + viewDirection.z() * 150});
        camera->setTarget(capCenter);
        camera->setUpVector({1, 0, 0});
        view->updateActiveCamera();
        require(actions->triggerAction("selection.pick", {{"modelId", graph.instance->getDBInstanceID().getValue()}}),
                "Cannot select constructed round mesh");
        State immutable;
        for (const auto& object : {std::static_pointer_cast<AutoRegisterDB>(graph.object),
                                  std::static_pointer_cast<AutoRegisterDB>(graph.part),
                                  std::static_pointer_cast<AutoRegisterDB>(graph.geometry),
                                  std::static_pointer_cast<AutoRegisterDB>(graph.material)})
            immutable.emplace(object->getDBInstanceID().getValue(), trans::serializeState(*object));
        immutable.emplace(supportPart->getDBInstanceID().getValue(), trans::serializeState(*supportPart));
        immutable.emplace(supportGeometry->getDBInstanceID().getValue(), trans::serializeState(*supportGeometry));
        transactions.clearHistory();
        require(actions->triggerAction("model.flatten"), "Cannot enter round-mesh flatten Handler");
        require(QTest::qWaitFor([&] {
            for (const auto id : document->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
                const auto preview = document->getDB<TransientPolyDataActorDB>(id);
                if (preview && preview->localBounds().valid) {
                    require(preview->drawsOnTop(), "Flatten polygon does not request Orca overlay rendering");
                    return true;
                }
            }
            return false;
        }, 10000), "Constructed round mesh has no selectable candidate geometry");
        require(transactions.getUndoStackSize() == 0, "Candidate creation polluted business history");
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(400, 300));
        require(QTest::qWaitFor([&] { return !graph.instance->getTransformMatrix().isApprox(initial, 1.e-5f); }, 3000),
                "Clicking round-mesh cap did not reach FlattenHandler");
        const auto placed = graph.instance->getTransformMatrix();
        const Eigen::Vector3f normal = (placed.block<3,3>(0,0).inverse().transpose() * -Eigen::Vector3f::UnitZ()).normalized();
        require((normal + Eigen::Vector3f::UnitZ()).norm() < 1.e-5f, "Chosen round-mesh cap did not point down");
        const auto bounds = printableBoundsAt(placed);
        require(bounds.valid && std::abs(bounds.min.z - 7.f) < .001f,
                "Round mesh did not land on the actual print-bed height");
        const auto afterCenter = bounds.getCenter();
        require(std::abs(afterCenter.x - center.x) < .001f && std::abs(afterCenter.y - center.y) < .001f,
                "Round flatten moved the original XY center");
        for (const auto& [id, state] : immutable)
            require(trans::serializeState(*document->getDBInstance(DBInstanceID(id))) == state,
                    "Round flatten modified source geometry or material");
        require(transactions.getUndoStackSize() == 1 && transactions.getUndoTransactionSummary().changeCount == 1,
                "Round flatten did not create exactly one instance-transform edit");
        require(actions->triggerAction("model.remove_flatten"), "Cannot leave round-mesh flatten Handler");
        require(actions->triggerAction("edit.undo") && graph.instance->getTransformMatrix().isApprox(initial, 1.e-5f),
                "Round flatten undo did not restore initial pose");
        require(actions->triggerAction("edit.redo") && graph.instance->getTransformMatrix().isApprox(placed, 1.e-5f),
                "Round flatten redo did not restore placement");
        require((initial.block<3,3>(0,0).transpose() * initial.block<3,3>(0,0)).isApprox(
                    placed.block<3,3>(0,0).transpose() * placed.block<3,3>(0,0), 1.e-4f),
                "Place-on-face introduced shear or changed model dimensions");
        std::cout << "Round mesh sides=" << sides << " top-radius=" << top << " pose=" << poseKind
                  << ": Handler entry, mouse cap pick, bed/normal/source invariants and undo/redo passed\n";
        lastGraph = graph;
    }

    // Drain the initial computation and, if invalidated, its replacement. The
    // geometry worker finishes before its queued GUI publication is processed.
    const auto finishCandidateBuilds = [] {
        for (int pass = 0; pass < 2; ++pass) {
            require(QThreadPool::globalInstance()->waitForDone(10000), "Candidate worker did not finish");
            QCoreApplication::processEvents();
        }
    };
    const auto candidateBounds = [&] {
        ActorDB::BoundingBox result;
        for (const auto id : document->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
            const auto preview = document->getDB<TransientPolyDataActorDB>(id);
            if (preview && preview->localBounds().valid) result = preview->localBounds();
        }
        return result;
    };
    require(actions->triggerAction("model.flatten"), "Cannot start role invalidation check");
    {
        auto change = DocumentManager::instance()->transactionDocument().beginTransaction("Change role during candidate calculation").value();
        lastGraph.part->setRole(static_cast<int>(ModelPartRole::SupportEnforcer));
        change.commit();
    }
    finishCandidateBuilds();
    require(!candidateBounds().valid, "Candidate from a former printable role was published");
    require(actions->triggerAction("model.remove_flatten"), "Cannot leave role invalidation check");
    {
        auto change = DocumentManager::instance()->transactionDocument().beginTransaction("Restore printable role").value();
        lastGraph.part->setRole(static_cast<int>(ModelPartRole::Model));
        change.commit();
    }

    const auto replacement = trans::TransDB::create<ModelGeometryDB>();
    const auto copy = vtkSmartPointer<vtkPolyData>::New();
    const auto source = lastGraph.geometry->read();
    copy->DeepCopy(const_cast<vtkPolyData*>(&source.polyData()));
    for (vtkIdType i = 0; i < copy->GetNumberOfPoints(); ++i) {
        double point[3]; copy->GetPoint(i, point);
        copy->GetPoints()->SetPoint(i, point[0] * 3., point[1], point[2]);
    }
    require(replacement->replacePolyData(copy) && replacement->revision() == lastGraph.geometry->revision(),
            "Geometry identity fixture does not have equal revisions");
    require(actions->triggerAction("model.flatten"), "Cannot start geometry identity check");
    {
        auto change = DocumentManager::instance()->transactionDocument().beginTransaction("Replace geometry during candidate calculation").value();
        require(document->detachOwnedChild(lastGraph.geometry->getDBInstanceID()) &&
                document->attachOwnedChild(lastGraph.part->getDBInstanceID(), replacement->getDBInstanceID(),
                                           ModelPartDB::kGeometryRelation), "Cannot replace geometry fixture");
        change.commit();
    }
    finishCandidateBuilds();
    const auto replacedBounds = candidateBounds();
    require(replacedBounds.valid && replacedBounds.getSize().x > 80.f,
            "Candidate was not rebuilt for an equal-revision geometry replacement");
    require(actions->triggerAction("model.remove_flatten"), "Cannot leave geometry identity check");
    std::cout << "Role and equal-revision geometry identity invalidation passed\n";
}

void integrationChecks() {
    registerApplicationModules();
    MenuData::getInstance()->loadMenusFromFile(QStringLiteral(STL_IMPORT_MENUS));
    auto* document = DocumentManager::instance();
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("STL bed fixture").value();
        auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        auto bed = trans::TransDB::create<PrintBedDB>();
        require(definition && bed, "Cannot create test print bed");
        bed->setTemplateDBId(definition->getDBInstanceID());
        transaction.commit();
    }
    const auto first = importAndWait(fixture("box_20x30x40.stl"));
    if (!first.success || first.id.isEmpty()) {
        throw std::runtime_error("Initial valid STL import failed: " + first.error.toStdString());
    }
    const auto baseline = documentState();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    const auto undoCount = transactions.getUndoStackSize();
    const auto redoCount = transactions.getRedoStackSize();
    require(document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB).size() == 1,
            "Initial import did not create exactly one instance");
    for (const auto& name : {"negative/truncated_binary.stl", "negative/empty.stl", "negative/not_a_mesh.stl"}) {
        const auto source = readFile(fixture(name));
        const auto bad = importAndWait(fixture(name));
        require(!bad.success && bad.id.isEmpty() && !bad.error.isEmpty(),
                "Invalid input was published as a successful model");
        require(documentState() == baseline,
                "Failed import changed the document object set or serialized properties");
        require(transactions.getUndoStackSize() == undoCount &&
                transactions.getRedoStackSize() == redoCount,
                "Failed import changed business history");
        require(source == readFile(fixture(name)), "Failed import modified its source");
    }
    const auto recovered = importAndWait(fixture("box_20x30x40_binary.stl"));
    require(recovered.success && !recovered.id.isEmpty() && recovered.id != first.id &&
            document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB).size() == 2,
            "Valid binary import did not recover after rejected inputs");
    const auto after = documentState();
    for (const auto& [id, state] : baseline) {
        // Bed aggregates can legitimately change after adding the second model.
        const auto object = document->getDBInstance(DBInstanceID(id));
        if (object && (object->getTypeID() == AppDBTypes::MODEL_INSTANCE_DB ||
                       object->getTypeID() == AppDBTypes::MODEL_OBJECT_DB ||
                       object->getTypeID() == AppDBTypes::MODEL_PART_DB ||
                       object->getTypeID() == AppDBTypes::MODEL_GEOMETRY_DB ||
                       object->getTypeID() == AppDBTypes::MATERIAL_DB)) {
            require(after.at(id) == state, "Recovery import changed an existing model object");
        }
    }
    std::cout << "Real STL failure, document/history preservation and recovery checks passed\n";
}
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("STL-" + QUuid::createUuid().toString(QUuid::Id128));
    const auto configDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const auto cleanup = qScopeGuard([&] { QDir(configDirectory).removeRecursively(); });
    int result = 0;
    try {
        if (app.arguments().contains("--flatten-round")) roundFlattenChecks();
        else if (app.arguments().contains("--flatten")) flattenChecks();
        else if (app.arguments().contains("--integration")) integrationChecks();
        else loaderChecks();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    ActionManager::getInstance()->cleanupBeforeShutdown();
    ActionHandlerRegistry::instance().clearCache();
    return result;
}
