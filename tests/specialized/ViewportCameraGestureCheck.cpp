#include <ActionHandlerRegistry.hpp>
#include <AppDBTypes.hpp>
#include <ActionManager.hpp>
#include <CameraDB.hpp>
#include <CameraUtil.hpp>
#include <DBRelationsRegistration.hpp>
#include "TestModelGraphFixture.hpp"
#include <DocumentManager.hpp>
#include <PanRotateBGHandler.hpp>
#include <QuickActionController.hpp>
#include <TransactionManager.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <ViewportInputRouter.hpp>
#include <WindowDB.hpp>

#include <QCoreApplication>
#include <QStandardPaths>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
bool near(float a, float b, float tolerance = 0.001f) { return std::abs(a - b) < tolerance; }
bool same(const Vector3& a, const Vector3& b, float tolerance = 0.001f) {
    return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance);
}
int checkWorkspaceProjection() {
    DocumentManager::instance();
    TransientUpdateGuard transient;
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(true);
    // Pan projection is captured once at press time. Equal proportional
    // drags must map to equal world distances at different resolutions.
    camera->updateOrbitParameters(Vector3(), 0.0f, 0.0f, 10.0f);
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::PERSPECTIVE);
    camera->setFieldOfView(60.0f);
    ViewportCoordinateSystem coordinates;
    coordinates.setActiveCamera(camera);
    coordinates.setLogicalViewportSize(Vector2(800.0f, 600.0f));
    const auto smallProjection = coordinates.projectionSnapshot();
    const Vector3 smallPan = smallProjection.worldDeltaFromScreenDrag(
        QPointF(400.0, 300.0), QPointF(500.0, 350.0), Vector3());
    coordinates.setLogicalViewportSize(Vector2(1600.0f, 1200.0f));
    const auto largeProjection = coordinates.projectionSnapshot();
    const Vector3 largePan = largeProjection.worldDeltaFromScreenDrag(
        QPointF(800.0, 600.0), QPointF(1000.0, 700.0), Vector3());
    if (!smallProjection.isValid() || !largeProjection.isValid() ||
        !same(smallPan, largePan, 1e-4f)) {
        std::cerr << "Projected pan depends on viewport resolution\n";
        return 18;
    }


    camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
    camera->setOrthographicSize(20.0f);
    const auto orthoMatrix = camera->calculateProjectionMatrix();
    if (!near(orthoMatrix[12], 0, 1e-4f) || !near(orthoMatrix[13], 0, 1e-4f) ||
        !near(orthoMatrix[14], 0, 1e-4f) || !near(orthoMatrix[15], 1, 1e-4f)) {
        std::cerr << "Orthographic projection changes homogeneous w with depth\n";
        return 20;
    }
    camera->setOrbitMode(false);
    camera->setPosition({0, 0, 10});
    camera->setTarget({0, 0, 0});
    camera->setUpVector({0, 1, 0});
    coordinates.setLogicalViewportSize({800, 600});
    const auto orthographicProjection = coordinates.projectionSnapshot();
    const auto centerRay = orthographicProjection.rayFromScreen({400, 300});
    const auto edgeRay = orthographicProjection.rayFromScreen({650, 100});
    if (!same(centerRay.direction, {0, 0, -1}, 1e-4f) ||
        !same(centerRay.direction, edgeRay.direction, 1e-4f)) {
        std::cerr << "Orthographic rays are not parallel toward the target\n";
        return 21;
    }


#if defined(__APPLE__) && defined(__clang__)
    auto authoringCamera = trans::TransDB::create<CameraDB>();
    authoringCamera->updateOrbitParameters(
        {110.0f, 110.0f, 49.959999084472656f},
        -1.2566370964050293f, 0.7853981852531433f, 424.9015808105469f);
    authoringCamera->setFieldOfView(45.0f);
    authoringCamera->setNearClippingPlane(1.0f);
    authoringCamera->setFarClippingPlane(2150.0f);
    ViewportCoordinateSystem authoringCoordinates;
    authoringCoordinates.setActiveCamera(authoringCamera);
    authoringCoordinates.setLogicalViewportSize({1382.0f, 894.0f});
    authoringCoordinates.setDevicePixelRatio(1.0);
    const auto authoringRay = authoringCoordinates.rayFromScreen({690, 449});
    if (authoringRay.origin !=
            Vector3(202.6254425048828f, -175.07472229003906f, 349.702392578125f)
        || authoringRay.direction !=
            Vector3(-0.21898390352725983f, 0.6709643602371216f, -0.7084157466888428f)) {
        std::cerr << "Authoring screen ray changed across CPU arithmetic\n";
        return 23;
    }
    const auto authoringClip = authoringCoordinates.projectionSnapshot().clipFromWorld(
        {128.425f, 63.732f, 92.547f});
    if (authoringClip != Vector4(5.037532806396484f, -12.137743949890137f,
                                 357.980621337890625f, 359.646820068359375f)) {
        std::cerr << "Authoring clip projection changed across CPU arithmetic\n";
        return 25;
    }
    // Import fitting has its own position calculation; exercising only the
    // orbit setter would miss the original startup camera divergence.
    GeoPlatform::DBRelations::registerModule();
    const auto framingGraph = createTestBoxModel({110.0f, 110.0f, 50.0f}, {220.0f, 220.0f, 100.0f});
    const auto framingCube = framingGraph.instance;
    CameraUtil::smartFitCamera(authoringCamera);
    if (authoringCamera->getPosition() !=
        Vector3(202.844390869140625f, -175.74566650390625f, 350.450775146484375f)) {
        const auto position = authoringCamera->getPosition();
        const auto bounds = framingCube->worldBounds();
        std::cerr << "Import framing position changed across CPU arithmetic: "
                  << position.x << ',' << position.y << ',' << position.z
                  << " bounds=" << bounds.min.x << ',' << bounds.min.y << ',' << bounds.min.z
                  << ':' << bounds.max.x << ',' << bounds.max.y << ',' << bounds.max.z << '\n';
        return 24;
    }
