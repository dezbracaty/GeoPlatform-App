#include <DocumentManager.hpp>
#include <FiberMaskGeometryUtils.hpp>
#include <AppDBTypes.hpp>
#include <FiberMaskDB.hpp>
#include <FiberMaskHandler.hpp>
#include <TransientPolyDataActorDB.hpp>
#include "../TestPickViewport.hpp"
#include <InteractionRuntime.hpp>
#include <FiberMaskBridge.hpp>
#include <AppDBRegistration.hpp>
#include <DBRelationsRegistration.hpp>
#include <ActionHandlerRegistry.hpp>
#include <InteractionRegistration.hpp>
#include <SelectionBridge.hpp>
#include <DBCopyService.hpp>
#include <ActionManager.hpp>
#include <SlicingBackend.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <SliceSettingsBridge.hpp>
#include <SliceSessionBuilder.hpp>
#include <SliceSession.hpp>
#include <STLLoader.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <WindowDB.hpp>
#include <CameraDB.hpp>
#include <CameraNavigationController.hpp>
#include <SceneBounds.hpp>
#include <ModelTranslateWidgetDB.hpp>
#include <TempDBScope.hpp>
#include <ViewportInputRouter.hpp>
#include "TestModelGraphFixture.hpp"
#include <QGuiApplication>
#include <QStandardPaths>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QJsonDocument>
#include <QJsonObject>
#include <vtkCubeSource.h>
#include <vtkReverseSense.h>
#include <vtkAppendPolyData.h>
#include <vtkTriangleFilter.h>
#include <iostream>
#include <stdexcept>
#include <cmath>
#include <utility>
#ifdef FIBER_TEST_VTK
#include <TransientPolyDataActorDBSync.hpp>
#include <DocumentManagerReadView.hpp>
#include <vtkMatrix4x4.h>
#include <vtkPolyDataMapper.h>
#endif

