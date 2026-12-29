#include "CameraNavigationController.hpp"

#include "CameraUtil.hpp"
#include <CameraDB.hpp>
#include <DocumentManager.hpp>
#include <WindowDB.hpp>
#include <WindowDBManager.hpp>
#include "Foundation/Log.h"
#include <algorithm>
#include <cmath>

#if defined(__APPLE__) && defined(__clang__)
// Match camera pose rounding across the two macOS architectures.
#pragma clang fp contract(off)
#endif

namespace {
constexpr float kPoleMargin = static_cast<float>(M_PI / 180.0); // 1 degree
constexpr float kMinVerticalAngle = static_cast<float>(-M_PI * 0.5) + kPoleMargin;
constexpr float kMaxVerticalAngle = static_cast<float>(M_PI * 0.5) - kPoleMargin;
constexpr float kOrbitRadiansPerShortViewport = static_cast<float>(M_PI);
constexpr float kWheelZoomExponent = 0.09531018f; // log(1.1): one step is 1.1x.

std::shared_ptr<CameraDB> resolveCamera(std::shared_ptr<CameraDB> camera)
{
    return camera ? std::move(camera) : CameraNavigationController::currentCamera();
}

std::pair<float, float> presetAngles(CameraPresetView preset)
{
    switch (preset) {
    case CameraPresetView::Front:
        return {0.0f, 0.0f};
    case CameraPresetView::Back:
        return {static_cast<float>(M_PI), 0.0f};
    case CameraPresetView::Right:
        return {static_cast<float>(M_PI * 0.5), 0.0f};
    case CameraPresetView::Left:
        return {static_cast<float>(-M_PI * 0.5), 0.0f};
    case CameraPresetView::Bottom:
        return {0.0f, kMinVerticalAngle};
    case CameraPresetView::Top:
        return {0.0f, kMaxVerticalAngle};
    case CameraPresetView::Isometric:
        return {static_cast<float>(M_PI * 0.25),
                static_cast<float>(std::atan(1.0 / std::sqrt(2.0)))};
    }
    return {0.0f, 0.0f};
}

Vector3 positionFromOrbit(const Vector3& center,
                          float horizontalAngle,
                          float verticalAngle,
                          float radius)
{
    const float cosVertical = std::cos(verticalAngle);
    return Vector3(
        center.x + radius * cosVertical * std::cos(horizontalAngle),
        center.y + radius * cosVertical * std::sin(horizontalAngle),
        center.z + radius * std::sin(verticalAngle));
}

Vector3 upFromOrbit(float horizontalAngle, float verticalAngle)
{
    return Vector3(
        -std::sin(verticalAngle) * std::cos(horizontalAngle),
        -std::sin(verticalAngle) * std::sin(horizontalAngle),
        std::cos(verticalAngle));
}
}

std::shared_ptr<CameraDB> CameraNavigationController::currentCamera()
{
    auto* documentManager = DocumentManager::instance();
    if (!documentManager) {
        return nullptr;
    }

    WindowDBManager windowManager(documentManager);
    const auto activeWindow = windowManager.getActiveWindowDB();
    if (!activeWindow) {
        LOG_DEBUG("CameraNavigationController: no active WindowDB");
        return nullptr;
    }

    auto camera = activeWindow->getCamera();
    if (!camera) {
        LOG_DEBUG("CameraNavigationController: active WindowDB has no associated CameraDB");
    }
    return camera;
}

std::optional<CameraPresetView> CameraNavigationController::presetFromAction(
    const QString& actionCode)
{
    if (actionCode == QStringLiteral("camera.view.front")) {
        return CameraPresetView::Front;
    }
    if (actionCode == QStringLiteral("camera.view.back")) {
        return CameraPresetView::Back;
    }
    if (actionCode == QStringLiteral("camera.view.right")) {
        return CameraPresetView::Right;
    }
    if (actionCode == QStringLiteral("camera.view.left")) {
        return CameraPresetView::Left;
    }
    if (actionCode == QStringLiteral("camera.view.bottom")) {
        return CameraPresetView::Bottom;
    }
    if (actionCode == QStringLiteral("camera.view.top")) {
        return CameraPresetView::Top;
    }
    if (actionCode == QStringLiteral("camera.view.isometric")) {
        return CameraPresetView::Isometric;
    }
    return std::nullopt;
}

std::optional<CameraPresetView> CameraNavigationController::presetFromOrientation(
    const QString& viewName)
{
    if (viewName == QStringLiteral("x_pos")) {
        return CameraPresetView::Front;
    }
    if (viewName == QStringLiteral("x_neg")) {
        return CameraPresetView::Back;
    }
    if (viewName == QStringLiteral("y_pos")) {
        return CameraPresetView::Right;
    }
    if (viewName == QStringLiteral("y_neg")) {
        return CameraPresetView::Left;
    }
    if (viewName == QStringLiteral("z_pos")) {
        return CameraPresetView::Top;
    }
    if (viewName == QStringLiteral("z_neg")) {
        return CameraPresetView::Bottom;
    }
    if (viewName == QStringLiteral("isometric")) {
        return CameraPresetView::Isometric;
    }
    return std::nullopt;
}

