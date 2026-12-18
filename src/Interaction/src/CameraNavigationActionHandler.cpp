#include "CameraNavigationActionHandler.hpp"
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(
    CameraNavigationActionHandler,
    "camera.reset",
    "camera.fitScene",
    "camera.resetDefault",
    "camera.view.direction",
    "camera.view.front",
    "camera.view.back",
    "camera.view.right",
    "camera.view.left",
    "camera.view.bottom",
    "camera.view.top",
    "camera.view.isometric",
    "camera.projection.toggle")

#include "ActionContext.hpp"
#include "ActionHandlerRegistry.hpp"
#include "AIDescriptorHelper.hpp"
#include <CameraDB.hpp>
#include <DocumentManager.hpp>
#include "Foundation/Log.h"
#include <utility>

namespace {
const auto directionAction = QStringLiteral("camera.view.direction");

std::shared_ptr<CameraNavigationActionHandler> directionHandler() {
    return std::dynamic_pointer_cast<CameraNavigationActionHandler>(
        ActionHandlerRegistry::instance().getHandler(directionAction));
}

std::optional<Vector3> requestedDirection(const QVariantMap& params) {
    const auto values = params.value(QStringLiteral("direction")).toList();
    if (values.size() != 3) return std::nullopt;

    float components[3];
    for (qsizetype i = 0; i < values.size(); ++i) {
        switch (values[i].typeId()) {
        case QMetaType::Int:
        case QMetaType::UInt:
        case QMetaType::LongLong:
        case QMetaType::ULongLong:
        case QMetaType::Float:
        case QMetaType::Double:
            components[i] = values[i].toFloat();
            break;
        default:
            return std::nullopt;
        }
    }
    return Vector3(components[0], components[1], components[2]);
}
}

CameraNavigationActionHandler::CameraNavigationActionHandler(QObject* parent)
    : StandardActionHandler(parent) {
    m_animation.setDuration(220);
    m_animation.setEasingCurve(QEasingCurve::InOutCubic);
    m_animation.setStartValue(0.0);
    m_animation.setEndValue(1.0);
    connect(&m_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        const auto progress = value.toFloat();
        if (m_animation.state() != QAbstractAnimation::Running || progress >= 1.0f) return;
        if (const auto camera = transitionCamera()) {
            CameraNavigationController::applyDirectionTransition(*camera, m_startPose, m_targetPose, progress);
        } else {
            finishTransition(true);
        }
    });
    connect(&m_animation, &QVariantAnimation::finished, this, [this] { finishTransition(false); });
}

ActionState CameraNavigationActionHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);
    if (context && context->getActionCode() == directionAction) {
        if (startDirectionTransition(context)) return ActionState::Pending;
    } else {
        performAction(context);
    }
    return ActionState::FinishedAndExit;
}

void CameraNavigationActionHandler::onExit() {
    finishTransition(true);
    StandardActionHandler::onExit();
}

bool CameraNavigationActionHandler::isDirectionAnimating() {
    const auto handler = directionHandler();
    return handler && handler->m_animation.state() == QAbstractAnimation::Running;
}

void CameraNavigationActionHandler::cancelTransitionForGesture(const std::shared_ptr<CameraDB>& camera) {
    const auto handler = directionHandler();
    if (!camera || !handler || handler->m_transitionCamera.lock() != camera) return;
    handler->finishTransition(true);
    CameraNavigationController::syncOrbitFromPosition(camera);
}

bool CameraNavigationActionHandler::startDirectionTransition(const std::shared_ptr<ActionContext>& context) {
    const auto direction = requestedDirection(context->getParams());
    const auto camera = CameraNavigationController::currentCamera();
    if (!camera) {
        context->setError(ActionErrorCode::TargetNotFound, "No camera found in scene");
        return false;
    }
    const auto target = direction ? CameraNavigationController::calculateDirectionPose(*direction, *camera)
                                  : std::nullopt;
    if (!target) {
        context->setError(ActionErrorCode::InvalidParams, "Expected a finite, non-zero camera direction");
        return false;
    }
    m_startPose.position = camera->getPosition();
    m_startPose.up = camera->getUpVector();
    if (m_startPose.position == target->position && m_startPose.up == target->up) return false;

    m_targetPose = *target;
    m_transitionView = DocumentManager::instance()->getActiveWindowId();
    m_transitionCamera = camera;
    reportInvocationState(context, QStringLiteral("running"));
    context->reportEvent(QStringLiteral("animation.start"));
    m_animation.start();
    return true;
}