namespace {
class EditTransitionProbe final : public IActionHandlerBase {
public:
    explicit EditTransitionProbe(std::function<void()> entered) : m_entered(std::move(entered)) {}
    HandlerType getHandlerType() const override { return HandlerType::Exclusive; }
    ActionState onEnter(std::shared_ptr<ActionContext>) override { m_entered(); return ActionState::FinishedAndExit; }
    void onExit() override {}
private:
    std::function<void()> m_entered;
};
void require(bool ok, const std::string& message) {
    if (!ok)
        throw std::runtime_error(message);
}
#ifdef FIBER_TEST_VTK
// Exercise the same virtual transform hook used by initial hydration and subsequent updates.
class MaskVtkProjectionProbe : public TransientPolyDataActorDBSync {
public:
    void hydrate(DBInstanceID id) {
        m_id = id;
        setDocumentReadView(
            std::make_shared<DocumentManagerReadView>(*DocumentManager::instance()));
        createActor();
        updateGeometry({});
        applyTransformFromDB();
    }
    void refresh() {
        applyTransformFromDB();
    }
    vtkIdType renderedCells() const {
        return vtkPolyDataMapper::SafeDownCast(m_actor->GetMapper())->GetInput()->GetNumberOfCells();
    }
    Transform::Matrix4 matrix() const {
        Transform::Matrix4 result;
        auto* matrix = m_actor->GetMatrix();
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                result(row, col) = matrix->GetElement(row, col);
        return result;
    }
};
#endif
using Region = FiberMaskDB::Region;
using Shape = FiberMaskDB::Shape;
Region region(Shape shape, Vector3 center, Vector3 size) {
    Region r;
    r.shape = shape;
    r.pose.setPosition(center);
    r.dimensions = size;
    return r;
}
double area(const std::vector<std::array<Vector3, 3>>& triangles) {
    double result = 0;
    for (const auto& t : triangles)
        result += std::abs((t[1].x - t[0].x) * (t[2].y - t[0].y) -
                           (t[1].y - t[0].y) * (t[2].x - t[0].x)) *
                  .5;
    return result;
}
void sectionCheck() {
    auto cube = vtkSmartPointer<vtkCubeSource>::New();
    cube->SetXLength(20);
    cube->SetYLength(20);
    cube->SetZLength(20);
    cube->Update();
    const auto selection = region(Shape::Box, {0, 0, 0}, {6, 8, 2});
    const auto section = FiberMaskGeometryUtils::section(selection, cube->GetOutput(), 0);
    require(section.valid && std::abs(area(section.modelTriangles) - 400) < 1.e-4,
            "Cube section area incorrect: " + std::to_string(area(section.modelTriangles)) +
                " triangles=" + std::to_string(section.modelTriangles.size()));
    require(std::abs(area(section.coveredTriangles) - 48) < 1.e-4,
            "Section shows mask bounds rather than model intersection");
    auto inner = vtkSmartPointer<vtkCubeSource>::New();
    inner->SetXLength(10);
    inner->SetYLength(10);
    inner->SetZLength(20);
    auto reverse = vtkSmartPointer<vtkReverseSense>::New();
    reverse->SetInputConnection(inner->GetOutputPort());
    reverse->ReverseCellsOn();
    auto hollow = vtkSmartPointer<vtkAppendPolyData>::New();
    hollow->AddInputData(cube->GetOutput());
    hollow->AddInputConnection(reverse->GetOutputPort());
    hollow->Update();
    const auto hole = FiberMaskGeometryUtils::section(region(Shape::Box, {0, 0, 0}, {30, 30, 2}),
                                                 hollow->GetOutput(), 0);
    require(hole.valid && std::abs(area(hole.coveredTriangles) - 300) < 1.e-4,
            "Coverage preview filled a model hole");
    const auto empty =
        FiberMaskGeometryUtils::section(region(Shape::Box, {0, 0, 0}, {6, 8, 2}), cube->GetOutput(), 3);
    require(empty.valid && empty.coveredTriangles.empty(),
            "Section outside mask depth still shows coverage");
}
void geometryCheck() {
    require(!FiberMaskDB::validRegion(region(Shape::Box, {0, 0, 0}, {0, 2, 2})),
            "Zero dimension accepted");
    require(!FiberMaskDB::validRegion(region(Shape::Box, {0, 0, 0}, {1000001, 2, 2})),
            "App accepted dimensions exceeding the SDK coordinate limit");
    auto reflected = region(Shape::Box, {0, 0, 0}, {2, 2, 2});
    auto reflection = reflected.pose.getMatrix().eval();
    reflection(0, 0) = -1;
    reflected.pose.setMatrix(reflection);
    require(!FiberMaskDB::validRegion(reflected), "App accepted a reflected mask-local pose");
    require(!FiberMaskGeometryUtils::pointOnPlane({0, 0, 2}, {1, 0, 0}, {0, 0, 0}, {0, 0, 1}),
            "Parallel ray guessed a point");
    const auto hit = FiberMaskGeometryUtils::pointOnPlane({0, 0, 2}, {0, 0, -1}, {0, 0, 0}, {0, 0, 1});
    require(hit && std::abs(hit->z) < 1.e-6, "Plane ray intersection incorrect");
    for (auto shape : {Shape::Box, Shape::Cylinder, Shape::Sphere}) {
        auto r = region(shape, {0, 0, 0}, {2, 2, 2});
        auto display = FiberMaskGeometryUtils::createMesh(r.shape, r.dimensions);
        require(display && display->GetNumberOfCells() > 0, "Shape has no display geometry");
    }

}
void send(ActionManager& handler, DBInstanceID view, QEvent::Type type, QPointF pos,
          Qt::KeyboardModifiers mods = Qt::ControlModifier | Qt::AltModifier) {
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, pos, pos, pos, button, buttons, mods);
    MouseInputEvent input{std::uint64_t(view.getValue()), &event};
    const bool handled = type == QEvent::MouseButtonPress     ? handler.onMousePressEvent(input)
                         : type == QEvent::MouseButtonRelease ? handler.onMouseReleaseEvent(input)
                                                              : handler.onMouseMoveEvent(input);
    if (!handled) {
        const auto camera = CameraNavigationController::currentCamera();
        const auto window = DocumentManager::instance()->getDB<WindowDB>(view);
        const auto ray = window->getCoordinateSystem()->rayFromScreen(pos);
        std::cerr << "Drawing failure: perspective=" << camera->isPerspective()
                  << " ray.origin=" << ray.origin.x << ',' << ray.origin.y << ',' << ray.origin.z
                  << " ray.direction=" << ray.direction.x << ',' << ray.direction.y << ',' << ray.direction.z << '\n';
    }
    require(handled,
            "Actual handler did not consume drawing input at " + std::to_string(pos.x()) + "," + std::to_string(pos.y()) + ": type=" + std::to_string(int(type)) +
                " active=" + std::to_string(FiberMaskBridge::instance()->active()) + " stage=" +
                FiberMaskBridge::instance()->state().value("stage").toString().toStdString() +
                " error=" +
                FiberMaskBridge::instance()->state().value("error").toString().toStdString());
}
QPointF screen(const std::shared_ptr<WindowDB>& window, Vector3 p) {
    const auto s = window->getCoordinateSystem()->screenFromWorld(p);
    return {s.x, s.y};
}
void interactionCheck(const TestModelGraphFixture& graph, const std::string& name) {
    auto* doc = DocumentManager::instance();
    auto* bridge = FiberMaskBridge::instance();
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false);
    const auto bounds = graph.instance->worldBounds();
    const auto center = bounds.getCenter();
    const auto size = bounds.getSize();
    const float extent = std::max({size.x, size.y, size.z, 10.f});
    camera->setPosition(center + Vector3(extent * .7f, -extent * .9f, extent * 1.5f));
    camera->setTarget(center);
    camera->setUpVector({0, 0, 1});
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::PERSPECTIVE);
    auto window = trans::TransDB::create<WindowDB>();
    doc->registerDBInstance(window, AppDBTypes::WINDOW_DB);
    require(window->bindCameraId(camera->getDBInstanceID()), "Camera binding failed");
    window->getCoordinateSystem()->setLogicalViewportSize({900, 700});
    window->updateActiveCamera();
    require(doc->setActiveWindow(window->getDBInstanceID()), "Active drawing view unavailable");
    // Pick a real visible triangle by casting projected vertices/centroids through the model BVH.
    Vector3 anchor;
    bool found = false;
    const auto read = graph.geometry->read();
    auto& data = const_cast<vtkPolyData&>(read.polyData());
    for (vtkIdType i = 0; i < data.GetNumberOfCells() && !found; ++i) {
        vtkIdType n = 0;
        const vtkIdType* ids = nullptr;
        data.GetCellPoints(i, n, ids);
        if (n != 3)
            continue;
        Vector3 centroid{0, 0, 0};
        for (int v = 0; v < 3; ++v) {
            double p[3];
            data.GetPoint(ids[v], p);
            centroid = centroid + Vector3(p[0] / 3, p[1] / 3, p[2] / 3);
        }
        const auto ray = window->getCoordinateSystem()->rayFromScreen(screen(window, centroid));
        if (auto hit = graph.instance->intersectWorldRay(ray.origin, ray.direction)) {
            anchor = hit->objectLocalPosition;
            found = true;
        }
    }
    require(found, name + ": no source-model ray hit");
    const auto full = FiberMaskGeometryUtils::section(
        region(Shape::Box, center, {size.x + 2, size.y + 2, size.z + 2}), &data, center.z);
    require(full.valid && !full.modelTriangles.empty(), name + ": real model section unavailable");
    require(std::abs(area(full.modelTriangles) - area(full.coveredTriangles)) < .01,
            name + ": full coverage differs from model section");
    require(window->getCoordinateSystem()->projectionSnapshot().isValid(),
            "Fixture projection invalid before entering");
    TestPickViewport::Attachment attachment;
    attachment.viewId = window->getDBInstanceID();
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(900, 700);
    TestPickViewport::attach(attachment);
    // Ordinary models still use the original handler and transaction lifecycle.
    auto& ordinaryDispatch = *ActionManager::getInstance();
    auto& ordinaryTx = DocumentManager::instance()->transactionDocument();
    require(ordinaryDispatch.triggerAction("selection.clear"), "Cannot activate ordinary selection");
    ordinaryTx.clearHistory();
    const auto ordinaryPose = graph.instance->getTransform();
    const auto ordinaryCamera = camera->getPosition();
    const auto ordinaryGrab = screen(window, anchor).toPoint();
    send(ordinaryDispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, ordinaryGrab, Qt::NoModifier);
    send(ordinaryDispatch, window->getDBInstanceID(), QEvent::MouseMove, ordinaryGrab + QPoint(1, 1), Qt::NoModifier);
    require(graph.instance->getTransform() == ordinaryPose && !ordinaryTx.canUndo(),
            "Ordinary model lost its new-selection drag threshold");
    send(ordinaryDispatch, window->getDBInstanceID(), QEvent::MouseMove, ordinaryGrab + QPoint(24, 12), Qt::ShiftModifier);
    send(ordinaryDispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, ordinaryGrab + QPoint(24, 12), Qt::ShiftModifier);
    const auto ordinaryDelta = graph.instance->getPosition() - ordinaryPose.getPosition();
    require((std::abs(ordinaryDelta.x) > .01f || std::abs(ordinaryDelta.y) > .01f) &&
                ordinaryDelta.z == 0 && std::abs(ordinaryDelta.x - std::round(ordinaryDelta.x)) < .001f &&
                std::abs(ordinaryDelta.y - std::round(ordinaryDelta.y)) < .001f &&
                camera->getPosition() == ordinaryCamera,
            "Ordinary model movement, Shift snapping or camera ownership regressed");
    require(ordinaryTx.undo() && graph.instance->getTransform() == ordinaryPose && !ordinaryTx.canUndo(),
            "Ordinary model move no longer undoes as one gesture");
    require(ordinaryTx.redo() && graph.instance->getTransform() != ordinaryPose,
            "Ordinary model movement cannot redo");
    require(ordinaryTx.undo(), "Cannot restore ordinary model pose");
    SelectionBridge::instance()->setSelectedObjects({graph.instance->getDBInstanceID()});
    DocumentManager::instance()->transactionDocument().clearHistory();
    require(bridge->enterSelectedModel(), name + ": QML bridge/action entry failed");
    auto handlerPointer = std::dynamic_pointer_cast<FiberMaskHandler>(
        ActionHandlerRegistry::instance().getHandler(QStringLiteral("model.fiberMask")));
    require(handlerPointer && handlerPointer->isActive(),
            name + ": tool failed to activate through ActionManager");
    require(camera->getPosition().z > center.z &&
                std::hypot(camera->getPosition().x - center.x, camera->getPosition().y - center.y) < .001,
            "Entering the tool did not switch the active camera to top view");
    require(!DocumentManager::instance()->transactionDocument().canUndo(), "Camera entry polluted undo history");
    auto& transactions = DocumentManager::instance()->transactionDocument();
    transactions.clearHistory();
    require(doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation)
                .empty(),
            "Opening tool created a mask");
    auto& dispatch = *ActionManager::getInstance();
    // Normal left drags must reach the existing background camera handler.
    const auto originalCameraPosition = camera->getPosition();
    {
        TransientUpdateGuard cameraSetup;
        camera->setOrbitMode(true);
        camera->updateOrbitParameters(center, .3f, .4f, extent * 2);
    }
    const auto angleBefore = camera->getHorizontalAngle();
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, {450, 350}, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, {490, 370}, Qt::NoModifier);
    require(std::abs(camera->getHorizontalAngle() - angleBefore) > .001,
            "Mask tool intercepted an ordinary camera drag");
    require(bridge->state().value("stage").toInt() == 0,
            "Ordinary camera drag began drawing a mask");
    const auto cameraBeforeCtrl = camera->getHorizontalAngle();
    QKeyEvent ctrlWhileOrbit(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    dispatch.onKeyPressEvent(&ctrlWhileOrbit);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, {520, 385}, Qt::ControlModifier);
    require(std::abs(camera->getHorizontalAngle() - cameraBeforeCtrl) > .001 &&
                bridge->state().value("stage").toInt() == 0,
            "Ctrl hijacked an already active camera gesture");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, {520, 385},
         Qt::ControlModifier);
    const auto releasedCameraPosition = camera->getPosition();
    QMouseEvent idleMove(QEvent::MouseMove, QPointF(530, 390), QPointF(530, 390), QPointF(530, 390),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    dispatch.onMouseMoveEvent(
        MouseInputEvent{std::uint64_t(window->getDBInstanceID().getValue()), &idleMove});
    require(camera->getPosition() == releasedCameraPosition,
            "Mask tool swallowed the camera release and left orbit armed");
    {
        TransientUpdateGuard cameraSetup;
        camera->setOrbitMode(false);
        camera->setPosition(originalCameraPosition);
        camera->setTarget(center);
        camera->setUpVector({0, 1, 0});
    }
    window->updateActiveCamera();
    const auto centerScreen = screen(window, center);
    QMouseEvent hover(QEvent::MouseMove, centerScreen, centerScreen, centerScreen, Qt::NoButton,
                      Qt::NoButton, Qt::NoModifier);
    dispatch.onMouseMoveEvent(
        MouseInputEvent{std::uint64_t(window->getDBInstanceID().getValue()), &hover});
    require(!bridge->state().value("snapped").toBool(),
            "Free positioning enabled snapping without Ctrl");
    QKeyEvent ctrlPress(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    QKeyEvent ctrlRelease(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
    dispatch.onKeyPressEvent(&ctrlPress);
    require(bridge->state().value("snapped").toBool() == bool(graph.instance->snapGeometry()),
            "Drawing bypassed the source DB snap geometry contract");
    dispatch.onKeyReleaseEvent(&ctrlRelease);
    require(!bridge->state().value("snapped").toBool(),
            "Ctrl release retained a snapped candidate");
    QPointF freePoint;
    bool foundFreePoint = false;
    for (int y = 30; y < 670 && !foundFreePoint; y += 80)
        for (int x = 30; x < 870 && !foundFreePoint; x += 80) {
            const auto ray = window->getCoordinateSystem()->rayFromScreen(QPointF(x, y));
            if (!graph.instance->intersectWorldRay(ray.origin, ray.direction) &&
                FiberMaskGeometryUtils::pointOnPlane(ray.origin, ray.direction, center, {0, 0, 1})) {
                freePoint = {double(x), double(y)};
                foundFreePoint = true;
            }
        }
    require(foundFreePoint, name + ": no off-model drawing location available");
    bridge->request("new");
    require(bridge->state().value("creating").toBool() &&
                !bridge->state().value("creationDragging").toBool(),
            "New did not immediately enter creation mode");
    const auto click = [&](QPointF p, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, p, modifiers);
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, p, modifiers);
    };
    const auto move = [&](QPointF p, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QMouseEvent hoverEvent(QEvent::MouseMove, p, p, p, Qt::NoButton, Qt::NoButton, modifiers);
        dispatch.onMouseMoveEvent(MouseInputEvent{
            std::uint64_t(window->getDBInstanceID().getValue()), &hoverEvent});
    };
    if (name == "cube") {
        const auto mesh = graph.instance->parts().front()->geometry()->read();
        require(mesh.snapIndices().points.size() == 8 && mesh.snapIndices().edges.size() == 12,
                "Cube snapping kept triangulation diagonals or duplicate vertices");
        const auto lower = graph.instance->worldBounds().min;
        const auto upper = graph.instance->worldBounds().max;
        const auto corner = screen(window, {lower.x, lower.y, upper.z});
        const auto edge = screen(window, {upper.x, (lower.y + upper.y) / 2, upper.z});
        const auto viewId = window->getDBInstanceID().getValue();
        auto* router = ViewportInputRouter::getInstance();
        const auto hoverAt = [&](QPointF p, Qt::KeyboardModifiers mods = {}) {
            router->pushMouseEvent(viewId, "move", Qt::NoButton, Qt::NoButton, {}, mods, false,
                                   p.x(), p.y(), p.x(), p.y(), p.x(), p.y());
        };
        const auto alt = [&](bool down) {
            router->pushKeyEvent(viewId, false, 1, false, Qt::Key_Alt, Qt::NoModifier,
                                 0, {}, down ? 0 : 1);
        };
        hoverAt(corner + QPointF(2, 2));
        alt(true);
        QElapsedTimer timer;
        timer.start();
        while (!bridge->state().value("snapped").toBool() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        require(bridge->state().value("snapped").toBool(), "Stationary Alt press missed the corner");
        alt(false);
        require(!bridge->state().value("snapped").toBool(), "Stationary Alt release retained a snap");
        alt(true);
        click(corner + QPointF(2, 2), Qt::AltModifier);
        hoverAt(edge, Qt::AltModifier);
        const auto draft = bridge->state();
        require(draft.value("snapped").toBool() &&
                    std::abs(draft.value("width").toDouble() - (upper.x - lower.x)) < .001 &&
                    std::abs(draft.value("length").toDouble() - (upper.y - lower.y) / 2) < .001,
                "Edge midpoint did not preview dimensions from the snapped corner");
        click(edge, Qt::AltModifier);
        require(bridge->state().value("stage").toInt() == 2 &&
                    !bridge->state().value("snapped").toBool() &&
                    bridge->state().value("width") == draft.value("width") &&
                    bridge->state().value("length") == draft.value("length"),
                "Locking B changed its snap preview or retained it into C");
        bridge->request("cancelNew");
        bridge->request("new");

        CameraNavigationController::setPreset(CameraPresetView::Isometric, camera);
        const Vector3 sourceCorner{lower.x, lower.y, upper.z};
        const Vector3 sourceEdge{upper.x, (lower.y + upper.y) / 2, upper.z};
        const auto tiltedCorner = screen(window, sourceCorner);
        const auto landingCorner = screen(window, lower);
        require(std::hypot(tiltedCorner.x() - landingCorner.x(),
                           tiltedCorner.y() - landingCorner.y()) > 12,
                "Tilted fixture did not separate the rendered corner from the landing");
        hoverAt(tiltedCorner);
        alt(true);
        timer.restart();
        while (!bridge->state().value("snapped").toBool() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        require(bridge->state().value("snapped").toBool(),
                "Tilted A did not snap to the visible source corner");
        click(tiltedCorner, Qt::AltModifier);
        const auto tiltedEdge = screen(window, sourceEdge);
        hoverAt(tiltedEdge, Qt::AltModifier);
        const auto tiltedDraft = bridge->state();
        require(tiltedDraft.value("snapped").toBool() &&
                    std::abs(tiltedDraft.value("width").toDouble() - (upper.x - lower.x)) < .001 &&
                    std::abs(tiltedDraft.value("length").toDouble() - (upper.y - lower.y) / 2) < .001,
                "Tilted B did not project the visible edge hit to the drawing plane");
        click(tiltedEdge, Qt::AltModifier);
        require(bridge->state().value("stage").toInt() == 2 &&
                    bridge->state().value("width") == tiltedDraft.value("width") &&
                    bridge->state().value("length") == tiltedDraft.value("length"),
                "Tilted B click differed from its projected preview");
        const auto heightPoint = screen(window, sourceCorner);
        hoverAt(heightPoint);
        alt(true);
        const auto cornerHeight = bridge->state();
        require(cornerHeight.value("snapped").toBool() &&
                    std::abs(cornerHeight.value("height").toDouble() - (upper.z - lower.z)) < .001,
                "Stationary C Alt press missed the source corner height");
        alt(false);
        require(!bridge->state().value("snapped").toBool(),
                "Stationary C Alt release retained the corner");
        const auto heightEdge = screen(window, sourceEdge);
        hoverAt(heightEdge, Qt::AltModifier);
        const auto edgeHeight = bridge->state();
        require(edgeHeight.value("snapped").toBool() &&
                    std::abs(edgeHeight.value("height").toDouble() - (upper.z - lower.z)) < .001 &&
                    edgeHeight.value("width") == tiltedDraft.value("width") &&
                    edgeHeight.value("length") == tiltedDraft.value("length"),
                "C edge snap changed the locked footprint or used the wrong height");
        click(heightEdge, Qt::AltModifier);
        require(bridge->state().value("stage").toInt() == 3 &&
                    !bridge->state().value("snapped").toBool() &&
                    bridge->state().value("height") == edgeHeight.value("height") &&
                    bridge->state().value("width") == edgeHeight.value("width") &&
                    bridge->state().value("length") == edgeHeight.value("length"),
                "C click did not lock its preview dimensions or clear the feedback");
        bridge->request("cancelNew");
        bridge->request("new");
    }
    click(freePoint);
    click(freePoint);
    require(bridge->state().value("creating").toBool() &&
                !bridge->state().value("creationDragging").toBool() &&
                bridge->state().value("stage").toInt() == 1 &&
                !bridge->state().value("error").toString().isEmpty(),
            "A coincident corner did not leave the first point available for retry");
    bridge->request("cancelNew");
    require(bridge->active() && !bridge->state().value("creating").toBool() &&
                !transactions.canUndo(),
            "Cancel creation closed the tool or persisted a draft");
    bridge->request("new");
    click(freePoint);
    require(bridge->state().value("stage").toInt() == 1 &&
                !bridge->state().value("creationDragging").toBool(),
            "A click in empty space failed to set the first local-plane point");
    const auto cameraDuringDrawing = camera->getPosition();
    const auto draftBody = [&] {
        for (const auto& object : doc->getDBInstancesByType(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
            const auto actor = std::dynamic_pointer_cast<TransientPolyDataActorDB>(object);
            if (actor && actor->getVisible() && actor->usesCellColors() && actor->drawsOnTop())
                return actor;
        }
        return std::shared_ptr<TransientPolyDataActorDB>{};
    };
    move(freePoint + QPointF(35, 25));
    const auto selectedPreview = [&]() {
        return doc->getDB<TransientPolyDataActorDB>(SelectionBridge::instance()->selectedId());
    };
    const auto body = draftBody();
    require(body && body->getGeometry()->GetNumberOfCells() > 0, "No footprint preview on hover");
    const auto firstSize = body->localBounds().getSize();
    move(freePoint + QPointF(70, 50), Qt::AltModifier);
    require(body->localBounds().getSize().x > firstSize.x * 1.1,
            "Draft geometry only updated after mouse release");
    require(!transactions.canUndo() && doc->getOwnedChildren(graph.instance->getDBInstanceID(),
                                                             FiberMaskDB::kOwnerRelation)
                                           .empty(),
            "Live drawing persisted an unfinished mask");
    require(camera->getPosition() == cameraDuringDrawing,
            "Hovering the outline moved the camera");
    require(!bridge->state().value("snapped").toBool(), "Alt reported a fictional snap");
    click(freePoint + QPointF(70, 50));
    require(bridge->state().value("stage").toInt() == 2 &&
                camera->getPosition() != cameraDuringDrawing && !transactions.canUndo(),
            "Locking B did not enter height at an oblique camera angle without persisting");
    bridge->request("dimensions", {{"height", -1.f}});
    require(!bridge->state().value("canConfirm").toBool() &&
                !bridge->state().value("error").toString().isEmpty(),
            "A negative draft height did not report an error");
    bridge->request("dimensions", {{"height", size.z}});
    require(bridge->state().value("stage").toInt() == 3 &&
                bridge->state().value("canConfirm").toBool() && !transactions.canUndo(),
            "Entering a valid height failed to prepare review without persisting");
    QKeyEvent reviewReturn(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    dispatch.onKeyPressEvent(&reviewReturn);
    require(!transactions.canUndo(), "Viewport Return saved an unconfirmed box");
    bridge->request("confirm");
    require(doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation).size() == 1 &&
                !bridge->state().value("creating").toBool() &&
                !bridge->state().value("editing").toBool() &&
                !doc->getDBInstance(body->getDBInstanceID()),
            "Confirm did not return to the list with one saved mask");
    require(transactions.undo(), "Free drawing cannot undo");
    require(!transactions.canUndo(), "Free drawing created more than one transaction");
    QCoreApplication::processEvents();
    // Settle deferred selection-widget cleanup from the preceding fixture before measuring drafts.
    transactions.clearHistory();
    bridge->request("new", {{"shape", 0}});
    const auto beforeGlobal = GeoPlatform::SlicingBackend::instance().configSnapshot();
    const auto parameter = [&](const QString& key) {
        for (const auto& value : bridge->parameters())
            if (value.toMap().value("key").toString() == key)
                return value.toMap();
        throw std::runtime_error("Missing mask parameter: " + key.toStdString());
    };
    require(parameter("fiber_contour_include_holes").value("type") == "bool",
            "Hole-contour option is missing");
    require(parameter("reinforced_infill_pattern").value("options").toList().size() == 2 &&
                parameter("fiber_resin_fill_pattern").value("options").toList().size() == 6,
            "Fiber or resin infill choices do not match the configuration catalog");
    const auto initialInfill = parameter("generate_reinforced_infills").value("value");
    bridge->request("parameter", {{"key", "generate_reinforced_infills"}, {"value", "1"}});
    require(parameter("reinforced_infill_pattern").value("enabled").toBool(),
            "Enabling regional infill did not enable its pattern options");
    bridge->request("parameter", {{"key", "reinforced_infill_pattern"}, {"value", "concentric"}});
    require(parameter("fiber_concentric_corner_stabilization_length").value("enabled").toBool() &&
                !parameter("fiber_infill_angle_sequence").value("enabled").toBool(),
            "Regional pattern dependencies did not follow the chosen pattern");
    bridge->request("parameter", {{"key", "generate_reinforced_infills"}, {"value", initialInfill}});
    require(parameter("generate_reinforced_infills").value("value") == initialInfill,
            "Editing a boolean mask parameter did not apply its value directly");
    bridge->request("parameter", {{"key", "fiber_corner_stabilization_length"}, {"value", "3"}});
    anchor = center + Vector3(-size.x * .25f, -size.y * .25f, -size.z * .5f);
    window->updateActiveCamera();
    click(screen(window, anchor));
    click(screen(window, anchor + Vector3(3, 4, 0)));
    require(bridge->state().value("stage").toInt() == 2 &&
                !transactions.canUndo(),
            name + ": draft did not reach height without persisting");
    bridge->request("dimensions", {{"height", size.z}});
    bridge->request("confirm");
    auto ids =
        doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation);
    require(ids.size() == 1, "Confirmation did not create exactly one mask");
    auto mask = doc->getDB<FiberMaskDB>(ids.front());
    require(bridge->selectMask(ids.front().getValue()), "Saved mask cannot be opened from the list");
    const auto savedParameters = QJsonDocument::fromJson(QByteArray::fromStdString(mask->getParameterOverridesJson())).object();
    require(savedParameters.size() == 3 && savedParameters.contains("generate_reinforced_infills") &&
                savedParameters.contains("reinforced_infill_pattern") &&
                savedParameters.contains("fiber_corner_stabilization_length") &&
                !savedParameters.contains("fiber_width"),
            "Mask persistence captured inherited values or lost explicit edits");
    require(mask->getOrder() == 1, "First mask has no persistent coverage order");
    // Capture formal objects even when hidden/disabled; edits after capture cannot affect the worker.
    {
        const bool visible = mask->getVisible();
        const bool enabled = mask->getEnabled();
        const auto parameters = mask->getParameterOverridesJson();
        const auto dimensions = mask->getDimensions();
        TransientUpdateGuard transient;
        ImmediateNotifyGuard immediate;
        const auto bedTemplate = trans::TransDB::create<PrintBedTemplateDB>();
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(bedTemplate->getDBInstanceID());
        graph.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        mask->setVisible(false);
        mask->setEnabled(false);
        SliceSessionBuilder::Request request;
        request.modelIds = {graph.instance->getDBInstanceID()};
        request.generateGcode3mf = false;
        const auto captured = SliceSessionBuilder::capture(request);
        require(bool(captured), "Mask capture failed: " + captured.error);
        mask->setVisible(true);
        mask->setEnabled(true);
        mask->setDimensions({dimensions.x + 1, dimensions.y, dimensions.z});
        mask->setParameterOverridesJson("{}");
        const auto built = SliceSessionBuilder::build(*captured.request);
        require(bool(built), "Captured mask request failed: " + built.error);
        const auto& inputs = built.session->request.objects.front().fiber_masks;
        require(inputs.size() == 1 && inputs.front().id == std::to_string(ids.front().getValue()),
                "Slice capture included preview DBs or lost the formal mask");
        require(!inputs.front().enabled && inputs.front().dimensions_mm[0] == dimensions.x &&
                    inputs.front().settings.empty(),
                "Worker mask input followed live edits or filtered hidden/disabled masks");
        mask->setVisible(visible);
        mask->setEnabled(enabled);
        mask->setDimensions(dimensions);
        mask->setParameterOverridesJson(parameters);
    }
    const auto original = mask->getTransform();
    const auto savedName = QString::fromStdString(mask->getDisplayName());
    const auto savedWidth = mask->getDimensions().x;
    const auto savedFiberWidth = parameter("fiber_width").value("value");
    require(beforeGlobal.has_value(), "Base configuration is unavailable for mask priority regression");
    const auto baseFiberWidth = beforeGlobal->value("fiber_width");
    require(baseFiberWidth.has_value(), "Base fiber width is unavailable");
    auto& backend = GeoPlatform::SlicingBackend::instance();
    const std::string changedBaseWidth = *baseFiberWidth == "2" ? "3" : "2";
    require(bool(backend.setConfigValue("fiber_width", changedBaseWidth)), "Cannot change the base configuration");
    require(QMetaObject::invokeMethod(SliceSettingsBridge::instance(), "settingsChanged"),
            "Cannot refresh mask parameters after a model setting change");
    require(parameter("fiber_width").value("value").toString().toDouble() == std::stod(changedBaseWidth) &&
                QJsonDocument::fromJson(QByteArray::fromStdString(mask->getParameterOverridesJson())).object() == savedParameters,
            "Unedited mask value stopped inheriting or the base edit changed persisted overrides");
    require(bool(backend.setConfigValue("fiber_width", *baseFiberWidth)), "Cannot restore the base configuration");
    QMetaObject::invokeMethod(SliceSettingsBridge::instance(), "settingsChanged");
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", savedFiberWidth}});
    require(parameter("fiber_width").value("overridden").toBool(),
            "An explicit edit equal to the base did not establish an override");
    require(bool(backend.setConfigValue("fiber_width", changedBaseWidth)), "Cannot change the base for explicit override");
    QMetaObject::invokeMethod(SliceSettingsBridge::instance(), "settingsChanged");
    require(parameter("fiber_width").value("value") == savedFiberWidth,
            "Explicit regional width followed the changed base");
    bridge->request("parameter", {{"key", "fiber_width"}, {"inherit", true}});
    require(!parameter("fiber_width").value("overridden").toBool() &&
                parameter("fiber_width").value("value").toString().toDouble() == std::stod(changedBaseWidth),
            "Restoring inheritance did not use the SDK baseline");
    require(bool(backend.setConfigValue("fiber_width", *baseFiberWidth)), "Cannot restore the base after inheritance check");
    QMetaObject::invokeMethod(SliceSettingsBridge::instance(), "settingsChanged");
    bridge->request("name", {{"value", "Unsaved viewport edit"}});
    bridge->request("dimensions", {{"width", savedWidth + .5f}});
    bridge->request("parameter", {{"key", "fiber_corner_stabilization_length"}, {"value", "4"}});
    const auto editCameraPosition = camera->getPosition();
    const auto editCameraUp = camera->getUpVector();
    const auto editCameraHorizontal = camera->getHorizontalAngle();
    const auto editCameraVertical = camera->getVerticalAngle();
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress,
         screen(window, mask->getPosition()), Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease,
         screen(window, mask->getPosition()), Qt::NoModifier);
    require(bridge->state().value("name") == "Unsaved viewport edit" &&
                std::abs(bridge->state().value("width").toFloat() - savedWidth - .5f) < .001 &&
                parameter("fiber_corner_stabilization_length").value("value").toDouble() == 4.0 &&
                camera->getPosition() == editCameraPosition,
            "Clicking the selected mask discarded its draft or started a camera gesture");
    {
        TransientUpdateGuard guard;
        camera->setHorizontalAngle(editCameraHorizontal);
        camera->setVerticalAngle(editCameraVertical);
        camera->setPosition(editCameraPosition);
        camera->setUpVector(editCameraUp);
    }
    require(bridge->selectMask(ids.front().getValue()) &&
                bridge->state().value("name") == "Unsaved viewport edit",
            "Clicking the current list selection discarded its draft");
    bridge->request("name", {{"value", savedName}});
    bridge->request("dimensions", {{"width", savedWidth}});
    bridge->request("parameter", {{"key", "fiber_corner_stabilization_length"}, {"value", "3"}});
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", "0"}});
    const auto parameterFailure = bridge->state().value("error").toString();
    require(!parameterFailure.isEmpty() && !bridge->state().value("canConfirm").toBool(),
            "Invalid parameter did not block save");
    require(!dispatch.triggerAction("model.slice", {{"modelId", graph.instance->getDBInstanceID().getValue()}}) &&
                bridge->active() && handlerPointer->isActive(),
            "Slicing discarded an invalid mask draft instead of refusing the transition");
    require(!dispatch.triggerAction("model.fiberMask", {{"modelId", graph.instance->getDBInstanceID().getValue()}}) &&
                bridge->state().value("error") == parameterFailure,
            "Switching tools discarded an invalid mask draft");
    require(parameter("fiber_width").value("value") == "0" &&
                !parameter("fiber_width").value("error").toString().isEmpty(),
            "Rejected parameter input was silently replaced by the previous value");
    bridge->request("section", {{"show", false}});
    bridge->request("name", {{"value", savedName}});
    bridge->request("parameter", {{"key", "fiber_corner_stabilization_length"}, {"value", "3"}});
    require(bridge->state().value("error") == parameterFailure &&
                !bridge->state().value("canConfirm").toBool() && !bridge->finish(),
            "An unrelated operation cleared a parameter error or allowed Done to exit");
    bridge->request("new");
    require(bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue(),
            "Starting another mask discarded a rejected parameter edit");
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", "0.5"}});
    require(bridge->state().value("canConfirm").toBool() &&
                parameter("fiber_width").value("error").toString().isEmpty(),
            "Correcting a parameter did not clear its error");
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", "0"}});
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", savedFiberWidth}});
    require(bridge->state().value("canConfirm").toBool() &&
                parameter("fiber_width").value("value") == savedFiberWidth,
            "Correcting rejected input did not restore a valid mask value");
    require(mask->getParameterOverridesJson().find("fiber_corner_stabilization_length") !=
                std::string::npos,
            "Parameter override lost");
    require(std::abs(mask->getDimensions().z - size.z) < .001 &&
                std::abs(mask->getPosition().z - center.z) < .001,
            "Mask does not span the source model's full height");
    require(!std::dynamic_pointer_cast<TransientPolyDataActorDB>(mask),
            "Authored MaskDB still uses the runtime preview base");
    if (beforeGlobal)
        require(GeoPlatform::SlicingBackend::instance().configSnapshot()->values() ==
                    beforeGlobal->values(),
                "Regional edit mutated global slicer configuration");
    require(transactions.undo(), "Create undo unavailable");
    require(!doc->getDB<FiberMaskDB>(ids.front()), "Undo retained a mask");
    require(!transactions.canUndo(), "Creation required more than one undo");
    require(transactions.redo(), "Create redo unavailable");
    require(doc->getOwner(ids.front()) == graph.instance->getDBInstanceID(), "Redo lost ownership");
    mask = doc->getDB<FiberMaskDB>(ids.front());
    require(bridge->selectMask(ids.front().getValue()), "List cannot select a mask");
    // Pick a height with the mouse in an orthographic view.
    {
        TransientUpdateGuard cameraSetup;
        camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
        camera->setOrthographicSize(extent * 4);
    }
    const auto secondAnchor = anchor + Vector3(8, 0, 0);
    bridge->request("new");
    window->updateActiveCamera();
    click(screen(window, secondAnchor));
    click(screen(window, secondAnchor + Vector3(3, 4, 0)));
    window->updateActiveCamera();
    const auto expectedHeight = size.z * .65f;
    const auto upperCorner = screen(window, secondAnchor + Vector3(3, 4, expectedHeight));
    const auto lowerCorner = screen(window, secondAnchor + Vector3(3, 4, expectedHeight * .5f));
    move(lowerCorner);
    const auto heightPreview = draftBody();
    require(heightPreview && heightPreview->isTempDB() &&
                std::abs(bridge->state().value("height").toFloat() - expectedHeight * .5f) < .6f,
            "Hover did not preview the lower height along the local axis");
    const auto lowerBounds = heightPreview->localBounds();
    move(upperCorner);
    require(std::abs(bridge->state().value("height").toFloat() - expectedHeight) < .6f &&
                heightPreview->localBounds().max.z > lowerBounds.max.z,
            "Moving without clicking failed to update both height and the temporary DB geometry");
    click(upperCorner);
    require(bridge->state().value("stage").toInt() == 3 &&
                doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation).size() == 1,
            "The third click did not reach review without persisting");
    bridge->request("confirm");
    auto consecutive = doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation);
    require(consecutive.size() == 2 && !doc->getDBInstance(heightPreview->getDBInstanceID()),
            "Confirm did not replace the height preview with exactly one saved mask");
    QCoreApplication::processEvents();
    const auto groupForModel = [&]() {
        for (const auto& value : bridge->modelGroups()) {
            const auto group = value.toMap();
            if (group.value("id").toULongLong() == graph.instance->getDBInstanceID().getValue())
                return group;
        }
        return QVariantMap{};
    };
    require(groupForModel().value("count").toInt() == 2, "Model list did not count consecutive masks");
    require(transactions.undo(), "Second drawing cannot undo");
    QCoreApplication::processEvents();
    require(groupForModel().value("count").toInt() == 1, "Undo did not update the model mask count");
    require(transactions.redo(), "Second drawing cannot redo");
    QCoreApplication::processEvents();
    require(groupForModel().value("count").toInt() == 2, "Redo did not update the model mask count");
    const auto secondId = consecutive.front() == ids.front() ? consecutive.back() : consecutive.front();
    require(doc->getDB<FiberMaskDB>(secondId)->getOrder() > mask->getOrder(),
            "Create redo did not preserve mask coverage order");
    require(bridge->selectMask(secondId.getValue()), "Second mask selection failed");
    bridge->request("name", {{"value", "Saved when switching"}});
    bridge->request("locate");
    window->updateActiveCamera();
    // Ordinary clicks select saved masks and still leave camera gestures available.
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, screen(window, mask->getPosition()), Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, screen(window, mask->getPosition()), Qt::NoModifier);
    require(bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue(),
            "Viewport click did not select the existing mask");
    require(doc->getDB<FiberMaskDB>(secondId)->getDisplayName() == "Saved when switching",
            "Switching viewport selection discarded the previous draft");
    require(selectedPreview() && selectedPreview()->getVisible() && selectedPreview()->getTransformMatrix().isApprox(mask->worldTransform()),
            "Selected mask has no matching highlight preview");
    require(selectedPreview() && bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue(),
            "Mask selection did not use the ordinary SelectionBridge");
    // Invalid dimensions still block saving after removing the full-height constraint.
    for (const auto height : {0.f, -1.f}) {
        bridge->request("dimensions", {{"height", height}});
        require(!bridge->state().value("canConfirm").toBool(), "Invalid Box height enabled saving");
        bridge->request("confirm");
        require(mask->getDimensions().z == size.z, "Invalid Box height was persisted");
    }
    bridge->request("dimensions", {{"height", size.z}});
    const auto beforeMove = mask->getTransform();
    const auto beforeDimensions = mask->getDimensions();
    const auto undoBeforeMove = transactions.getNextUndoDescription();
    const auto moveCamera = camera->getPosition();
    const auto grab = screen(window, mask->getPosition()).toPoint() + QPoint(1, 1);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, grab, Qt::NoModifier);
    require(mask->getTransform() == beforeMove && transactions.getNextUndoDescription() == undoBeforeMove,
            "A mask click moved the object or created an empty undo record");
    require(selectedPreview()->isTempDB() && selectedPreview()->getDBInstanceID().getValue() < 0,
            "The interactive preview was created as a persistent DB");
    const std::vector<DBInstanceID> previewCandidates{selectedPreview()->getDBInstanceID()};
    const auto previewPick = interactionPickService().pickCpuForView(window->getDBInstanceID(), grab,
        GeoPlatform::Rendering::PickDetail::Object, &previewCandidates);
    require(previewPick.status == GeoPlatform::Rendering::PickStatus::Hit &&
            previewPick.payload.objectId == selectedPreview()->getDBInstanceID(),
            "Common CPU picking returned the formal DB instead of the visible preview");
    const auto thresholdPreview = selectedPreview();
    SelectionBridge::instance()->setSelectedObjects({graph.instance->getDBInstanceID()});
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, grab + QPoint(0, -24), Qt::NoModifier);
    const auto farPosition = thresholdPreview->getPosition();
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, grab + QPoint(0, -1), Qt::NoModifier);
    require(std::abs(thresholdPreview->getPosition().x - farPosition.x) +
                std::abs(thresholdPreview->getPosition().y - farPosition.y) > .01f,
            "Temporary drag stopped updating inside the threshold after it had started");
    QKeyEvent thresholdCancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    dispatch.onKeyPressEvent(KeyInputEvent{std::uint64_t(window->getDBInstanceID().getValue()), &thresholdCancel});
    bool temporaryPropertyRecorded = false;
    const auto historyListener = transactions.addTransactionCommittedListener(
        [&](const GeoPlatform::Document::TransactionCommit& transaction) {
            for (const auto& change : transaction.changes)
                if (change.type == GeoPlatform::Document::TransactionChangeType::PROPERTY_CHANGE)
                    temporaryPropertyRecorded |= DBInstanceID(change.instanceId.getValue()).isTemp();
        });
    const auto endGrab = grab + QPoint(0, -24);
    const auto planeHit = [&](QPoint mouse) {
        const auto ray = window->getCoordinateSystem()->rayFromScreen(mouse);
        return FiberMaskGeometryUtils::pointOnPlane(ray.origin, ray.direction, beforeMove.getPosition(), {0, 0, 1});
    };
    const auto expected = beforeMove.getPosition() + *planeHit(endGrab) - *planeHit(grab);
    bridge->request("name", {{"value", "Moved with pending edit"}});
    bridge->request("dimensions", {{"width", beforeDimensions.x + .5f}});
    bridge->request("parameter", {{"key", "fiber_corner_stabilization_length"}, {"value", "4"}});
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, endGrab, Qt::NoModifier);
    require(!(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Preview drag holds a persistent transaction");
    require(mask->getTransform() == beforeMove &&
                std::abs(bridge->state().value("y").toFloat() - expected.y) < .003f &&
                bridge->state().value("name") == "Moved with pending edit",
            "Mask body drag lost its grab offset, live preview or pending form values");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, endGrab, Qt::NoModifier);
    require(std::abs(mask->getPosition().y - expected.y) < .003f &&
                mask->getPosition().z == beforeMove.getPosition().z &&
                mask->getDimensions().z == beforeDimensions.z &&
                mask->getDisplayName() == "Moved with pending edit" &&
                std::abs(mask->getDimensions().x - beforeDimensions.x - .5f) < .001f &&
                camera->getPosition() == moveCamera,
            "Shared mask drag failed to persist position and pending edits, or moved the camera");
    transactions.removeTransactionCommittedListener(historyListener);
    require(!temporaryPropertyRecorded, "Preview properties polluted persistent undo history");
    for (const auto& object : doc->getDBInstancesByType(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
        const auto actor = std::dynamic_pointer_cast<TransientPolyDataActorDB>(object);
        require(!actor || !actor->getVisible() || actor->usesCellColors(),
                "Saved-mask preview still shows an axis gizmo");
    }
    require(transactions.undo(), "Shared mask drag cannot undo");
    QCoreApplication::processEvents();
    mask = doc->getDB<FiberMaskDB>(ids.front());
    require(mask->getTransform() == beforeMove && mask->getDimensions() == beforeDimensions &&
                transactions.getNextUndoDescription() == undoBeforeMove,
            "Mask move and pending edits required more than one undo");
    require(transactions.redo(), "Shared mask drag cannot redo");
    QCoreApplication::processEvents();
    require(std::abs(doc->getDB<FiberMaskDB>(ids.front())->getPosition().y - expected.y) < .003f,
            "Redo did not restore the shared mask drag");
    require(transactions.undo(), "Cannot restore mask after shared drag check");
    QCoreApplication::processEvents();
    mask = doc->getDB<FiberMaskDB>(ids.front());
    require(bridge->selectMask(secondId.getValue()), "Cannot prepare an unselected mask drag");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, grab + QPoint(1, 1), Qt::NoModifier);
    require(!(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Unselected mask lost the ordinary drag threshold");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, endGrab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, endGrab, Qt::NoModifier);
    require(selectedPreview() && bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue() &&
                std::abs(mask->getPosition().y - expected.y) < .003f,
            "Unselected mask required a second press to move");
    require(transactions.undo(), "Unselected mask move cannot undo");
    QCoreApplication::processEvents();
    mask = doc->getDB<FiberMaskDB>(ids.front());
    const auto beforeOverlapUndo = transactions.getNextUndoDescription();
    const auto overlapStart = screen(window, mask->getPosition());
    const auto overlapEnd = screen(window, doc->getDB<FiberMaskDB>(secondId)->getPosition());
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, overlapStart, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, overlapEnd, Qt::NoModifier);
    require(bridge->state().value("error").toString().isEmpty(), "Overlapping shared drag was rejected");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, overlapEnd, Qt::NoModifier);
    require(mask->getTransform() != beforeMove && selectedPreview()->getTransformMatrix().isApprox(mask->worldTransform()) &&
                transactions.getNextUndoDescription() == "Edit fiber mask" && !(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle),
            "Overlapping mask move did not save through the tool");
    require(transactions.undo(), "Overlapping mask move cannot undo");
    QCoreApplication::processEvents();
    mask = doc->getDB<FiberMaskDB>(ids.front());
    require(mask->getTransform() == beforeMove, "Overlap undo changed the initial pose");
    // A preview gesture may coexist with an unrelated document transaction,
    // but saving must neither join nor commit that transaction.
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, endGrab, Qt::NoModifier);
    require(!(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Preview gesture reserves the document transaction");
    {
        const auto materialColor = graph.material->getDiffuseColor();
        auto unrelated = DocumentManager::instance()->transactionDocument().beginTransaction("Unrelated document operation").value();
        graph.material->setDiffuseColor({.4f, .5f, .6f});
        bridge->setMaskVisible(mask->getDBInstanceID().getValue(), false);
        bridge->request("remove");
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && mask->getVisible() &&
                    doc->getDB<FiberMaskDB>(mask->getDBInstanceID()) == mask,
                "Mask visibility/deletion replaced an unrelated transaction");
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Cannot start a transaction during a preview gesture");
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, endGrab, Qt::NoModifier);
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && mask->getTransform() == beforeMove &&
                    selectedPreview()->getTransformMatrix().isApprox(mask->worldTransform()),
                "Preview release joined or committed another operation's transaction");
        unrelated.rollback();
        require(graph.material->getDiffuseColor() == materialColor,
                "The unrelated edit was committed instead of remaining rollbackable");
    }
    require(!(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && transactions.getNextUndoDescription() == beforeOverlapUndo,
            "Rejected preview commit changed document history");
    require(bridge->state().value("canConfirm").toBool(),
            "Restoring a valid drag position retained its previous geometry error");
    // Escape uses the original middleware cancellation and keeps the tool open.
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, endGrab, Qt::NoModifier);
    QKeyEvent cancelMove(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    require(dispatch.onKeyPressEvent(KeyInputEvent{std::uint64_t(window->getDBInstanceID().getValue()), &cancelMove}),
            "Escape did not cancel the shared mask drag");
    require(bridge->active() && !(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && mask->getTransform() == beforeMove &&
                std::abs(bridge->state().value("y").toFloat() - beforeMove.getPosition().y) < .003f,
            "Escape exited the mask tool or failed to restore its draft");
    QMouseEvent cancelledRelease(QEvent::MouseButtonRelease, endGrab, endGrab, endGrab,
                                 Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    dispatch.onMouseReleaseEvent(MouseInputEvent{std::uint64_t(window->getDBInstanceID().getValue()), &cancelledRelease});
    // Leaving the tool mid-gesture must close its transaction and restore model selection.
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, grab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, endGrab, Qt::NoModifier);
    bridge->cancel();
    require(!bridge->active() && !(transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && mask->getTransform() == beforeMove &&
                SelectionBridge::instance()->selectedId() == graph.instance->getDBInstanceID(),
            "Tool exit left a live drag transaction or failed to restore owner selection");
    require(doc->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB).empty(),
            "Tool exit left registered preview mask actors");
    require(bridge->selectMask(ids.front().getValue()), "Cannot reenter after cancelling a drag");
    bridge->request("name", {{"value", QString::fromStdString(mask->getDisplayName())}});
    require(bridge->selectMask(secondId.getValue()), "Second mask cannot be selected from the list");
    require(selectedPreview() && bridge->state().value("selectedMaskId").toULongLong() == secondId.getValue(),
            "Changing selection did not restore the previous mask or replace the newly selected one");
    bridge->request("remove");
    require(groupForModel().value("count").toInt() == 1, "Delete did not update the model mask count");
    require(bridge->selectMask(ids.front().getValue()), "First mask selection failed");
    const auto beforeHeightEdit = mask->region();
    const auto partialHeight = size.z * .4f;
    const auto partialZ = graph.instance->localBounds().getCenter().z + size.z * .1f;
    bridge->request("dimensions", {{"width", mask->getDimensions().x + 1}, {"height", partialHeight}});
    bridge->request("position", {{"z", partialZ}});
    bridge->request("rotation", {{"rx", 15}, {"ry", 20}, {"rz", 10}});
    bridge->request("confirm");
    const auto editedPose = mask->getTransform();
    const auto editedDimensions = mask->getDimensions();
    require(std::abs(editedDimensions.z - partialHeight) < .001f &&
                std::abs(mask->getPosition().z - partialZ) < .001f &&
                std::abs(bridge->state().value("rx").toFloat() - 15) < .001f &&
                std::abs(bridge->state().value("ry").toFloat() - 20) < .001f,
            "Box edit discarded height, Z or rotation");
    require(bridge->finish() && bridge->selectMask(ids.front().getValue()), "Cannot reopen height-limited Box");
    require(mask->getTransform() == editedPose && mask->getDimensions() == editedDimensions &&
                std::abs(bridge->state().value("height").toFloat() - partialHeight) < .001f,
            "Reopening normalized the saved Box");
    SliceSessionBuilder::Request heightRequest;
    heightRequest.modelIds = {graph.instance->getDBInstanceID()};
    const auto heightCapture = SliceSessionBuilder::capture(heightRequest);
    require(bool(heightCapture), "Cannot capture height-limited mask: " + heightCapture.error);
    const auto heightSession = SliceSessionBuilder::build(*heightCapture.request);
    require(bool(heightSession), "Cannot build height-limited mask: " + heightSession.error);
    const auto& heightInput = heightSession.session->request.objects.front().fiber_masks.front();
    require(std::abs(heightInput.dimensions_mm[2] - partialHeight) < .001 &&
                std::abs(heightInput.mask_to_object[11] - partialZ) < .001,
            "App slicing input lost Box height or Z");
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            require(std::abs(heightInput.mask_to_object[row * 4 + col] - editedPose.getMatrix()(row, col)) < .001,
                    "App slicing input lost Box rotation");
    const auto previewsBeforeCopy = doc->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB);
    bridge->request("copy");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, screen(window, anchor), Qt::ControlModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, screen(window, anchor));
    // Inspect immediately: a later position edit must not hide a placement bug.
    std::shared_ptr<TransientPolyDataActorDB> copyPreview;
    for (const auto id : doc->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
        const auto actor = doc->getDB<TransientPolyDataActorDB>(id);
        if (std::find(previewsBeforeCopy.begin(), previewsBeforeCopy.end(), id) == previewsBeforeCopy.end() &&
            actor && actor->getVisible() && actor->usesCellColors())
            copyPreview = actor;
    }
    require(bool(copyPreview), "Copy placement has no draft geometry");
    const auto copyLocal = (graph.instance->getTransformMatrix().inverse() *
                           copyPreview->getTransformMatrix()).eval();
    require(std::abs(bridge->state().value("height").toFloat() - partialHeight) < .001f &&
                std::abs(bridge->state().value("z").toFloat() - partialZ) < .001f &&
                copyLocal.block<3, 3>(0, 0).isApprox(editedPose.getMatrix().block<3, 3>(0, 0)),
            "Copy placement changed the source height, Z or rotation");
    bridge->cancel();
    require(bridge->selectMask(ids.front().getValue()), "Cannot reselect the edited Box");
    require(transactions.undo(), "Mask edit cannot undo");
    QCoreApplication::processEvents();
    mask = doc->getDB<FiberMaskDB>(ids.front());
    require(mask->getTransform() == beforeHeightEdit.pose && mask->getDimensions() == beforeHeightEdit.dimensions,
            "Undo did not restore Box height and pose");
    require(transactions.redo(), "Box height edit cannot redo");
    QCoreApplication::processEvents();
    require(mask->getTransform() == editedPose && mask->getDimensions() == editedDimensions,
            "Redo did not restore edited Box height and pose");
    require(transactions.undo(), "Cannot restore Box before existing drag/copy checks");
    QCoreApplication::processEvents();
    require(std::abs(bridge->state().value("width").toFloat() - mask->getDimensions().x) < .001,
            "Undo left the selected mask editor and highlight stale");
    bridge->selectMask(ids.front().getValue());
    {
        TransientUpdateGuard cameraSetup;
        camera->setProjectionTypeEnum(CameraDB::ProjectionType::PERSPECTIVE);
    }
    bridge->request("select", {{"id", QVariant::fromValue<qulonglong>(ids.front().getValue())}});
    bridge->request("copy");
    require(!bridge->state().value("canConfirm").toBool(), "Copy committed before placement");
    require(doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation)
                    .size() == 1,
            "Copy immediately created persistent data");
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, screen(window, anchor),
         Qt::ControlModifier | Qt::AltModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, screen(window, anchor));
    bridge->request("position", {{"x", original.getPosition().x},
                                 {"y", original.getPosition().y},
                                 {"z", original.getPosition().z}});
    // Authored masks may overlap, including hidden or disabled masks.
    mask->setVisible(false);
    mask->setEnabled(false);
    bridge->request("position", {{"x", original.getPosition().x}});
    require(bridge->state().value("canConfirm").toBool(), "Overlapping copy was rejected");
    mask->setVisible(true);
    mask->setEnabled(true);
    bridge->request("confirm");
    require(doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation)
                    .size() == 2,
            "Overlapping copy was not committed");
    const auto orderedIds = doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation);
    const auto overlappingCopy = doc->getDB<FiberMaskDB>(orderedIds.back());
    require(overlappingCopy && overlappingCopy->getOrder() > mask->getOrder(),
            "Copied mask did not receive a later coverage order");
    {
        // Ownership insertion order can change; modifier precedence must not.
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Reattach first mask").value();
        require(doc->detachOwnedChild(ids.front()) &&
                    doc->attachOwnedChild(graph.instance->getDBInstanceID(), ids.front(), FiberMaskDB::kOwnerRelation),
                "Cannot reattach the first mask");
        transaction.commit();
    }
    SliceSessionBuilder::Request overlapRequest;
    overlapRequest.modelIds = {graph.instance->getDBInstanceID()};
    const auto overlapCapture = SliceSessionBuilder::capture(overlapRequest);
    require(bool(overlapCapture), "Cannot capture overlapping masks: " + overlapCapture.error);
    const auto overlapSession = SliceSessionBuilder::build(*overlapCapture.request);
    require(bool(overlapSession), "Cannot build overlapping masks: " + overlapSession.error);
    const auto& orderedInputs = overlapSession.session->request.objects.front().fiber_masks;
    require(orderedInputs.size() == 2 && orderedInputs.front().id == std::to_string(ids.front().getValue()) &&
                orderedInputs.back().id == std::to_string(overlappingCopy->getDBInstanceID().getValue()),
            "Reattaching a mask changed native modifier precedence");
    bridge->request("select", {{"id", QVariant::fromValue<qulonglong>(ids.front().getValue())}});
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Copy owner with masks").value();
        const auto copied = DBCopyService(*doc).copy({graph.instance->getDBInstanceID()});
        require(copied.success && copied.idMap.count(ids.front()),
                "Model copy omitted owned masks");
        const auto copiedMask = doc->getDB<FiberMaskDB>(copied.idMap.at(ids.front()));
        require(copiedMask && copiedMask->getTransform() == mask->getTransform() &&
                    copiedMask->getOrder() == mask->getOrder(),
                "Copied mask local pose or coverage order changed");
        require(doc->getOwner(copiedMask->getDBInstanceID()) == copied.rootIds.front(),
                "Copied mask retained old owner");
        doc->unregisterDBInstance(copied.rootIds.front());
        transaction.commit();
    }
    auto sourceSerialized = mask->serialize();
    auto restored = trans::TransDB::create<FiberMaskDB>();
    require(restored->deserialize(sourceSerialized), "Mask serialization restore failed");
    require(restored->getDimensions().x == mask->getDimensions().x &&
                restored->getParameterOverridesJson() == mask->getParameterOverridesJson() &&
                restored->getOrder() == mask->getOrder(),
            "Restored mask properties differ");
    require(!std::dynamic_pointer_cast<TransientPolyDataActorDB>(restored),
            "Restoring authored data created a runtime presentation object");
    doc->unregisterDBInstance(restored->getDBInstanceID());
    // Existing curved primitives remain editable.
    anchor = center + Vector3(-size.x, -size.y, 0);
    const auto localBounds = graph.instance->localBounds();
    const auto oldRegion = mask->region();
    bridge->request("rotation", {{"rx", 15.0}});
    require(!bridge->state().value("canEditZRange").toBool(),
            "A tilted box exposed model Z range editing");
    bridge->request("rotation", {{"rx", 0}, {"ry", 0}});
    bridge->request("zRange", {{"startZ", 2.0}, {"endZ", 8.0}});
    require(bridge->state().value("z").toFloat() == 5 && bridge->state().value("height").toFloat() == 6,
            "Model Z range did not set the box center and height");
    bridge->request("zRange", {{"startZ", 9.0}});
    require(!bridge->state().value("canConfirm").toBool() &&
                bridge->state().value("startZ").toFloat() == 2,
            "An inverted Z range replaced the valid draft or allowed saving");
    bridge->request("discard");
    require(mask->getDimensions() == oldRegion.dimensions && mask->getTransform() == oldRegion.pose,
            "Discarding a box Z range changed the authored geometry");
    // Curved primitives use radial drag. The cylinder starts with the model's local height.
    for (int shape : {1, 2}) {
        if (shape == 1) {
            bridge->request("new");
            bridge->request("shape", {{"value", shape}});
            require(bridge->state().value("shape").toInt() == shape,
                    "Changing the shape of the waiting draft did not select cylinder");
        } else
            bridge->request("new", {{"shape", shape}});
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, screen(window, anchor));
        send(dispatch, window->getDBInstanceID(), QEvent::MouseMove,
             screen(window, anchor + Vector3(2, 2, 0)));
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease,
             screen(window, anchor + Vector3(2, 2, 0)));
        require(bridge->state().value("stage").toInt() == 3,
                "Curved primitive entered the wrong creation stage");
        require(bridge->state().value("width") == bridge->state().value("length"),
                "Radial footprint became elliptical");
        if (shape == 1) {
            require(std::abs(bridge->state().value("height").toFloat() - localBounds.getSize().z) < 1.e-5 &&
                        std::abs(bridge->state().value("z").toFloat() - localBounds.getCenter().z) < 1.e-5 &&
                        bridge->state().value("canConfirm").toBool(),
                    "Cylinder was not ready to save over the model's local Z extent");
            bridge->request("shape", {{"value", 0}});
            require(bridge->state().value("shape").toInt() == 1,
                    "The shape changed after drawing its footprint");
            bridge->request("dimensions", {{"height", 3.0}});
            require(std::abs(bridge->state().value("height").toFloat() - 3) < 1.e-6,
                    "Cylinder height differs from entered value");
        } else
            require(bridge->state().value("width") == bridge->state().value("height"),
                    "Sphere radius and height differ");
    }
    bridge->request("new", {{"shape", 1}});
    const auto countBeforeCancel =
        doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation)
            .size();
    transactions.clearHistory();
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    dispatch.onKeyPressEvent(&escape);
    require(!transactions.canUndo(), "Cancel created an undo transaction");
    require(doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation)
                    .size() == countBeforeCancel,
            "Cancel removed confirmed masks");
    dispatch.deactivateActiveHandler();
    require(!bridge->active(), "Tool did not exit");
    require(bool(doc->getDB<FiberMaskDB>(ids.front())), "Tool exit removed confirmed mask");
    require(doc->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB).empty() && mask->getVisible(),
            "Exiting the handler did not hide masks or changed authored visibility");
    require(bridge->selectMask(ids.front().getValue()) && bridge->active(),
            "List cannot reopen a saved mask for editing");
    require(bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue(),
            "Reopening the tool did not select the requested mask");
    require(selectedPreview() &&
                bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue(),
            "Reentering the handler did not restore the selected mask preview");
    // Switch the editor directly to a mask belonging to another model.
    const auto otherGraph = createTestModelGraph({{{0, 0, 0}, {2, 0, 0}, {0, 2, 3}}}, "other owner");
    auto otherMask = trans::TransDB::create<FiberMaskDB>();
    require(doc->attachOwnedChild(otherGraph.instance->getDBInstanceID(), otherMask->getDBInstanceID(),
                                 FiberMaskDB::kOwnerRelation), "Other-model mask attachment failed");
    bridge->request("new");
    window->updateActiveCamera();
    click(screen(window, anchor));
    move(screen(window, anchor + Vector3(3, 4, 0)));
    const auto abandoned = draftBody();
    require(abandoned && abandoned->isTempDB(), "Model-switch fixture has no active box draft");
    SelectionBridge::instance()->setSelectedObjects({otherGraph.instance->getDBInstanceID()});
    require(!bridge->active() && !doc->getDBInstance(abandoned->getDBInstanceID()) &&
                SelectionBridge::instance()->selectedId() == otherGraph.instance->getDBInstanceID(),
            "Changing the selected model retained the draft or restored the old selection");
    require(bridge->selectMask(ids.front().getValue()), "Cannot reopen a mask after switching model");
    bridge->request("name", {{"value", "Saved across owners"}});
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", "0"}});
    require(!bridge->selectMask(otherMask->getDBInstanceID().getValue()) &&
                bridge->state().value("modelId").toULongLong() == graph.instance->getDBInstanceID().getValue(),
            "Cross-model selection discarded an invalid draft");
    bridge->request("parameter", {{"key", "fiber_width"}, {"value", "0.5"}});
    require(bridge->selectMask(otherMask->getDBInstanceID().getValue()), "Cross-model list selection failed");
    require(mask->getDisplayName() == "Saved across owners" &&
                mask->getParameterOverridesJson().find("fiber_width") != std::string::npos,
            "Cross-model selection discarded pending edits");
    require(bridge->state().value("modelId").toULongLong() == otherGraph.instance->getDBInstanceID().getValue() &&
                bridge->state().value("selectedMaskId").toULongLong() == otherMask->getDBInstanceID().getValue(),
            "Cross-model selection edited the previous owner");
    require(bridge->selectMask(ids.front().getValue()), "Returning to the first model failed");
    doc->unregisterDBInstance(otherGraph.instance->getDBInstanceID());
    bridge->request("name", {{"value", "Saved before New"}});
    bridge->request("new");
    require(mask->getDisplayName() == "Saved before New" && bridge->state().value("stage").toInt() == 0,
            "Starting a new mask discarded changes to the selected mask");
    dispatch.onKeyPressEvent(&escape);
    require(bridge->active() && !bridge->state().value("creating").toBool() &&
                bridge->state().value("selectedMaskId").toULongLong() == ids.front().getValue(),
            "Escape did not cancel the draft and restore the prior selection");
    bridge->request("new");
    require(bridge->selectMask(ids.front().getValue()), "Selection after New failed");
    require(!bridge->state().value("creating").toBool(), "Selecting a saved mask left creation active");
    bridge->request("name", {{"value", "Saved by Done"}});
    require(bridge->finish() && !bridge->active() && mask->getDisplayName() == "Saved by Done",
            "Done did not save the draft and exit");
    require(bridge->selectMask(ids.front().getValue()), "Reentry after Done failed");
    bridge->request("name", {{"value", "Discarded by Cancel"}});
    bridge->cancel();
    require(mask->getDisplayName() == "Saved by Done", "Cancel saved a discarded draft");
    Transform moved;
    moved.rotateZ(30);
    moved.scale(2, 1, .5);
    moved.setPosition({7, 8, 9});
    graph.instance->setDisplayName("Renamed owner");
    graph.instance->setTransform(moved);
    require(mask->getTransform() == original, "Model movement rewrote local mask pose");
    require(mask->worldTransform().isApprox((moved.getMatrix() * original.getMatrix()).eval()),
            "Mask does not follow parent transform");
    const auto worldCenter = mask->worldBounds().getCenter();
    const std::shared_ptr<ActorDB> maskActor = mask;
    const auto formalPick = maskActor->intersectPickRay(
        worldCenter + Vector3(0, 0, 1000), {0, 0, -1}, 2000);
    require(!formalPick, "Authored mask unexpectedly participates in preview picking");