std::optional<CameraViewPose> CameraNavigationController::calculatePresetPose(
    CameraPresetView preset,
    std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return std::nullopt;
    }

    const auto [horizontalAngle, verticalAngle] = presetAngles(preset);
    const bool orbitMode = camera->getOrbitMode();
    const Vector3 center = orbitMode ? camera->getOrbitCenter() : camera->getTarget();
    const float radius = orbitMode ? camera->getOrbitRadius()
                                   : std::max(camera->getDistanceToTarget(), 0.1f);

    CameraViewPose pose;
    pose.position = positionFromOrbit(center, horizontalAngle, verticalAngle, radius);
    pose.target = center;
    pose.up = upFromOrbit(horizontalAngle, verticalAngle);
    pose.orbitCenter = center;
    pose.horizontalAngle = horizontalAngle;
    pose.verticalAngle = verticalAngle;
    pose.radius = radius;
    pose.orbitMode = orbitMode;
    return pose;
}

std::optional<CameraViewPose> CameraNavigationController::calculateDirectionPose(
    const Vector3& direction, const CameraDB& camera)
{
    if (!std::isfinite(direction.x) || !std::isfinite(direction.y) ||
        !std::isfinite(direction.z) || direction == Vector3{}) {
        return std::nullopt;
    }

    const double x = direction.x;
    const double y = direction.y;
    const double yaw = std::atan2(y, x);
    const double pitch = std::clamp(
        std::atan2(static_cast<double>(direction.z), std::hypot(x, y)),
        -M_PI / 2 + M_PI / 180, M_PI / 2 - M_PI / 180);
    const Vector3 outward(std::cos(pitch) * std::cos(yaw),
                          std::cos(pitch) * std::sin(yaw), std::sin(pitch));
    CameraViewPose pose;
    pose.target = camera.getTarget();
    pose.position = pose.target + outward * camera.getDistanceToTarget();
    pose.up = Vector3(-std::sin(pitch) * std::cos(yaw),
                      -std::sin(pitch) * std::sin(yaw), std::cos(pitch));
    return pose;
}

void CameraNavigationController::applyDirectionTransition(
    CameraDB& camera, const CameraViewPose& start, const CameraViewPose& target, float progress)
{
    if (progress >= 1.0f) {
        camera.setViewPose(target.position, target.up);
        return;
    }
    camera.setViewPose(start.position + (target.position - start.position) * progress,
                       start.up + (target.up - start.up) * progress);
}

bool CameraNavigationController::fitScene(std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return false;
    }
    CameraUtil::smartFitCamera(camera);
    return true;
}

bool CameraNavigationController::resetDefault(std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return false;
    }
    camera->resetToDefault();
    return true;
}

bool CameraNavigationController::setPreset(CameraPresetView preset,
                                           std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    const auto pose = calculatePresetPose(preset, camera);
    if (!camera || !pose) {
        return false;
    }

    if (pose->orbitMode) {
        camera->updateOrbitParameters(pose->orbitCenter,
                                      pose->horizontalAngle,
                                      pose->verticalAngle,
                                      pose->radius);
    } else {
        camera->setPosition(pose->position);
        camera->setTarget(pose->target);
        camera->setUpVector(pose->up);
    }
    return true;
}

bool CameraNavigationController::toggleProjection(std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return false;
    }

    camera->setProjectionTypeEnum(
        camera->isPerspective()
            ? CameraDB::ProjectionType::ORTHOGRAPHIC
            : CameraDB::ProjectionType::PERSPECTIVE);
    return true;
}

bool CameraNavigationController::updateOrbit(const Vector3& center,
                                             float horizontalAngle,
                                             float verticalAngle,
                                             float radius,
                                             std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera || !camera->getOrbitMode()) {
        return false;
    }
    camera->updateOrbitParameters(center, horizontalAngle, verticalAngle, radius);
    return true;
}

bool CameraNavigationController::orbitTurntable(
    float horizontalDelta,
    float verticalDelta,
    std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera || !camera->getOrbitMode()) {
        return false;
    }

    constexpr float kAngleEpsilon = 1e-7f;
    if (std::abs(horizontalDelta) <= kAngleEpsilon
        && std::abs(verticalDelta) <= kAngleEpsilon) {
        return false;
    }

    const float currentHorizontal = camera->getHorizontalAngle();
    const float currentVertical = camera->getVerticalAngle();
    const float newHorizontal = std::remainder(
        currentHorizontal + horizontalDelta,
        static_cast<float>(2.0 * M_PI));
    const float newVertical = std::clamp(
        currentVertical + verticalDelta,
        kMinVerticalAngle,
        kMaxVerticalAngle);

    const bool horizontalChanged = std::abs(newHorizontal - currentHorizontal) > kAngleEpsilon;
    const bool verticalChanged = std::abs(newVertical - currentVertical) > kAngleEpsilon;
    if (!horizontalChanged && !verticalChanged) {
        return false;
    }

    // Reconstructing from yaw/elevation intentionally removes roll. Horizontal
    // input always means world-Z yaw, independent of the preceding drag path.
    camera->updateOrbitParameters(
        camera->getOrbitCenter(),
        newHorizontal,
        newVertical,
        camera->getOrbitRadius());
    return true;
}

