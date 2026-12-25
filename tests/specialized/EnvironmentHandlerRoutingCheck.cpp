#include <ActionContext.hpp>
#include <ActionHandlerRegistry.hpp>
#include <ActionManager.hpp>
#include <IActionHandlerBase.hpp>

#include <QCoreApplication>
#include <QMouseEvent>

#include <memory>

namespace {

class EnvironmentBoundHandler final : public IActionHandlerBase {
public:
    HandlerType getHandlerType() const override {
        return HandlerType::Middleware;
    }

    bool isPersistent() const override {
        return true;
    }

    bool supportsEnvironment(const QString& environment) const override {
        return environment == QStringLiteral("normal");
    }

    ActionState onEnter(std::shared_ptr<ActionContext>) override {
        ++enterCount;
        presentationVisible = true;
        setActive(true);
        return ActionState::FinishedAndKeepActive;
    }

    void onExit() override {
        setActive(false);
    }

    void onSuspend() override {
        ++suspendCount;
        presentationVisible = false;
    }

    void onResume() override {
        ++resumeCount;
        presentationVisible = true;
    }

    bool onMouseMoveEvent(QMouseEvent* event) override {
        if (!event) {
            return false;
        }
        ++mouseMoveCount;
        return true;
    }

    int enterCount{0};
    int suspendCount{0};
    int resumeCount{0};
    int mouseMoveCount{0};
    int logicalSelection{42};
    bool presentationVisible{false};
};

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto handler = std::make_shared<EnvironmentBoundHandler>();
    constexpr auto actionCode = "test.environmentBoundHandler";
    if (!ActionHandlerRegistry::instance().registerFactory(
            QString::fromLatin1(actionCode),
            [handler]() -> std::shared_ptr<IActionHandlerBase> {
                return handler;
            })) {
        return 1;
    }

    auto* manager = ActionManager::getInstance();
    if (!manager || manager->currentEnvironment() != QStringLiteral("normal") ||
        !manager->triggerAction(QString::fromLatin1(actionCode)) ||
        handler->enterCount != 1) {
        return 2;
    }

    QMouseEvent move(
        QEvent::MouseMove, QPointF(10.0, 20.0), QPointF(10.0, 20.0),
        QPointF(10.0, 20.0), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    if (!manager->onMouseMoveEvent(MouseInputEvent{42, &move}) ||
        handler->mouseMoveCount != 1) {
        return 3;
    }

    manager->setEnvironment(QStringLiteral("preview"));
    if (handler->suspendCount != 1 ||
        handler->presentationVisible || handler->logicalSelection != 42 ||
        manager->onMouseMoveEvent(MouseInputEvent{42, &move}) ||
        handler->mouseMoveCount != 1 ||
        manager->triggerAction(QString::fromLatin1(actionCode))) {
        return 4;
    }

    manager->setEnvironment(QStringLiteral("preview"));
    if (handler->suspendCount != 1) {
        return 5;
    }

    manager->setEnvironment(QStringLiteral("normal"));
    if (handler->resumeCount != 1 || !handler->presentationVisible ||
        handler->logicalSelection != 42 ||
        !manager->onMouseMoveEvent(MouseInputEvent{42, &move}) ||
        handler->mouseMoveCount != 2) {
        return 6;
    }

    manager->cleanupBeforeShutdown();
    return 0;
}