#ifdef FIBER_TEST_VTK
    {
        TempDBScope projectionScope;
        const auto projectionPreview = projectionScope.create<TransientPolyDataActorDB>();
        projectionPreview->setUseCellColors(true);
        Transform previewPose;
        previewPose.setMatrix(mask->worldTransform());
        projectionPreview->setTransform(previewPose);
        projectionPreview->setGeometry(FiberMaskGeometryUtils::createMesh(mask->region().shape, mask->getDimensions()));
        MaskVtkProjectionProbe projectionProbe;
        projectionProbe.hydrate(projectionPreview->getDBInstanceID());
        require(projectionProbe.matrix().isApprox(mask->worldTransform()),
                "VTK preview hydration lost parent transform");
        require(projectionProbe.renderedCells() > 0 &&
                    projectionProbe.getDefaultRenderLayer() == RenderLayer::GEOMETRY,
                "VTK preview has no geometry or bypasses scene depth");
        moved.setPosition({11, 12, 13});
        graph.instance->setTransform(moved);
        previewPose.setMatrix(mask->worldTransform());
        projectionPreview->setTransform(previewPose);
        projectionProbe.refresh();
        require(projectionProbe.matrix().isApprox(mask->worldTransform()),
                "VTK preview update lost parent transform");
    }