std::optional<CameraOrbitGesture>
CameraNavigationController::beginOrbitGesture(
    const QPointF& pointerStart,
    const Vector2& logicalViewportSize,
    std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera || !camera->getOrbitMode() ||
        logicalViewportSize.x <= 0.0f || logicalViewportSize.y <= 0.0f) {
        return std::nullopt;
    }

    CameraOrbitGesture gesture;
    gesture.pointerStart = pointerStart;
    gesture.logicalViewportSize = logicalViewportSize;
    gesture.center = camera->getOrbitCenter();
    gesture.horizontalAngle = camera->getHorizontalAngle();
    gesture.verticalAngle = camera->getVerticalAngle();
    gesture.radius = camera->getOrbitRadius();
    return gesture;
}

bool CameraNavigationController::orbitFromScreenDrag(
    const CameraOrbitGesture& gesture,
    const QPointF& currentPointer,
    float sensitivity,
    std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera || !camera->getOrbitMode() || !gesture.isValid()) {
        return false;
    }

    const float shortViewport = std::min(
        gesture.logicalViewportSize.x, gesture.logicalViewportSize.y);
    const float radiansPerPixel = kOrbitRadiansPerShortViewport /
        std::max(shortViewport, 1.0f);
    const float gain = std::clamp(sensitivity, 0.05f, 8.0f);
    const QPointF delta = currentPointer - gesture.pointerStart;
    const float horizontal = std::remainder(
        gesture.horizontalAngle -
            static_cast<float>(delta.x()) * radiansPerPixel * gain,
        static_cast<float>(2.0 * M_PI));
    const float vertical = std::clamp(
        gesture.verticalAngle +
            static_cast<float>(delta.y()) * radiansPerPixel * gain,
        kMinVerticalAngle,
        kMaxVerticalAngle);

    constexpr float kAngleEpsilon = 1e-7f;
    if (std::abs(horizontal - camera->getHorizontalAngle()) <= kAngleEpsilon &&
        std::abs(vertical - camera->getVerticalAngle()) <= kAngleEpsilon &&
        gesture.center == camera->getOrbitCenter() &&
        std::abs(gesture.radius - camera->getOrbitRadius()) <= 1e-5f) {
        return false;
    }

    camera->updateOrbitParameters(
        gesture.center, horizontal, vertical, gesture.radius);
    return true;
}

bool CameraNavigationController::pan(const Vector3& delta,
                                     std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return false;
    }
    constexpr float kTranslationEpsilon = 1e-7f;
    if (std::abs(delta.x) <= kTranslationEpsilon &&
        std::abs(delta.y) <= kTranslationEpsilon &&
        std::abs(delta.z) <= kTranslationEpsilon) {
        return false;
    }
    camera->pan(delta);
    return true;
}

bool CameraNavigationController::zoom(float scaleFactor,
                                      std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return false;
    }

    scaleFactor = std::clamp(scaleFactor, 0.1f, 10.0f);
    if (camera->isOrthographic()) {
        constexpr float kMinOrthographicSize = 0.01f;
        constexpr float kMaxOrthographicSize = 100000.0f;
        const float currentSize = camera->getOrthographicSize();
        const float nextSize = std::clamp(
            currentSize * scaleFactor,
            kMinOrthographicSize,
            kMaxOrthographicSize);
        if (std::abs(nextSize - currentSize) <= 1e-6f) {
            return false;
        }
        camera->setOrthographicSize(nextSize);
        return true;
    }
    if (camera->getOrbitMode()) {
        camera->zoom(scaleFactor);
    } else {
        const Vector3 movement = camera->getForwardVector()
            * (camera->getDistanceToTarget() * (1.0f - scaleFactor));
        camera->setPosition(camera->getPosition() + movement);
    }
    return true;
}

bool CameraNavigationController::zoomFromScroll(
    float scrollUnits,
    float sensitivity,
    std::shared_ptr<CameraDB> camera)
{
    if (!std::isfinite(scrollUnits) || std::abs(scrollUnits) <= 1e-6f) {
        return false;
    }
    const float gain = std::clamp(sensitivity, 0.05f, 8.0f);
    const float boundedUnits = std::clamp(scrollUnits, -24.0f, 24.0f);
    const float factor = std::exp(
        -boundedUnits * kWheelZoomExponent * gain);
    return zoom(factor, std::move(camera));
}

bool CameraNavigationController::syncOrbitFromPosition(
    std::shared_ptr<CameraDB> camera)
{
    camera = resolveCamera(std::move(camera));
    if (!camera) {
        return false;
    }
    camera->syncOrbitParametersFromPosition();
    return true;
}
