#pragma once

#include <QObject>
#include <QVariantMap>
#include <QVariantList>
#include <QMouseEvent>
#include <QKeyEvent>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <QString>
#include <qqmlregistration.h>
#include <QQmlEngine>
#include <QJSEngine>
#include <QHash>
#include <functional>
#include "InteractionInputEvent.hpp"
#include "IActionHandlerBase.hpp"

// 前向声明
class IActionHandlerBase;
class ActionContext;

class ActionManager : public QObject {
    Q_OBJECT

public:
    using HandlerPtr = std::shared_ptr<IActionHandlerBase>;

    static ActionManager* getInstance();


    // 析构函数 - 负责清理所有 handler
    ~ActionManager();

    // QML接口 - 直接触发action
    Q_INVOKABLE bool triggerAction(const QString& actionCode,
                                   const QVariantMap& params = QVariantMap());

    Q_INVOKABLE QVariantMap lastActionOutcome() const { return m_lastActionOutcome; }

    // Application-owned admission, evaluated before constructing a handler.
    using AdmissionPolicy = std::function<QString(const QString&, bool)>;
    void setAdmissionPolicy(AdmissionPolicy policy) { m_admissionPolicy = std::move(policy); }
    using ActionEventFactory = std::function<std::function<void(const QString&)>(const QString&)>;
    void setActionEventFactory(ActionEventFactory factory) { m_actionEventFactory = std::move(factory); }
    QVariantMap invokeActionWithReceipt(const QString& actionCode,
                                       const QVariantMap& params = {},
                                       const QVariantMap& metadata = {});
    // Finite native operations: completion is published after handler cleanup.
    QVariantMap invokeTrackedAction(const QString& actionCode,
                                    const QVariantMap& params = {},
                                    const QVariantMap& metadata = {},
                                    const std::shared_ptr<ActionContext>& completionOwner = {},
                                    CompletionDisposition ownerDisposition = CompletionDisposition::Exit);


    // AI-facing APIs
    Q_INVOKABLE QVariantList listActionsForAI();
    Q_INVOKABLE QVariantList listActionSummariesForAI(); // lightweight: actionCode + title only
    Q_INVOKABLE QVariantMap describeActionForAI(const QString& actionCode);
    Q_INVOKABLE bool triggerActionByAI(const QString& actionCode,
                                       const QVariantMap& params = QVariantMap(),
                                       const QVariantMap& meta = QVariantMap());
    Q_INVOKABLE QVariantMap invokeActionByAI(const QString& actionCode,
                                             const QVariantMap& params = QVariantMap(),
                                             const QVariantMap& meta = QVariantMap());
    Q_INVOKABLE QVariantMap triggerActionSequenceByAI(const QVariantList& steps,
                                                      const QVariantMap& meta = QVariantMap());

    // View-qualified input entry points used by Interaction input routing.
    bool onMousePressEvent(const MouseInputEvent& input);
    bool onMouseMoveEvent(const MouseInputEvent& input);
    bool onMouseReleaseEvent(const MouseInputEvent& input);
    bool onWheelEvent(const WheelInputEvent& input);
    bool onKeyPressEvent(const KeyInputEvent& input);
    bool onKeyReleaseEvent(const KeyInputEvent& input);

    // Compatibility entry points for direct tests and non-viewport callers.
    bool onMousePressEvent(QMouseEvent* event);
    bool onMouseMoveEvent(QMouseEvent* event);
    bool onMouseReleaseEvent(QMouseEvent* event);
    bool onWheelEvent(QWheelEvent* event);
    bool onKeyPressEvent(QKeyEvent* event);
    bool onKeyReleaseEvent(QKeyEvent* event);

    // Unified exit path for the current exclusive handler.
    void deactivateActiveHandler();

    // Environment is supplied by the Interaction layer so BaseInteraction
    // does not depend on the UI environment implementation.
    void setEnvironment(const QString& environment);
    const QString& currentEnvironment() const { return m_currentEnvironment; }

    // 关闭管理
    void stopAcceptingActions();
    bool isAcceptingActions() const { return m_acceptingActions; }

    // 安全的关闭前清理方法 - 无日志记录，避免崩溃
    void cleanupBeforeShutdown();

signals:
    void actionTriggered(const QString& actionCode);
    void actionCompleted(const QString& actionCode, bool success);
    void invocationStateChanged(const QString& invocationId, const QVariantMap& state);
    void invocationCompleted(const QString& invocationId, const QVariantMap& outcome);

private slots:
    // 处理Handler的后台请求
    void onHandlerRequestBackground();
    void onHandlerRequestResume();
    void onHandlerRequestExit();
    void onHandlerInvocationCompleted(const QString& invocationId,
                                      const QVariantMap& outcome);

private:
    // 私有构造函数（单例）
    explicit ActionManager(QObject* parent = nullptr);

    bool triggerActionInternal(const QString& actionCode,
                               const QVariantMap& params,
                               bool aiInvoke,
                               const QString& invocationId = QString(),
                               const QVariantMap& invocationMetadata = QVariantMap(),
                               QVariantMap* receipt = nullptr);
    bool checkAdmission(const QString& actionCode, bool aiInvoke, QVariantMap* receipt = nullptr,
                        const QVariantMap& metadata = {});
    AdmissionPolicy m_admissionPolicy;
    ActionEventFactory m_actionEventFactory;
    // Handler管理（内部使用）
    bool hasActivation(const HandlerPtr& handler) const;
    void exitHandler(const HandlerPtr& handler);
    void resumeSuspendedHandler();
    QVariantMap finishInvocation(const QString& id, CompletionDisposition disposition, bool async);
    bool canRunHandler(const HandlerPtr& handler) const;

    // 分层Handler管理
    std::vector<HandlerPtr> m_backgroundHandlers; // 后台层（始终活跃）
    std::vector<HandlerPtr> m_middlewareHandlers; // 中间层
    HandlerPtr m_activeHandler;                   // 活跃层（独占）
    HandlerPtr m_suspendedHandler;                // 暂停的Handler（后台执行中）

    QString m_currentEnvironment{QStringLiteral("normal")};
    std::unordered_set<IActionHandlerBase*> m_environmentSuspendedHandlers;

    // 是否接受新的 action
    bool m_acceptingActions = true;

    // Last action outcome snapshot (used by AI sequence receipt).
    QVariantMap m_lastActionOutcome;
    qulonglong m_lastActionOutcomeSeq = 0;
    struct PendingInvocation {
        QVariantMap data;
        HandlerPtr handler;
        std::shared_ptr<ActionContext> context;
        std::shared_ptr<ActionContext> completionOwner;
        CompletionDisposition ownerDisposition{CompletionDisposition::Exit};
        quint64 generation{0};
        bool entering{true};
    };
    QHash<QString, PendingInvocation> m_pendingInvocations;
    QHash<IActionHandlerBase*, quint64> m_handlerGenerations;
    std::unordered_set<IActionHandlerBase*> m_retainedHandlers;
    std::unordered_set<IActionHandlerBase*> m_exitingHandlers;
    bool m_resumeRequested{false};
};
