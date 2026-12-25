#pragma once

#include "StandardActionHandler.hpp"
#include <CameraNavigationController.hpp>
#include <QVariantAnimation>

/**
 * One-shot camera navigation actions.
 *
 * Continuous pointer gestures remain in PanRotateBGHandler. This handler is
 * the ActionManager adapter for fit, reset, preset-view and projection commands.
 */
class CameraNavigationActionHandler : public StandardActionHandler {
    Q_OBJECT

public:
    explicit CameraNavigationActionHandler(QObject* parent = nullptr);
    HandlerType getHandlerType() const override {
        return HandlerType::Middleware;
    }
    ActionState onEnterForAI(std::shared_ptr<ActionContext> context) override;
    void onExit() override;
    static bool isDirectionAnimating();
    static void cancelTransitionForGesture(const std::shared_ptr<CameraDB>& camera);

protected:
    const QHash<QString, QVariantMap>& aiDescriptorTable() const override;
    ActionState onEnter(std::shared_ptr<ActionContext> context) override;

private:
    bool performAction(std::shared_ptr<ActionContext> context);
    bool startDirectionTransition(const std::shared_ptr<ActionContext>& context);
    std::shared_ptr<CameraDB> transitionCamera() const;
    void finishTransition(bool cancelled);

    QVariantAnimation m_animation;
    DBInstanceID m_transitionView;
    std::weak_ptr<CameraDB> m_transitionCamera;
    CameraViewPose m_startPose;
    CameraViewPose m_targetPose;
};
