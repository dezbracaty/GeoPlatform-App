#include <ActionManager.hpp>
#include <AppDBTypes.hpp>
#include <AppDBRegistration.hpp>
#include <CameraDB.hpp>
#include <CameraNavigationActionHandler.hpp>
#include <DocumentManager.hpp>
#include <InteractionRegistration.hpp>
#include <KeyboardShortcutManager.hpp>
#include <TransactionManager.hpp>
#include <ViewportInputRouter.hpp>
#include <WindowDB.hpp>

#include <QGuiApplication>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

bool same(const Vector3& a, const Vector3& b) {
    const auto delta = a - b;
    return std::hypot(delta.x, delta.y, delta.z) < .001f;
}

const auto directionAction = QStringLiteral("camera.view.direction");
const auto started = directionAction + QStringLiteral(".animation.start");
const auto stopped = directionAction + QStringLiteral(".animation.stop");
const auto completed = directionAction + QStringLiteral(".completed");
const auto cancelled = directionAction + QStringLiteral(".cancelled");
const auto frontCompleted = QStringLiteral("camera.view.front.completed");

QVariantMap direction(float x, float y, float z) {
    return {{QStringLiteral("direction"), QVariantList{x, y, z}}};
}
}

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    try {
        const QTemporaryDir config;
        check(config.isValid(), "Could not isolate shortcut configuration");
        qputenv("GEOPLATFORM_CONFIG_ROOT", config.path().toUtf8());
        GeoPlatform::AppDB::registerModule();
        GeoPlatform::Interaction::registerModule();

        auto* document = DocumentManager::instance();
        TransientUpdateGuard transient;
        const auto camera = trans::TransDB::create<CameraDB>();
        const auto window = trans::TransDB::create<WindowDB>();
        document->registerDBInstance(window, AppDBTypes::WINDOW_DB);
        check(window->bindCameraId(camera->getDBInstanceID()), "Camera binding failed");
        check(document->setActiveWindow(window->getDBInstanceID()), "Could not activate test view");
        camera->setOrbitMode(true);
        const Vector3 center(10, 20, 30);
        camera->updateOrbitParameters(center, .3f, .4f, 100.f);
        check(KeyboardShortcutManager::getInstance()->getActionForShortcut("1") == "camera.view.front",
              "Could not load the production front-view shortcut");

        auto* manager = ActionManager::getInstance();
        auto* router = ViewportInputRouter::getInstance();
        QStringList events;
        manager->setActionEventFactory([&events](const QString& action) {
            return [action, &events](const QString& event) { events.append(action + '.' + event); };
        });
        const auto cleanup = qScopeGuard([manager] {
            manager->cleanupBeforeShutdown();
            manager->setActionEventFactory({});
        });
        const auto waitFor = [&](const QString& event) {
            check(QTest::qWaitFor([&] { return events.contains(event); }, 2000),
                  qPrintable(QStringLiteral("Camera event missing: ") + event));
            check(!router->cameraDirectionAnimating(), "Camera remained locked after the animation");
        };
        const auto pressFront = [&] {
            for (const int type : {0, 1}) {
                router->pushKeyEvent(window->getDBInstanceID().getValue(), false, 1, false,
                                     Qt::Key_1, Qt::NoModifier, 0, QStringLiteral("1"), type);
            }
        };

        const auto original = camera->getPosition();
        check(manager->triggerAction(directionAction, direction(1, 1, 1)), "Corner action was rejected");
        check(router->cameraDirectionAnimating() && events == QStringList{started},
              "Direction did not hold the input lock while running");
        check(QTest::qWaitFor([&] { return !same(camera->getPosition(), original); }, 140),
              "Direction did not interpolate position");
        check(!manager->triggerAction(directionAction, direction(0, -1, 0)),
              "Busy direction admitted a second direction request");
        pressFront();
        waitFor(completed);
        const auto corner = center + Vector3(1, 1, 1) * (100.f / std::sqrt(3.f));
        check(same(camera->getPosition(), corner) && std::abs(camera->getOrbitRadius() - 100.f) < .001f,
              "A direction or shortcut interrupted the first pose");
        check(events == QStringList{started, stopped, completed},
              "Ignored input produced a camera event or the animation completed out of order");

        pressFront();
        check(same(camera->getPosition(), center + Vector3(100, 0, 0)) && events.last() == frontCompleted,
              "The same shortcut did not work after unlock");

        events.clear();
        check(manager->triggerAction(directionAction, direction(0, 0, 1)),
              "A new direction did not work after unlock");
        waitFor(completed);
        const float margin = std::acos(-1.f) / 180.f;
        const auto top = center + Vector3(100.f * std::sin(margin), 0, 100.f * std::cos(margin));
        check(same(camera->getPosition(), top) && events == QStringList{started, stopped, completed},
              "Top direction changed the expected pole pose");

        events.clear();
        check(manager->triggerAction(directionAction, direction(0, -1, 0)), "Gesture setup failed");
        CameraNavigationActionHandler::cancelTransitionForGesture(camera);
        waitFor(cancelled);
        check(events == QStringList{started, stopped, cancelled}, "Gesture cancellation did not close the animation");

        const auto otherCamera = trans::TransDB::create<CameraDB>();
        const auto otherWindow = trans::TransDB::create<WindowDB>();
        document->registerDBInstance(otherWindow, AppDBTypes::WINDOW_DB);
        check(otherWindow->bindCameraId(otherCamera->getDBInstanceID()), "Other camera binding failed");
        const auto otherPosition = otherCamera->getPosition();
        events.clear();
        check(manager->triggerAction(directionAction, direction(0, 0, -1)), "View-switch setup failed");
        check(document->setActiveWindow(otherWindow->getDBInstanceID()), "Other view activation failed");
        waitFor(cancelled);
        check(events == QStringList{started, stopped, cancelled} && same(otherCamera->getPosition(), otherPosition),
              "Switched view was written by the old animation");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Camera direction lock, production shortcut, gesture and view switching passed\n";
    return 0;
}
