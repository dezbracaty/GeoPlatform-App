#include <CameraDB.hpp>
#include <CameraNavigationController.hpp>
#include <cmath>
#include <iostream>

namespace {
bool near(float actual, float expected, float tolerance = 1e-4f)
{
    return std::abs(actual - expected) <= tolerance;
}

bool checkVector(const Vector3& actual, const Vector3& expected)
{
    return near(actual.x, expected.x)
        && near(actual.y, expected.y)
        && near(actual.z, expected.z);
}

Vector3 expectedOrbitUp(float horizontal, float vertical)
{
    return Vector3(
        -std::sin(vertical) * std::cos(horizontal),
        -std::sin(vertical) * std::sin(horizontal),
        std::cos(vertical));
}
}

int main()
{
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(true);
    camera->setOrbitCenter(Vector3(10.0f, 20.0f, 30.0f));
    camera->setOrbitRadius(100.0f);

    const auto front = CameraNavigationController::calculatePresetPose(
        CameraPresetView::Front, camera);
    if (!front
        || !checkVector(front->position, Vector3(110.0f, 20.0f, 30.0f))
        || !checkVector(front->up, Vector3(0.0f, 0.0f, 1.0f))) {
        std::cerr << "Front preset pose is incorrect\n";
        return 1;
    }

    const auto right = CameraNavigationController::calculatePresetPose(
        CameraPresetView::Right, camera);
    if (!right
        || !checkVector(right->position, Vector3(10.0f, 120.0f, 30.0f))) {
        std::cerr << "Right preset pose is incorrect\n";
        return 2;
    }

    if (CameraNavigationController::presetFromOrientation(QStringLiteral("x_pos"))
            != CameraPresetView::Front
        || CameraNavigationController::presetFromOrientation(QStringLiteral("y_pos"))
            != CameraPresetView::Right
        || CameraNavigationController::presetFromOrientation(QStringLiteral("z_pos"))
            != CameraPresetView::Top) {
        std::cerr << "Orientation widget mapping is incorrect\n";
        return 3;
    }

    if (!CameraNavigationController::setPreset(CameraPresetView::Back, camera)
        || !near(camera->getHorizontalAngle(), static_cast<float>(M_PI))
        || !near(camera->getVerticalAngle(), 0.0f)) {
        std::cerr << "Preset application is incorrect\n";
        return 4;
    }

    const auto beforeSnapshot = camera->getRenderStateSnapshot();
    const Vector3 snapshotCenter(3.0f, -7.0f, 11.0f);
    constexpr float snapshotHorizontal = 0.7f;
    constexpr float snapshotVertical = 0.35f;
    constexpr float snapshotRadius = 123.0f;
    camera->updateOrbitParameters(snapshotCenter,
                                  snapshotHorizontal,
                                  snapshotVertical,
                                  snapshotRadius);

    const auto snapshot = camera->getRenderStateSnapshot();
    const Vector3 expectedSnapshotPosition(
        snapshotCenter.x + snapshotRadius * std::cos(snapshotVertical) * std::cos(snapshotHorizontal),
        snapshotCenter.y + snapshotRadius * std::cos(snapshotVertical) * std::sin(snapshotHorizontal),
        snapshotCenter.z + snapshotRadius * std::sin(snapshotVertical));
    if (snapshot.revision != beforeSnapshot.revision + 1
        || !checkVector(snapshot.position, expectedSnapshotPosition)
        || !checkVector(snapshot.target, snapshotCenter)
        || !checkVector(snapshot.orbit.center, snapshotCenter)
        || !near(snapshot.orbit.horizontalAngle, snapshotHorizontal)
        || !near(snapshot.orbit.verticalAngle, snapshotVertical)
        || !near(snapshot.orbit.radius, snapshotRadius)) {
        std::cerr << "Camera render snapshot is not atomically published\n";
        return 5;
    }

    // The former 85-degree dead stop must remain responsive, while a narrow
    // pole margin prevents the camera from crossing upside down.
    camera->updateOrbitParameters(Vector3(), 0.0f, 1.48f, 100.0f);
    const auto beforePoleSnapshot = camera->getRenderStateSnapshot();
    if (!CameraNavigationController::orbitTurntable(0.0f, 0.1f, camera)
        || camera->getVerticalAngle() <= 1.48f
        || camera->getVerticalAngle() >= static_cast<float>(M_PI * 0.5)
        || camera->getUpVector().z <= 0.0f
        || camera->getRenderStateSnapshot().revision != beforePoleSnapshot.revision + 1) {
        std::cerr << "Turntable pitch is unresponsive or crossed the pole\n";
        return 6;
    }

    // Turntable rotation is path-independent and always reconstructs a
    // canonical world-up frame, even if an earlier pose carried roll.
    constexpr float baseHorizontal = 0.35f;
    constexpr float baseVertical = 0.4f;
    camera->updateOrbitParameters(Vector3(), baseHorizontal, baseVertical, 100.0f);
    const Vector3 basePosition = camera->getPosition();
    const Vector3 baseUp = camera->getUpVector();
    camera->setUpVector(Vector3(1.0f, 0.0f, 0.0f));
    if (!CameraNavigationController::orbitTurntable(0.25f, 0.15f, camera)) {
        std::cerr << "Turntable rejected a valid drag\n";
        return 7;
    }
    const Vector3 directPosition = camera->getPosition();
    const Vector3 directUp = camera->getUpVector();
    const float directHorizontal = camera->getHorizontalAngle();
    const float directVertical = camera->getVerticalAngle();
    if (!checkVector(directUp, expectedOrbitUp(directHorizontal, directVertical))) {
        std::cerr << "Turntable retained camera roll\n";
        return 8;
    }

    camera->updateOrbitParameters(Vector3(), baseHorizontal, baseVertical, 100.0f);
    if (!CameraNavigationController::orbitTurntable(0.125f, 0.075f, camera)
        || !CameraNavigationController::orbitTurntable(0.125f, 0.075f, camera)
        || !checkVector(camera->getPosition(), directPosition)
        || !checkVector(camera->getUpVector(), directUp)
        || !near(camera->getHorizontalAngle(), directHorizontal)
        || !near(camera->getVerticalAngle(), directVertical)) {
        std::cerr << "Turntable result depends on drag event segmentation\n";
        return 9;
    }

    if (!CameraNavigationController::orbitTurntable(-0.25f, -0.15f, camera)
        || !checkVector(camera->getPosition(), basePosition)
        || !checkVector(camera->getUpVector(), baseUp)) {
        std::cerr << "Closed turntable drag accumulated camera roll\n";
        return 10;
    }

    // Reversing away from the pole must respond immediately; outward input at
    // the cap must never flip the camera upside down.
    camera->updateOrbitParameters(Vector3(), 0.0f, 10.0f, 100.0f);
    const float cappedVertical = camera->getVerticalAngle();
    CameraNavigationController::orbitTurntable(0.0f, 0.5f, camera);
    if (!near(camera->getVerticalAngle(), cappedVertical)
        || camera->getUpVector().z <= 0.0f
        || !CameraNavigationController::orbitTurntable(0.0f, -0.05f, camera)
        || camera->getVerticalAngle() >= cappedVertical) {
        std::cerr << "Turntable pole constraint is unstable or sticky\n";
        return 11;
    }

    // Zoom and pan must keep rebuilding the same roll-free orbit frame.
    const Vector3 canonicalUp = camera->getUpVector();
    if (!CameraNavigationController::zoom(0.5f, camera)
        || !checkVector(camera->getUpVector(), canonicalUp)
        || !CameraNavigationController::pan(Vector3(2.0f, -3.0f, 4.0f), camera)
        || !checkVector(camera->getUpVector(), canonicalUp)) {
        std::cerr << "Zoom or pan introduced camera roll\n";
        return 12;
    }

    // Screen-space orbit uses the short viewport dimension, so the same
    // proportional drag must produce the same pose at every resolution.
    const Vector3 gestureCenter(5.0f, 6.0f, 7.0f);
    constexpr float gestureHorizontal = 0.4f;
    constexpr float gestureVertical = 0.2f;
    constexpr float gestureRadius = 100.0f;
    const QPointF gestureStart(120.0, 80.0);
    camera->updateOrbitParameters(
        gestureCenter, gestureHorizontal, gestureVertical, gestureRadius);
    const auto smallGesture = CameraNavigationController::beginOrbitGesture(
        gestureStart, Vector2(800.0f, 600.0f), camera);
    if (!smallGesture || !CameraNavigationController::orbitFromScreenDrag(
            *smallGesture, gestureStart + QPointF(300.0, 150.0), 1.0f, camera)) {
        std::cerr << "Normalized orbit gesture was rejected\n";
        return 13;
    }
    const float smallHorizontal = camera->getHorizontalAngle();
    const float smallVertical = camera->getVerticalAngle();
    const Vector3 smallPosition = camera->getPosition();
    if (!near(smallHorizontal,
              gestureHorizontal - static_cast<float>(M_PI * 0.5)) ||
        !near(smallVertical,
              gestureVertical + static_cast<float>(M_PI * 0.25))) {
        std::cerr << "Normalized orbit angle mapping is incorrect\n";
        return 14;
    }

    camera->updateOrbitParameters(
        gestureCenter, gestureHorizontal, gestureVertical, gestureRadius);
    const auto largeGesture = CameraNavigationController::beginOrbitGesture(
        gestureStart, Vector2(1600.0f, 1200.0f), camera);
    if (!largeGesture || !CameraNavigationController::orbitFromScreenDrag(
            *largeGesture, gestureStart + QPointF(600.0, 300.0), 1.0f, camera) ||
        !near(camera->getHorizontalAngle(), smallHorizontal) ||
        !near(camera->getVerticalAngle(), smallVertical) ||
        !checkVector(camera->getPosition(), smallPosition)) {
        std::cerr << "Orbit gesture depends on viewport resolution\n";
        return 15;
    }

    // Updating from the immutable press snapshot makes the final pose
    // independent of mouse-event segmentation.
    camera->updateOrbitParameters(
        gestureCenter, gestureHorizontal, gestureVertical, gestureRadius);
    const auto segmentedGesture =
        CameraNavigationController::beginOrbitGesture(
            gestureStart, Vector2(800.0f, 600.0f), camera);
    if (!segmentedGesture ||
        !CameraNavigationController::orbitFromScreenDrag(
            *segmentedGesture,
            gestureStart + QPointF(120.0, 60.0), 1.0f, camera) ||
        !CameraNavigationController::orbitFromScreenDrag(
            *segmentedGesture,
            gestureStart + QPointF(300.0, 150.0), 1.0f, camera) ||
        !near(camera->getHorizontalAngle(), smallHorizontal) ||
        !near(camera->getVerticalAngle(), smallVertical) ||
        !checkVector(camera->getPosition(), smallPosition)) {
        std::cerr << "Orbit gesture depends on mouse event segmentation\n";
        return 16;
    }

    // Exponential wheel zoom is continuous and symmetric: one positive unit
    // followed by one negative unit returns to the original distance.
    camera->updateOrbitParameters(Vector3(), 0.0f, 0.3f, 100.0f);
    if (!CameraNavigationController::zoomFromScroll(1.0f, 1.0f, camera) ||
        !near(camera->getOrbitRadius(), 100.0f / 1.1f, 1e-3f) ||
        !CameraNavigationController::zoomFromScroll(-1.0f, 1.0f, camera) ||
        !near(camera->getOrbitRadius(), 100.0f, 1e-3f) ||
        CameraNavigationController::zoomFromScroll(0.0f, 1.0f, camera)) {
        std::cerr << "Exponential wheel zoom is not symmetric\n";
        return 17;
    }

    // Orthographic zoom changes projection size rather than camera radius.
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
    camera->setOrthographicSize(20.0f);
    const float orthographicRadius = camera->getOrbitRadius();
    if (!CameraNavigationController::zoomFromScroll(1.0f, 1.0f, camera) ||
        !near(camera->getOrthographicSize(), 20.0f / 1.1f, 1e-3f) ||
        !near(camera->getOrbitRadius(), orthographicRadius) ||
        !CameraNavigationController::zoomFromScroll(-1.0f, 1.0f, camera) ||
        !near(camera->getOrthographicSize(), 20.0f, 1e-3f)) {
        std::cerr << "Orthographic wheel zoom changed camera distance\n";
        return 19;
    }

#if defined(__APPLE__) && defined(__clang__)
    // Captured macOS authoring regression: a one-ULP camera pose difference
    // changed the same stroke's stored facet labels across arm64/x86_64.
    // Exact values here intentionally protect that numerical contract.
    auto authoringCamera = trans::TransDB::create<CameraDB>();
    authoringCamera->updateOrbitParameters(
        {110.0f, 110.0f, 49.959999084472656f},
        -1.2566370964050293f, 0.7853981852531433f, 424.9015808105469f);
    authoringCamera->setFieldOfView(45.0f);
    authoringCamera->setNearClippingPlane(1.0f);
    authoringCamera->setFarClippingPlane(2150.0f);
    if (authoringCamera->getPosition() !=
        Vector3(202.844390869140625f, -175.74566650390625f, 350.4107666015625f)) {
        std::cerr << "Authoring orbit position changed across CPU arithmetic\n";
        return 22;
    }
    authoringCamera->updateOrbitParameters(
        {34.544f, 78.223f, 10.722f}, 0.3f, 0.4f, 628.345f);
    const auto authoringPreset = CameraNavigationController::calculatePresetPose(
        CameraPresetView::Isometric, authoringCamera);
    if (!authoringPreset || authoringPreset->position !=
        Vector3(397.319183349609375f, 440.9981689453125f, 373.49713134765625f)) {
        std::cerr << "Authoring preset position changed across CPU arithmetic\n";
        return 26;
    }

#endif
    return 0;
}
