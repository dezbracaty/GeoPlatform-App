#include <CameraBridge.hpp>
#include <WindowDB.hpp>
#include <DocumentManager.hpp>
#include <TransactionManager.hpp>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QStandardPaths>
#include <QTest>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool result, const char* message) { if (!result) throw std::runtime_error(message); }
bool same(const Vector3& a, const Vector3& b) {
    return std::abs(a.x-b.x) < .001f && std::abs(a.y-b.y) < .001f && std::abs(a.z-b.z) < .001f;
}
}
int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    try {
        auto* document = DocumentManager::instance();
        TransientUpdateGuard transient;
        auto camera = trans::TransDB::create<CameraDB>();
        auto window = trans::TransDB::create<WindowDB>();
        document->registerDBInstance(window, TypeID::WINDOW_DB);
        check(window->bindCameraId(camera->getDBInstanceID()), "Camera binding failed");
        document->setActiveWindow(window->getDBInstanceID());
        camera->setOrbitMode(true);
        camera->updateOrbitParameters(Vector3(10,20,30), .3f, .4f, 100.f);
        CameraBridge bridge;
        // The new query computes targets without modifying the current camera.
        const auto original = camera->getPosition();
        const auto pose = bridge.calculateTargetPose({1,1,1});
        check(pose.size() == 2 && same(camera->getPosition(), original), "Pose query mutated camera");
        check(bridge.calculateTargetPose({}).isEmpty(), "Zero direction was accepted");
        const QVector3D center(10,20,30);
        const QVector3D corner = center + QVector3D(1,1,1).normalized() * 100.f;
        check((pose.value("position").value<QVector3D>()-corner).length() < .001f,
              "Corner pose disagrees with independent geometry");
        // Pole views retain a one-degree margin and a unit, perpendicular up vector.
        const float margin = std::acos(-1.f) / 180.f;
        for (const float sign : {1.f, -1.f}) {
            const auto pole = bridge.calculateTargetPose({0,0,sign});
            const auto position = pole.value("position").value<QVector3D>();
            const auto up = pole.value("up").value<QVector3D>();
            const QVector3D expectedOffset(100.f*std::sin(margin), 0,
                                           sign*100.f*std::cos(margin));
            const QVector3D expectedUp(-sign*std::cos(margin), 0, std::sin(margin));
            check((position-center-expectedOffset).length() < .001f, "Pole target or margin is incorrect");
            check(std::abs((position-center).length()-100.f) < .001f, "Pole view changed camera distance");
            check((up-expectedUp).length() < .001f && std::abs(up.length()-1.f) < .001f &&
                  std::abs(QVector3D::dotProduct(up, (position-center).normalized())) < .001f,
                  "Pole up vector is incorrect");
        }
        qmlRegisterSingletonInstance("GPlatform", 1, 0, "CameraBridge", &bridge);
        QQmlEngine engine;
        bool qmlWarning = false;
        QObject::connect(&engine, &QQmlEngine::warnings, [&](const QList<QQmlError>& errors) {
            qmlWarning = true;
            for (const auto& error : errors) std::cerr << error.toString().toStdString() << '\n';
        });
        QQmlComponent component(&engine, QUrl::fromLocalFile(QStringLiteral(CAMERA_ANIMATION_QML)));
        std::unique_ptr<QObject> animator(component.create());
        if (!animator) {
            for (const auto& error : component.errors()) std::cerr << error.toString().toStdString() << '\n';
            throw std::runtime_error("QML camera animation failed to load");
        }
        const auto animate = [&](QVector3D direction) {
            check(QMetaObject::invokeMethod(animator.get(), "animateToDirection",
                Q_ARG(QVariant, QVariant::fromValue(direction))), "QML animation invocation failed");
        };
        const auto waitForAnimation = [&] {
            check(QTest::qWaitFor([&] { return !animator->property("running").toBool(); }, 2000),
                  "Camera animation did not finish before the deadline");
        };
        animate({1,1,1});
        waitForAnimation();
        const auto target = corner;
        check(same(camera->getPosition(), Vector3(target.x(),target.y(),target.z())), "Corner click missed target");
        check(std::abs(camera->getOrbitRadius()-100) < .001f, "Completed animation did not sync orbit");
        animate({1,0,0});
        QTest::qWait(45);
        const auto interruptedPosition = camera->getPosition();
        const float interruptedRadius = (QVector3D(interruptedPosition.x, interruptedPosition.y,
                                                   interruptedPosition.z)-center).length();
        animate({0,-1,0});
        const auto latest = center + QVector3D(0,-interruptedRadius,0);
        waitForAnimation();
        check(same(camera->getPosition(), Vector3(latest.x(),latest.y(),latest.z())), "Latest click did not win");
        // A retained inactive workspace must neither start nor write into the camera.
        std::unique_ptr<QObject> inactive(component.create());
        check(bool(inactive), "Cannot load second workspace animation");
        check(inactive->setProperty("active", false), "Cannot deactivate second workspace");
        const auto beforeInactive = camera->getPosition();
        check(QMetaObject::invokeMethod(inactive.get(), "animateToDirection",
            Q_ARG(QVariant, QVariant::fromValue(QVector3D(-1,0,0)))), "Inactive animation invocation failed");
        check(!inactive->property("running").toBool(), "Inactive workspace started animation");
        QTest::qWait(300);
        check(same(camera->getPosition(), beforeInactive), "Inactive workspace wrote into camera");
        animate({-1,0,0});
        waitForAnimation();
        check(same(camera->getPosition(), Vector3(10-interruptedRadius,20,30)) &&
              !inactive->property("running").toBool(), "Active direction navigation failed with retained inactive workspace");
        animator->setProperty("duration", 600);
        animate({0,0,1});
        QTest::qWait(100);
        check(animator->property("running").toBool(), "QML duration is not used");
        animator->setProperty("active", false);
        const auto stopped = camera->getPosition();
        QTest::qWait(300);
        check(same(camera->getPosition(), stopped), "Inactive workspace kept animating");
        animator->setProperty("active", true);
        animate({1,0,0});
        QTest::qWait(45);
        auto otherCamera = trans::TransDB::create<CameraDB>();
        auto otherWindow = trans::TransDB::create<WindowDB>();
        document->registerDBInstance(otherWindow, TypeID::WINDOW_DB);
        check(otherWindow->bindCameraId(otherCamera->getDBInstanceID()), "Other camera binding failed");
        const auto otherPosition = otherCamera->getPosition();
        document->setActiveWindow(otherWindow->getDBInstanceID());
        QTest::qWait(300);
        check(!animator->property("running").toBool() && same(otherCamera->getPosition(), otherPosition), "Animation wrote into another camera");
        check(!qmlWarning, "QML camera animation emitted warnings");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