#endif
    return 0;
}

class RightButtonTool final : public IActionHandlerBase {
public:
    HandlerType getHandlerType() const override { return HandlerType::Middleware; }
    bool isPersistent() const override { return true; }
    ActionState onEnter(std::shared_ptr<ActionContext>) override { setActive(true); return ActionState::FinishedAndKeepActive; }
    void onExit() override { setActive(false); }
    bool onMousePressEvent(QMouseEvent* event) override {
        return enabled && event->button() == Qt::RightButton;
    }
    bool onMouseMoveEvent(QMouseEvent*) override { return enabled; }
    bool onMouseReleaseEvent(QMouseEvent*) override { return enabled; }
    bool enabled{false};
};
}

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--projection")) return checkWorkspaceProjection();
    try {
        DocumentManager::instance();
        TransientUpdateGuard transient;
        auto camera = trans::TransDB::create<CameraDB>();
        auto window = trans::TransDB::create<WindowDB>();
        DocumentManager::instance()->registerDBInstance(window, AppDBTypes::WINDOW_DB);
        camera->setOrbitMode(true);
        camera->updateOrbitParameters(Vector3(), 0.3f, 0.4f, 100.0f);
        camera->setFieldOfView(60.0f);
        camera->setNearClippingPlane(1.0f);
        camera->setFarClippingPlane(1000.0f);
        check(window->bindCameraId(camera->getDBInstanceID()), "Camera binding failed");
        window->getCoordinateSystem()->setLogicalViewportSize(Vector2(800, 600));
        const auto view = window->getDBInstanceID().getValue();
        auto otherCamera = trans::TransDB::create<CameraDB>();
        auto otherWindow = trans::TransDB::create<WindowDB>();
        DocumentManager::instance()->registerDBInstance(otherWindow, AppDBTypes::WINDOW_DB);
        check(otherWindow->bindCameraId(otherCamera->getDBInstanceID()), "Second camera binding failed");
        otherWindow->getCoordinateSystem()->setLogicalViewportSize(Vector2(800, 600));
        const auto otherView = otherWindow->getDBInstanceID().getValue();
        const auto otherPosition = otherCamera->getPosition();

        auto cameraHandler = std::make_shared<PanRotateBGHandler>();
        auto tool = std::make_shared<RightButtonTool>();
        auto& registry = ActionHandlerRegistry::instance();
        check(registry.registerFactory("test.cameraGesture", [cameraHandler] { return cameraHandler; }), "Camera registration failed");
        check(registry.registerFactory("test.rightButtonTool", [tool] { return tool; }), "Tool registration failed");
        auto* actions = ActionManager::getInstance();
        check(actions->triggerAction("test.cameraGesture"), "Camera activation failed");
        check(actions->triggerAction("test.rightButtonTool"), "Tool activation failed");
        auto* router = ViewportInputRouter::getInstance();
        int menus = 0;
        QObject::connect(QuickActionController::getInstance(), &QuickActionController::showQuickActionMenu,
                         &app, [&menus](qreal, qreal, const QString&) { ++menus; });
        auto send = [&](const char* type, Qt::MouseButton button, Qt::MouseButtons buttons,
                        double x, double y, qulonglong target = 0) {
            router->pushMouseEvent(target ? target : view, QString::fromLatin1(type), button, buttons,
                {}, Qt::NoModifier, false, x, y, x, y, x, y);
        };
        auto press = [&] { send("press", Qt::RightButton, Qt::RightButton, 400, 300); };
        auto release = [&] { send("release", Qt::RightButton, Qt::NoButton, 400, 300); };
        auto wheel = [&](Qt::MouseButtons buttons) {
            router->pushWheelEvent(view, {400, 300}, {400, 300}, {0, 40}, {0, 120},
                                  buttons, Qt::NoModifier, Qt::ScrollUpdate, false);
        };

        check(DocumentManager::instance()->getDBInstance(window->getDBInstanceID()) == window, "Window missing from document");
        check(window->getCamera() == camera, "Window lost camera binding");
        const auto initial = camera->getRenderStateSnapshot();
        press();
        check(menus == 0, "Menu opened on press");
        send("move", Qt::NoButton, Qt::RightButton, 402, 301);
        release();
        check(menus == 1, "Stationary right-click did not open exactly one menu");
        check(same(camera->getPosition(), initial.position), "Stationary right-click moved the camera");
        release();
        check(menus == 1, "Unmatched release opened a menu");

        for (auto projection : {CameraDB::ProjectionType::PERSPECTIVE, CameraDB::ProjectionType::ORTHOGRAPHIC}) {
            camera->setProjectionTypeEnum(projection);
            camera->setOrthographicSize(40);
            const auto before = camera->getRenderStateSnapshot();
            const auto projectionBefore = window->getCoordinateSystem()->projectionSnapshot();
            const float ortho = camera->getOrthographicSize();
            press();
            send("move", Qt::NoButton, Qt::RightButton, 440, 320);
            const auto after = camera->getRenderStateSnapshot();
            check(!same(after.position, before.position), "Right drag did not pan");
            check(same(after.position - before.position, after.target - before.target), "Pan changed camera direction");
            check(near(after.orbit.radius, before.orbit.radius) && near(camera->getOrthographicSize(), ortho), "Pan changed zoom");
            wheel(Qt::RightButton);
            check(near(camera->getOrbitRadius(), before.orbit.radius) && near(camera->getOrthographicSize(), ortho), "Wheel zoomed during drag");
            send("move", Qt::NoButton, Qt::RightButton, 400, 300);
            release();
            check(menus == 1, "Drag returning to start opened a menu");
            // Projection/unprojection uses floats; judge the round trip in screen
            // pixels rather than requiring sub-micron world-coordinate equality.
            const auto screenBefore = projectionBefore.screenFromWorld(before.target);
            const auto screenAfter = projectionBefore.screenFromWorld(camera->getTarget());
            check(std::abs(screenAfter.x - screenBefore.x) < 0.5f &&
                  std::abs(screenAfter.y - screenBefore.y) < 0.5f,
                  "Round-trip pan displaced the view by more than half a pixel");
            wheel(Qt::NoButton);
            check(projection == CameraDB::ProjectionType::PERSPECTIVE
                      ? !near(camera->getOrbitRadius(), before.orbit.radius)
                      : !near(camera->getOrthographicSize(), ortho), "Wheel zoom did not resume");
        }

        press();
        send("move", Qt::NoButton, Qt::RightButton, 404, 300);
        release();
        check(menus == 1, "Exact drag threshold opened a menu");
        press();
        send("release", Qt::RightButton, Qt::NoButton, 420, 300);
        check(menus == 1, "Displaced release without move opened a menu");

        press();
        cameraHandler->onExit();
        cameraHandler->onEnter(nullptr);
        auto before = camera->getPosition();
        send("move", Qt::NoButton, Qt::RightButton, 440, 320);
        release();
        check(menus == 1 && same(camera->getPosition(), before), "Cancelled gesture survived");
        press();
        send("move", Qt::NoButton, Qt::NoButton, 400, 300);
        release();
        check(menus == 1, "Lost button state opened a menu");

        press();
        send("release", Qt::RightButton, Qt::NoButton, 400, 300, otherView);
        send("move", Qt::NoButton, Qt::RightButton, 440, 320, otherView);
        check(same(otherCamera->getPosition(), otherPosition), "Gesture moved another view");
        send("release", Qt::LeftButton, Qt::RightButton, 400, 300);
        before = camera->getPosition();
        send("move", Qt::NoButton, Qt::RightButton, 440, 320);
        check(!same(camera->getPosition(), before), "Unrelated release ended the gesture");
        release();
        check(menus == 1, "Cross-view or unrelated release opened a menu");

        // Existing middle-button navigation must still use the same pan path.
        before = camera->getPosition();
        send("press", Qt::MiddleButton, Qt::MiddleButton, 400, 300);
        send("move", Qt::NoButton, Qt::MiddleButton, 440, 320);
        send("release", Qt::MiddleButton, Qt::NoButton, 440, 320);
        check(!same(camera->getPosition(), before) && menus == 1, "Middle drag regressed");
        const auto angle = camera->getHorizontalAngle();
        send("press", Qt::LeftButton, Qt::LeftButton, 400, 300);
        send("move", Qt::NoButton, Qt::LeftButton, 440, 320);
        send("release", Qt::LeftButton, Qt::NoButton, 440, 320);
        check(!near(angle, camera->getHorizontalAngle()), "Left orbit regressed");

        tool->enabled = true;
        before = camera->getPosition();
        press(); release();
        press();
        send("move", Qt::NoButton, Qt::RightButton, 440, 320);
        release();
        check(menus == 1 && same(camera->getPosition(), before), "Tool-owned right input reached camera or menu");
        tool->enabled = false;
        press(); release();
        check(menus == 2, "Right-click did not recover after tool interaction");
        actions->cleanupBeforeShutdown();
        std::cout << "Viewport camera gestures passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