std::shared_ptr<CameraDB> CameraNavigationActionHandler::transitionCamera() const {
    const auto camera = m_transitionCamera.lock();
    if (!camera || DocumentManager::instance()->getActiveWindowId() != m_transitionView ||
        CameraNavigationController::currentCamera() != camera) return {};
    return camera;
}

void CameraNavigationActionHandler::finishTransition(bool cancelled) {
    if (!m_context || m_context->getActionCode() != directionAction ||
        m_context->invocationState().isEmpty()) return;

    const auto context = std::exchange(m_context, {});
    const auto camera = cancelled ? nullptr : transitionCamera();
    m_animation.stop();
    m_transitionCamera.reset();
    if (camera) {
        CameraNavigationController::applyDirectionTransition(*camera, m_startPose, m_targetPose, 1.0f);
        CameraNavigationController::syncOrbitFromPosition(camera);
    }
    context->reportEvent(QStringLiteral("animation.stop"));
    completeInvocation(context, CompletionDisposition::Exit, QVariantMap{{QStringLiteral("cancelled"), !camera}});
}

ActionState CameraNavigationActionHandler::onEnterForAI(
    std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);
    const bool ok = performAction(context);
    if (ok && context && !context->hasError()) {
        context->setResult(QVariantMap{
            {"cameraAction", context->getActionCode()},
            {"success", true}
        });
    }
    return ActionState::FinishedAndExit;
}

const QHash<QString, QVariantMap>&
CameraNavigationActionHandler::aiDescriptorTable() const {
    static const QHash<QString, QVariantMap> table = {
        {"camera.reset", makeDescriptor(
            "camera.reset",
            "Reset Camera",
            "Smart-fit camera to current scene content.",
            "write",
            {},
            {"camera", "view"}
        )},
        {"camera.fitScene", makeDescriptor(
            "camera.fitScene",
            "Fit Camera to Scene",
            "Smart-fit camera to current scene content.",
            "write",
            {},
            {"camera", "view"}
        )}
    };
    return table;
}

bool CameraNavigationActionHandler::performAction(
    std::shared_ptr<ActionContext> context) {
    if (!context) {
        LOG_ERROR("Camera navigation action is missing its context");
        return false;
    }

    auto camera = CameraNavigationController::currentCamera();
    if (!camera) {
        context->setError(ActionErrorCode::TargetNotFound,
                          "No camera found in scene");
        return false;
    }

    const QString actionCode = context->getActionCode();
    bool success = false;
    if (actionCode == QStringLiteral("camera.reset")
        || actionCode == QStringLiteral("camera.fitScene")) {
        success = CameraNavigationController::fitScene(camera);
        if (success) {
            LOG_INFO("Camera fitted to scene");
        }
    } else if (actionCode == QStringLiteral("camera.resetDefault")) {
        success = CameraNavigationController::resetDefault(camera);
        if (success) {
            LOG_INFO("Camera reset to default view");
        }
    } else if (actionCode == QStringLiteral("camera.projection.toggle")) {
        success = CameraNavigationController::toggleProjection(camera);
        if (success) {
            LOG_INFO("Camera projection switched to {}",
                     camera->isPerspective() ? "perspective" : "orthographic");
        }
    } else if (const auto preset =
                   CameraNavigationController::presetFromAction(actionCode)) {
        success = CameraNavigationController::setPreset(*preset, camera);
    } else {
        context->setError(ActionErrorCode::InvalidParams,
                          QString("Unsupported camera action: %1").arg(actionCode));
        LOG_WARN("Unsupported camera action: {}", actionCode.toStdString());
        return false;
    }

    if (!success && !context->hasError()) {
        context->setError(ActionErrorCode::Internal,
                          QString("Camera action failed: %1").arg(actionCode));
    }
    return success;
}