#endif
    // Entry must face the transformed drawing plane, not world Z.
    for (const auto mode : {CameraDB::ProjectionType::PERSPECTIVE,
                           CameraDB::ProjectionType::ORTHOGRAPHIC}) {
        Transform tilted;
        tilted.rotateY(90);
        tilted.rotateX(25);
        tilted.scale(1.3f, .8f, 1.7f);
        tilted.setPosition({7, 8, 9});
        graph.instance->setTransform(tilted);
        camera->setProjectionTypeEnum(mode);
        SelectionBridge::instance()->setSelectedObjects({graph.instance->getDBInstanceID()});
        require(bridge->enterSelectedModel(), "Tilted model entry failed");
        const auto projection = window->getCoordinateSystem()->projectionSnapshot();
        const auto ray = projection.rayFromScreen({450, 350});
        const Eigen::Vector3f normal =
            (tilted.getMatrix().block<3, 3>(0, 0).inverse().transpose() * Eigen::Vector3f::UnitZ()).normalized();
        require(std::abs(normal.dot(Eigen::Vector3f(ray.direction.x, ray.direction.y, ray.direction.z))) > .999f,
                "Entry camera does not face the tilted model's drawing plane");
        const auto worldPoint = [&](Vector3 p) {
            const auto v = (tilted.getMatrix() * Eigen::Vector4f(p.x, p.y, p.z, 1)).eval();
            return Vector3(v.x(), v.y(), v.z());
        };
        const auto start = center + Vector3(-size.x * .6f, -size.y * .6f, -size.z * .5f);
        const auto end = start + Vector3(size.x * .1f, size.y * .1f, 0);
        const auto before = doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation).size();
        bridge->request("new");
        window->updateActiveCamera();
        click(screen(window, worldPoint(start)));
        require(bridge->state().value("stage").toInt() == 1,
                "Tilted model refused a drawing-plane click: " + bridge->state().value("error").toString().toStdString());
        click(screen(window, worldPoint(end)));
        bridge->request("dimensions", {{"height", size.z * .5f}});
        bridge->request("confirm");
        const auto created = doc->getOwnedChildren(graph.instance->getDBInstanceID(), FiberMaskDB::kOwnerRelation);
        require(created.size() == before + 1,
                "Drawing on a tilted/scaled model did not save a mask: " + bridge->state().value("error").toString().toStdString());
        const auto dragId = created.back();
        require(bridge->selectMask(dragId.getValue()), "New tilted-model mask not available in the list");
        const auto dragMask = doc->getDB<FiberMaskDB>(dragId);
        require(std::abs(dragMask->getPosition().z - dragMask->getDimensions().z * .5f - start.z) < .001,
                "A tilted/scaled model lost the local bottom plane");
        const auto localPoseBefore = dragMask->getTransform();
        const auto dimensionsBefore = dragMask->getDimensions();
        const auto worldBefore = worldPoint(dragMask->getPosition());
        {
            TransientUpdateGuard cameraSetup;
            camera->setOrbitMode(false);
            camera->setPosition(worldBefore + Vector3(extent * .4f, -extent * .7f, extent * 1.5f));
            camera->setTarget(worldBefore);
            camera->setUpVector({0, 0, 1});
        }
        window->updateActiveCamera();
        const auto tiltedGrab = screen(window, worldBefore).toPoint();
        const auto tiltedEnd = tiltedGrab + QPoint(14, -18);
        const auto worldPlaneHit = [&](QPoint mouse) {
            const auto pointerRay = window->getCoordinateSystem()->rayFromScreen(mouse);
            return FiberMaskGeometryUtils::pointOnPlane(pointerRay.origin, pointerRay.direction, worldBefore, {0, 0, 1});
        };
        const auto expectedWorld = worldBefore + *worldPlaneHit(tiltedEnd) - *worldPlaneHit(tiltedGrab);
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, tiltedGrab, Qt::NoModifier);
        send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, tiltedEnd, Qt::NoModifier);
        send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonRelease, tiltedEnd, Qt::NoModifier);
        const auto worldAfter = worldPoint(dragMask->getPosition());
        require(std::abs(worldAfter.x - expectedWorld.x) < .01f &&
                    std::abs(worldAfter.y - expectedWorld.y) < .01f &&
                    std::abs(worldAfter.z - expectedWorld.z) < .01f &&
                    dragMask->getDimensions() == dimensionsBefore &&
                    dragMask->getTransform().getMatrix().block<3, 3>(0, 0).isApprox(
                        localPoseBefore.getMatrix().block<3, 3>(0, 0)),
                "Shared world-plane gesture changed its displacement, rotation or dimensions");
        require(transactions.undo(), "Transformed mask movement cannot undo");
        QCoreApplication::processEvents();
        require(doc->getDB<FiberMaskDB>(dragId)->getTransform() == localPoseBefore,
                "Undo did not restore the transformed mask's local pose");
        bridge->request("remove");
        transactions.clearHistory();
        require(bridge->finish() && !transactions.canUndo(), "Finishing an idle tool created an undo entry");
    }
    SelectionBridge::instance()->setSelectedObjects({graph.instance->getDBInstanceID()});
    require(bridge->selectMask(ids.front().getValue()), "Cannot reopen a saved mask for lifecycle check");
    const auto temporaryId = SelectionBridge::instance()->selectedId();
    int immediateTransforms = 0;
    const auto temporaryListener = doc->addChangeListener([&](const auto& change) {
        if (change.id == temporaryId && change.propertyName == "Transform") ++immediateTransforms;
    });
    const auto materialBeforeCleanup = graph.material->getDiffuseColor();
    {
        auto unrelated = DocumentManager::instance()->transactionDocument().beginTransaction("Unrelated edit during preview cleanup").value();
        graph.material->setDiffuseColor({.3f, .6f, .8f});
        bridge->request("position", {{"x", bridge->state().value("x").toFloat() + .25f}});
        require(immediateTransforms > 0, "Preview Transform was queued behind an unrelated transaction");
        bridge->cancel();
        require(!doc->getDBInstance(temporaryId) && (transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle),
                "Preview cleanup left the object registered or replaced the unrelated transaction");
        unrelated.rollback();
    }
    require(graph.material->getDiffuseColor() == materialBeforeCleanup,
            "Preview cleanup committed an unrelated material edit");
    doc->removeChangeListener(temporaryListener);
    // Drain pending formal notifications after the temporary object has been removed.
    { auto drain = DocumentManager::instance()->transactionDocument().beginTransaction("Flush formal notifications").value(); graph.material->setAmbient(.4f); drain.commit(); }
    require(bridge->selectMask(ids.front().getValue()), "Cannot reopen mask for action transition");
    bridge->request("name", {{"value", "Saved before switching tools"}});
    bool enteredAfterSave = false;
    const QString probeAction = QStringLiteral("test.mask.transition.") + QString::fromStdString(name);
    require(ActionHandlerRegistry::instance().registerFactory(probeAction, [&] {
        return std::make_shared<EditTransitionProbe>([&] {
            enteredAfterSave = doc->getDB<FiberMaskDB>(ids.front())->getDisplayName() ==
                               "Saved before switching tools";
        });
    }), "Cannot register transition probe");
    require(dispatch.triggerAction(probeAction) && enteredAfterSave && !bridge->active(),
            "The next tool entered before the mask draft was saved");
    // Selection cleanup must borrow a real document transaction, even when no
    // widget exists. Exercise both selection entry points and real/temp widgets.
    const auto ownerId = graph.instance->getDBInstanceID();
    SelectionBridge::instance()->setSelectedObjects({ownerId});
    const auto originalAmbient = graph.material->getAmbient();
    {
        auto external = DocumentManager::instance()->transactionDocument().beginTransaction("Selection without widgets").value();
        graph.material->setAmbient(.61f);
        SelectionBridge::instance()->clearSelection();
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Empty widget cleanup committed the external transaction");
        external.rollback();
    }
    require(graph.material->getAmbient() == originalAmbient, "Selection cleanup committed a material edit");
    std::shared_ptr<ModelTranslateWidgetDB> persistentWidget;
    {
        auto createWidget = DocumentManager::instance()->transactionDocument().beginTransaction("Create real selection widget").value();
        persistentWidget = trans::TransDB::create<ModelTranslateWidgetDB>(ownerId, graph.instance->getPosition());
        createWidget.commit();
    }
    const auto widgetId = persistentWidget->getDBInstanceID();
    SelectionBridge::instance()->setSelectedObjects({ownerId});
    {
        auto external = DocumentManager::instance()->transactionDocument().beginTransaction("Selection cleanup rollback").value();
        graph.material->setAmbient(.72f);
        SelectionBridge::instance()->setSelectedObjects({});
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && !doc->getDBInstance(widgetId),
                "Real widget cleanup replaced the external transaction or did not delete the widget");
        external.rollback();
    }
    const auto restoredWidget = doc->getDB<ModelTranslateWidgetDB>(widgetId);
    const auto restoredEdges = doc->getDependencyRelationEdges();
    require(restoredWidget && restoredWidget->getLinkedActorID() == ownerId &&
                std::any_of(restoredEdges.begin(), restoredEdges.end(), [&](const auto& edge) {
                    return edge.sourceId == ownerId && edge.targetId == widgetId;
                }) && graph.material->getAmbient() == originalAmbient,
            "Rollback restored an orphan widget or committed the unrelated edit");
    SelectionBridge::instance()->setSelectedObjects({ownerId});
    {
        auto external = DocumentManager::instance()->transactionDocument().beginTransaction("Selection cleanup commit").value();
        SelectionBridge::instance()->clearSelection();
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && !doc->getDBInstance(widgetId),
                "Real widget clearSelection did not borrow the external transaction");
        external.commit();
    }
    {
        TempDBScope tempWidgets;
        std::shared_ptr<ModelTranslateWidgetDB> temporaryWidget;
        {
            TransientUpdateGuard setup;
            ImmediateNotifyGuard immediate;
            temporaryWidget = tempWidgets.create<ModelTranslateWidgetDB>(ownerId, graph.instance->getPosition());
        }
        const auto temporaryWidgetId = temporaryWidget->getDBInstanceID();
        SelectionBridge::instance()->setSelectedObjects({ownerId});
        auto external = DocumentManager::instance()->transactionDocument().beginTransaction("Temporary widget cleanup").value();
        graph.material->setAmbient(.83f);
        SelectionBridge::instance()->clearSelection();
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) && !doc->getDBInstance(temporaryWidgetId),
                "Temporary widget cleanup replaced the external transaction");
        external.rollback();
        require(!doc->getDBInstance(temporaryWidgetId) && graph.material->getAmbient() == originalAmbient,
                "Rollback restored a temporary widget or committed the unrelated edit");
    }
    require(bridge->selectMask(ids.front().getValue()), "Cannot reopen mask for shortcut checks");
    mask = doc->getDB<FiberMaskDB>(ids.front());
    bridge->request("name", {{"value", "Uncommitted shortcut draft"}});
    const auto reentryPreviewId = SelectionBridge::instance()->selectedId();
    const auto persistedName = mask->getDisplayName();
    require(bridge->enterSelectedModel() && bridge->active() &&
                SelectionBridge::instance()->selectedId() == reentryPreviewId &&
                bridge->state().value("name").toString() == "Uncommitted shortcut draft" &&
                bridge->state().value("modelId").toLongLong() == ownerId.getValue(),
            "Repeated tool entry restarted the session or changed its owner");
    require(!dispatch.triggerAction("edit.delete") && bridge->active() &&
                doc->getDB<ModelInstanceDB>(ownerId) && mask->getDisplayName() == persistedName &&
                SelectionBridge::instance()->selectedId() == reentryPreviewId,
            "Programmatic delete saved/exited the mask editor or deleted its model");
    bridge->request("confirm");
    require(mask->getDisplayName() == "Uncommitted shortcut draft" &&
                bridge->state().value("canConfirm").toBool(),
            "A rejected delete poisoned an otherwise valid draft");
    // Use the actual viewport/shortcut path, so falling through to edit.delete
    // would delete the owner rather than merely fail a direct handler assertion.
    const auto pressDelete = [&](int key, bool repeat = false) {
        ViewportInputRouter::getInstance()->pushKeyEvent(
            window->getDBInstanceID().getValue(), false, 1, repeat, key,
            Qt::NoModifier, 0, {}, 0);
    };
    pressDelete(Qt::Key_Delete, true);
    require(doc->getDB<FiberMaskDB>(ids.front()) && doc->getDB<ModelInstanceDB>(ownerId),
            "Repeated delete removed a saved mask or its model");
    // Add a disposable mask so actual shortcut deletion cannot disrupt later checks.
    std::shared_ptr<FiberMaskDB> disposable;
    {
        auto createMask = DocumentManager::instance()->transactionDocument().beginTransaction("Shortcut target").value();
        disposable = std::dynamic_pointer_cast<FiberMaskDB>(mask->clone());
        require(doc->attachOwnedChild(ownerId, disposable->getDBInstanceID(), FiberMaskDB::kOwnerRelation),
                "Cannot attach shortcut target");
        createMask.commit();
    }
    require(bridge->selectMask(disposable->getDBInstanceID().getValue()), "Cannot select shortcut target");
    const auto disposableId = disposable->getDBInstanceID();
    pressDelete(Qt::Key_Backspace);
    require(!doc->getDB<FiberMaskDB>(disposableId) && doc->getDB<ModelInstanceDB>(ownerId) &&
                doc->getDB<FiberMaskDB>(ids.front()) && bridge->active(),
            "Backspace deleted the model/other masks or exited the editor");
    pressDelete(Qt::Key_Delete);
    require(bridge->active() && doc->getDB<ModelInstanceDB>(ownerId),
            "Delete on an unplaced draft reached global model deletion");
    require(bridge->selectMask(ids.front().getValue()), "Cannot select mask for exit checks");
    const auto exitPreviewId = SelectionBridge::instance()->selectedId();
    const auto savedExitPose = mask->getTransform();
    const auto exitCenter = mask->worldBounds().getCenter();
    // The previous tilted-owner fixture faces its vertical local drawing
    // plane. Ordinary body dragging needs a ray that intersects world XY.
    {
        TransientUpdateGuard setup;
        camera->setOrbitMode(false);
        camera->setPosition(exitCenter + Vector3(extent * .4f, -extent * .7f, extent * 1.5f));
        camera->setTarget(exitCenter);
        camera->setUpVector({0, 0, 1});
    }
    window->updateActiveCamera();
    const auto exitGrab = screen(window, exitCenter);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseButtonPress, exitGrab, Qt::NoModifier);
    send(dispatch, window->getDBInstanceID(), QEvent::MouseMove, exitGrab + QPointF(18, 12), Qt::NoModifier);
    require(bridge->state().value("dragging").toBool(), "Exit fixture did not arm a mask drag");
    pressDelete(Qt::Key_Delete);
    require(doc->getDB<FiberMaskDB>(ids.front()) && bridge->active(),
            "Delete during dragging removed the mask or exited the tool");
    require(!dispatch.triggerAction("edit.delete") && bridge->active(),
            "Programmatic delete during dragging replaced the active tool");
    dispatch.setEnvironment("slicing");
    require(!bridge->active() && !doc->getDBInstance(exitPreviewId) &&
                SelectionBridge::instance()->selectedId() == ownerId && mask->getTransform() == savedExitPose,
            "Cross-environment exit did not restore the model before destroying the preview");
    dispatch.setEnvironment("normal");
    require(SelectionBridge::instance()->selectedId() == ownerId,
            "Returning to normal lost the restored model selection");
    // A data-only mask must not inflate the displayed scene once the tool exits.
    const auto sceneBefore = SceneBounds::computeSceneBounds();
    const auto originalDimensions = mask->getDimensions();
    {
        TransientUpdateGuard setup;
        ImmediateNotifyGuard immediate;
        mask->setDimensions({1000000, 1000000, 1000000});
    }
    const auto sceneAfter = SceneBounds::computeSceneBounds();
    require(sceneBefore.valid == sceneAfter.valid && sceneBefore.min == sceneAfter.min && sceneBefore.max == sceneAfter.max,
            "An unrendered formal mask inflated the displayed scene bounds");
    {
        TransientUpdateGuard setup;
        ImmediateNotifyGuard immediate;
        mask->setDimensions(originalDimensions);
    }
    // A delayed owner-deletion exit must remove only this tool's temporary
    // selection, preserving a selection that another caller has already set.
    TestModelGraphFixture deletedOwner;
    std::shared_ptr<FiberMaskDB> deletedOwnerMask;
    {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Owner deletion fixture").value();
        deletedOwner = createTestModelGraph(testModelTriangle(), "deleted mask owner");
        deletedOwnerMask = trans::TransDB::create<FiberMaskDB>();
        require(deletedOwner && doc->attachOwnedChild(deletedOwner.instance->getDBInstanceID(),
                    deletedOwnerMask->getDBInstanceID(), FiberMaskDB::kOwnerRelation),
                "Cannot attach owner deletion fixture");
        setup.commit();
    }
    require(bridge->selectMask(deletedOwnerMask->getDBInstanceID().getValue()),
            "Cannot enter owner deletion fixture");
    const auto deletedOwnerPreview = SelectionBridge::instance()->selectedId();
    SelectionBridge::instance()->setSelectedObjects({ownerId});
    {
        auto removeOwner = DocumentManager::instance()->transactionDocument().beginTransaction("Delete active mask owner").value();
        doc->unregisterDBInstance(deletedOwner.instance->getDBInstanceID());
        removeOwner.commit();
    }
    QCoreApplication::processEvents();
    require(!bridge->active() && !doc->getDBInstance(deletedOwnerPreview) &&
                SelectionBridge::instance()->selectedId() == ownerId,
            "Owner deletion exit cleared an unrelated selection or retained its preview");
    TestPickViewport::detach(window->getDBInstanceID(), 1);
    doc->unregisterDBInstance(graph.instance->getDBInstanceID());
    require(!doc->getDB<FiberMaskDB>(ids.front()), "Model deletion did not cascade to masks");
    std::cout << name
              << ": top view, full-height drawing, continuous creation, selection, model list, parameters, copy, undo/redo, restore and "
                 "ownership passed\n";
}
void poseSaveCheck(const std::vector<GeomTriangle>& faces) {
    auto* doc = DocumentManager::instance();
    auto* bridge = FiberMaskBridge::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    const auto owner = createTestModelGraph(faces, "mask pose save owner");
    const auto mask = trans::TransDB::create<FiberMaskDB>();
    const auto other = trans::TransDB::create<FiberMaskDB>();
    mask->setDimensions({4, 4, 6});
    other->setDimensions({2, 2, 6});
    for (const auto& child : {mask, other})
        require(doc->attachOwnedChild(owner.instance->getDBInstanceID(), child->getDBInstanceID(),
                                     FiberMaskDB::kOwnerRelation), "Cannot attach pose save mask");
    const auto id = mask->getDBInstanceID();
    const auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false);
    camera->setPosition({0, 0, 80});
    camera->setUpVector({0, 1, 0});
    const auto window = trans::TransDB::create<WindowDB>();
    doc->registerDBInstance(window, AppDBTypes::WINDOW_DB);
    require(window->bindCameraId(camera->getDBInstanceID()), "Cannot bind pose save camera");
    window->getCoordinateSystem()->setLogicalViewportSize({900, 700});
    require(doc->setActiveWindow(window->getDBInstanceID()), "Cannot activate pose save view");
    TestPickViewport::Attachment attachment;
    attachment.viewId = window->getDBInstanceID();
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(900, 700);
    TestPickViewport::attach(attachment);
    const auto dimensions = mask->getDimensions();
    const auto name = mask->getDisplayName();
    const auto parameters = mask->getParameterOverridesJson();
    const auto reset = [&](const Transform& parent, float x) {
        bridge->cancel();
        Transform local;
        local.setPosition({x, 0, 0});
        {
            auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Pose save fixture").value();
            owner.instance->setTransform(parent);
            mask->setTransform(local);
            setup.commit();
        }
        QCoreApplication::processEvents();
        require(bridge->selectMask(id.getValue()), "Cannot enter pose save mask");
        transactions.clearHistory();
        return local;
    };
    const auto checkPose = [&](const Transform& expected) {
        const auto saved = doc->getDB<FiberMaskDB>(id);
        require(saved &&
                (saved->getTransformMatrix().block<3, 3>(0, 0) - expected.getMatrix().block<3, 3>(0, 0))
                    .cwiseAbs().maxCoeff() <= 1.e-6f &&
                (saved->getTransformMatrix().block<3, 1>(0, 3) - expected.getMatrix().block<3, 1>(0, 3))
                    .cwiseAbs().maxCoeff() <= 1.e-5f,
                "Pose-only edit was not persisted");
        require(saved->getDimensions() == dimensions && saved->getDisplayName() == name &&
                saved->getParameterOverridesJson() == parameters && saved->getEnabled(),
                "Pose regression changed another field and bypassed the pose dirty check");
    };
    enum class SaveEntry { Confirm, Select, Finish };
    const auto save = [&](SaveEntry entry) {
        if (entry == SaveEntry::Confirm)
            bridge->request("confirm");
        else if (entry == SaveEntry::Select)
            require(bridge->selectMask(other->getDBInstanceID().getValue()), "Automatic pose save failed");
        else
            require(bridge->finish(), "Finishing the pose edit failed");
    };
    const std::pair<float, SaveEntry> rotationCases[]{
        {.1f, SaveEntry::Confirm}, {.001f, SaveEntry::Confirm},
        {.1f, SaveEntry::Select}, {.001f, SaveEntry::Finish}};
    for (const auto& [angle, entry] : rotationCases) {
        const auto initial = reset(Transform{}, 1000);
        bridge->request("rotation", {{"rx", angle}});
        require(mask->getTransform() == initial, "Rotation input wrote formal data before saving");
        save(entry);
        Transform expected;
        expected.rotateX(angle);
        expected.setPosition({1000, 0, 0});
        checkPose(expected);
        require(transactions.getUndoStackSize() == 1, "Rotation save did not create exactly one undo record");
        bridge->cancel();
        require(transactions.undo(), "Small rotation cannot undo");
        QCoreApplication::processEvents();
        checkPose(initial);
        require(transactions.redo(), "Small rotation cannot redo");
        QCoreApplication::processEvents();
        checkPose(expected);
        require(bridge->selectMask(id.getValue()), "Cannot reopen saved small rotation");
        require(std::abs(bridge->state().value("rx").toFloat() - angle) < 1.e-4f,
                "Reopening lost the saved small rotation");
        bridge->request("confirm");
        require(bridge->finish() && transactions.getUndoStackSize() == 1,
                "Repeated rotation save or finish created another undo record");
    }
    reset(Transform{}, 100000);
    bridge->request("position", {{"x", 100000.5f}});
    save(SaveEntry::Confirm);
    Transform moved;
    moved.setPosition({100000.5f, 0, 0});
    checkPose(moved);
    require(transactions.getUndoStackSize() == 1 && bridge->finish(), "Large-coordinate translation save failed");
    require(bridge->selectMask(id.getValue()), "Cannot reopen translated mask");
    require(bridge->state().value("x").toFloat() == 100000.5f, "Reopening lost the saved translation");

    bool loadRoundTripNoise = false, savedRoundTripNoise = false;
    for (int mode = 0; mode < 4; ++mode) {
        Transform parent;
        if (mode != 0) {
            parent.rotateY(43.7f);
            parent.rotateZ(31.9f);
            parent.setPosition({256.75f, -127.125f, 82.5f});
        }
        if (mode >= 2) parent.scale(mode == 3 ? -1.3f : 1.3f, .8f, 1.7f);
        const auto initial = reset(parent, 1000);
        const Transform::Matrix4 world = (parent.getMatrix() * initial.getMatrix()).eval();
        const Transform::Matrix4 roundTrip = (parent.getMatrix().inverse() * world).eval();
        loadRoundTripNoise |=
            (roundTrip.block<3, 1>(0, 3) - initial.getMatrix().block<3, 1>(0, 3)).cwiseAbs().maxCoeff() > 1.e-5f;
        bridge->request("confirm");
        bridge->request("confirm");
        require(bridge->finish() && transactions.getUndoStackSize() == 0 && mask->getTransform() == initial,
                "Unedited transformed-parent preview wrote formal data");
        require(bridge->selectMask(id.getValue()), "Cannot reopen unedited transformed-parent mask");
        // Float round trips may expose an equivalent Euler branch. Specify the
        // full target rotation so the oracle does not assume the displayed Y/Z.
        bridge->request("rotation", {{"rx", .1f}, {"ry", 0.f}, {"rz", 0.f}});
        bridge->request("confirm");
        const Transform saved = doc->getDB<FiberMaskDB>(id)->getTransform();
        require(std::abs(saved.getMatrix()(2, 1) - std::sin(.1f * float(M_PI / 180.))) <= 1.e-6f &&
                transactions.getUndoStackSize() == 1,
                "Transformed-parent small rotation was not saved once: mode=" + std::to_string(mode) +
                " sin=" + std::to_string(saved.getMatrix()(2, 1)) +
                " undo=" + std::to_string(transactions.getUndoStackSize()) +
                " error=" + bridge->state().value("error").toString().toStdString());
        const Transform::Matrix4 savedWorld = (parent.getMatrix() * saved.getMatrix()).eval();
        const Transform::Matrix4 savedRoundTrip = (parent.getMatrix().inverse() * savedWorld).eval();
        savedRoundTripNoise |=
            (savedRoundTrip.block<3, 1>(0, 3) - saved.getMatrix().block<3, 1>(0, 3)).cwiseAbs().maxCoeff() > 1.e-5f;
        bridge->request("confirm"); // Check immediately; reopening would hide the just-saved representation.
        require(bridge->finish() && transactions.getUndoStackSize() == 1 && mask->getTransform() == saved,
                "Just-saved transformed-parent pose was saved again");
        require(bridge->selectMask(id.getValue()), "Cannot reopen transformed-parent rotation");
        bridge->request("confirm");
        require(bridge->finish() && transactions.getUndoStackSize() == 1 && mask->getTransform() == saved,
                "Reopened transformed-parent pose was saved again");
    }
    require(loadRoundTripNoise && savedRoundTripNoise,
            "Pose fixtures did not exercise both float round-trip representations");
    TestPickViewport::detach(window->getDBInstanceID(), 1);
    doc->unregisterDBInstance(owner.instance->getDBInstanceID());
    transactions.clearHistory();
    std::cout << "Mask pose save: small rotations, large translation, save entries, undo/redo and no-op parent transforms passed\n";
}
void cleanupCheck(const std::vector<GeomTriangle>& faces) {
    auto* doc = DocumentManager::instance();
    auto* bridge = FiberMaskBridge::instance();
    auto& dispatch = *ActionManager::getInstance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    const auto owner = createTestModelGraph(faces, "mask cleanup owner");
    const auto other = createTestModelGraph(faces, "mask cleanup other owner");
    other.instance->setPosition({100, 0, 0});
    auto mask = trans::TransDB::create<FiberMaskDB>();
    mask->setDimensions({4, 4, 10});
    require(doc->attachOwnedChild(owner.instance->getDBInstanceID(), mask->getDBInstanceID(),
                                  FiberMaskDB::kOwnerRelation), "Cannot attach cleanup mask");
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false);
    camera->setUpVector({0, 1, 0});
    auto first = trans::TransDB::create<WindowDB>();
    auto second = trans::TransDB::create<WindowDB>();
    for (const auto& window : {first, second}) {
        doc->registerDBInstance(window, AppDBTypes::WINDOW_DB);
        require(doc->getDB<WindowDB>(window->getDBInstanceID()) == window,
                "Cleanup viewport was not registered in the document");
        require(window->bindCameraId(camera->getDBInstanceID()), "Cleanup camera binding failed");
        window->getCoordinateSystem()->setLogicalViewportSize({900, 700});
        TestPickViewport::Attachment attachment;
        attachment.viewId = window->getDBInstanceID();
        attachment.generation = 1;
        attachment.logicalSize = QSizeF(900, 700);
        TestPickViewport::attach(attachment);
    }
    doc->setActiveWindow(first->getDBInstanceID());
    SelectionBridge::instance()->setSelectedObjects({owner.instance->getDBInstanceID()});
    require(bridge->selectMask(mask->getDBInstanceID().getValue()), "Cannot enter cleanup mask");
    camera->setTarget({0, 0, 0});
    camera->setPosition({0, 0, 80});
    first->updateActiveCamera();
    second->updateActiveCamera();
    const auto pointer = [&](const std::shared_ptr<WindowDB>& window, QEvent::Type type, QPointF p) {
        QMouseEvent event(type, p, p, p,
            type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        const MouseInputEvent input{std::uint64_t(window->getDBInstanceID().getValue()), &event};
        if (type == QEvent::MouseButtonPress) dispatch.onMousePressEvent(input);
        else if (type == QEvent::MouseMove) dispatch.onMouseMoveEvent(input);
        else dispatch.onMouseReleaseEvent(input);
    };
    const auto preview = [&] {
        return doc->getDB<TransientPolyDataActorDB>(SelectionBridge::instance()->selectedId());
    };
    require(bool(preview()), "Cleanup mask has no selected preview");
    const auto initialOwnerPose = owner.instance->getTransform();
    const auto outside = screen(second, {6, 6, 10});
    pointer(second, QEvent::MouseButtonPress, outside);
    pointer(second, QEvent::MouseMove, outside + QPointF(40, 0));
    pointer(second, QEvent::MouseButtonRelease, outside + QPointF(40, 0));
    require(owner.instance->getTransform() == initialOwnerPose && preview(),
            "Cross-view mask input selected or moved the formal model");
    camera->setTarget({0, 0, 0});
    camera->setPosition({0, 0, 80});
    camera->setOrbitMode(false);
    camera->setUpVector({0, 1, 0});
    second->updateActiveCamera();
    const auto unchangedGeometry = preview()->getGeometry();
    bridge->request("name", {{"value", "geometry reuse"}});
    bridge->request("parameter", {{"key", "fiber_corner_stabilization_length"}, {"value", "3"}});
    bridge->request("position", {{"x", 1.f}});
    require(preview()->getGeometry() == unchangedGeometry,
            "Pose/name/parameter edit rebuilt unchanged local geometry");
    transactions.clearHistory();
    const auto initialMaskPose = mask->getTransform();
    bridge->request("confirm");
    require(transactions.canUndo() && mask->getPosition().x == 1, "Cleanup edit was not saved");
    auto grab = screen(second, mask->getPosition());
    pointer(second, QEvent::MouseButtonPress, grab);
    pointer(second, QEvent::MouseMove, grab + QPointF(40, 0));
    require(bridge->state().value("dragging").toBool(), "Cleanup preview drag did not start");
    require(transactions.undo(), "Cleanup edit cannot undo during preview drag");
    QCoreApplication::processEvents();
    require(!bridge->state().value("dragging").toBool() && mask->getTransform() == initialMaskPose,
            "Undo refreshed the mask without cancelling its old gesture");
    pointer(second, QEvent::MouseMove, grab + QPointF(60, 0));
    pointer(second, QEvent::MouseButtonRelease, grab + QPointF(60, 0));
    require(mask->getTransform() == initialMaskPose && transactions.canRedo(),
            "Old gesture overwrote undo or erased redo");
    const auto oldPreviewId = preview()->getDBInstanceID();
    const auto formalPose = mask->getTransform();
    {
        auto transfer = DocumentManager::instance()->transactionDocument().beginTransaction("Transfer mask owner").value();
        require(doc->detachOwnedChild(mask->getDBInstanceID()) &&
                doc->attachOwnedChild(other.instance->getDBInstanceID(), mask->getDBInstanceID(),
                                       FiberMaskDB::kOwnerRelation), "Cannot transfer cleanup mask");
        transfer.commit();
    }
    bridge->request("confirm");
    require(mask->getTransform() == formalPose, "Old owner tool wrote a reparented mask");
    QCoreApplication::processEvents();
    require(!doc->getDBInstance(oldPreviewId) &&
            bridge->state().value("stage").toInt() == 0 &&
            !bridge->state().value("editing").toBool(), "Old owner retained a reparented mask preview");
    bridge->cancel();
    for (const auto& window : {first, second})
        TestPickViewport::detach(window->getDBInstanceID(), 1);
    doc->unregisterDBInstance(owner.instance->getDBInstanceID());
    doc->unregisterDBInstance(other.instance->getDBInstanceID());
    transactions.clearHistory();
    std::cout << "Mask cleanup: cross-view isolation, geometry reuse, undo-during-drag and reparent passed\n";
}
} // namespace
int main(int argc, char** argv) {
    qputenv("GEOPLATFORM_JOURNAL_SESSION", "1");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    try {
        GeoPlatform::AppDB::registerModule();
        GeoPlatform::DBRelations::registerModule();
        GeoPlatform::Interaction::registerModule();
        require(ActionManager::getInstance()->triggerAction("camera.panRotate"),
                "Background camera activation failed");
        geometryCheck();
        sectionCheck();
        auto cube = vtkSmartPointer<vtkCubeSource>::New();
        cube->SetXLength(20);
        cube->SetYLength(20);
        cube->SetZLength(20);
        cube->Update();
        auto triangles = vtkSmartPointer<vtkTriangleFilter>::New();
        triangles->SetInputConnection(cube->GetOutputPort());
        triangles->Update();
        std::vector<GeomTriangle> faces;
        auto data = triangles->GetOutput();
        for (vtkIdType i = 0; i < data->GetNumberOfCells(); ++i) {
            vtkIdType n;
            const vtkIdType* ids;
            data->GetCellPoints(i, n, ids);
            double a[3], b[3], c[3];
            data->GetPoint(ids[0], a);
            data->GetPoint(ids[1], b);
            data->GetPoint(ids[2], c);
            faces.emplace_back(Vector3(a[0], a[1], a[2]), Vector3(b[0], b[1], b[2]),
                               Vector3(c[0], c[1], c[2]));
        }
        cleanupCheck(faces);
        poseSaveCheck(faces);
        interactionCheck(createTestModelGraph(faces, "cube"), "cube");
        STLLoader loader;
        for (const auto* name : {"4xiao", "7xiao"}) {
            const auto mesh = loader.loadSTLSync(QStringLiteral(FIBER_MODELS_DIR) + "/" +
                                                 QString::fromLatin1(name) + ".stl");
            require(mesh.isValid, std::string(name) + ": source model failed to load");
            interactionCheck(createTestModelGraph(mesh.triangles, name), name);
        }
        const auto validationModel = qEnvironmentVariable("LIBSLICER_FIBER_VALIDATION_MODEL");
        if (!validationModel.isEmpty()) {
            const auto mesh = loader.loadSTLSync(validationModel);
            require(mesh.isValid, "Validation STL failed to load");
            interactionCheck(createTestModelGraph(mesh.triangles, "validation STL"), "validation STL");
        }
        ActionManager::getInstance()->cleanupBeforeShutdown();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FiberMaskCheck: " << e.what() << '\n';
        return 1;
    }
}
