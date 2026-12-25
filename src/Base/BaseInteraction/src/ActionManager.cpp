#include "ActionManager.hpp"
#include "BaseInteractionRegistration.hpp"
#include "IActionHandlerBase.hpp"
#include "ActionContext.hpp"
#include "ActionHandlerRegistry.hpp"
#include "Foundation/Log.h"
#include "../include/ActionError.hpp"
#include "ScopedTransactionContextMetadata.hpp"
#include <QQmlEngine>
#include <QJSEngine>
#include <QCoreApplication>
#include <QEventLoop>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {

bool isNumberLike(const QVariant& value) {
    return value.canConvert<double>() &&
           (value.typeId() == QMetaType::Double ||
            value.typeId() == QMetaType::Float ||
            value.typeId() == QMetaType::Int ||
            value.typeId() == QMetaType::LongLong ||
            value.typeId() == QMetaType::UInt ||
            value.typeId() == QMetaType::ULongLong);
}

bool matchesPrimitiveType(const QVariant& value, const QString& expectedType) {
    const QString type = expectedType.trimmed().toLower();
    if (type == "string") {
        return value.typeId() == QMetaType::QString;
    }
    if (type == "number") {
        return isNumberLike(value);
    }
    if (type == "bool" || type == "boolean") {
        return value.typeId() == QMetaType::Bool;
    }
    if (type == "object") {
        return value.typeId() == QMetaType::QVariantMap;
    }
    if (type == "array") {
        return value.typeId() == QMetaType::QVariantList || value.typeId() == QMetaType::QStringList;
    }
    return true;
}

bool validateEnum(const QVariant& value, const QVariantList& allowedValues) {
    if (allowedValues.isEmpty()) {
        return true;
    }
    for (const auto& allowed : allowedValues) {
        if (allowed == value) {
            return true;
        }
        if (allowed.toString() == value.toString()) {
            return true;
        }
    }
    return false;
}

bool isStructuredContractSchema(const QVariantMap& schema) {
    if (schema.isEmpty()) {
        return false;
    }
    return schema.contains("required") ||
           schema.contains("anyOfRequired") ||
           schema.contains("properties") ||
           schema.contains("allowUnknownParams");
}

bool descriptorRequiresStructuredSchema(const QVariantMap& descriptor) {
    const QString level = descriptor.value("sideEffectLevel").toString().trimmed().toLower();
    return level == "write";
}

bool exposeInCapabilityIndex(const QVariantMap& descriptor) {
    return descriptor.value("exposeInCapabilityIndex", true).toBool();
}

bool allowAIInvoke(const QVariantMap& descriptor) {
    return descriptor.value("allowAIInvoke", true).toBool();
}

bool validateWithContract(const QString& actionCode,
                          const QVariantMap& params,
                          const QVariantMap& descriptor,
                          QString& error) {
    error.clear();
    const QVariantMap schema = descriptor.value("inputSchema").toMap();
    if (descriptorRequiresStructuredSchema(descriptor) && !isStructuredContractSchema(schema)) {
        error = QString("%1 missing structured inputSchema contract").arg(actionCode);
        return false;
    }
    if (schema.isEmpty()) {
        return true;
    }

    const QVariantList required = schema.value("required").toList();
    for (const auto& keyValue : required) {
        const QString key = keyValue.toString().trimmed();
        if (key.isEmpty()) {
            continue;
        }
        if (!params.contains(key)) {
            error = QString("%1 missing required param '%2'").arg(actionCode, key);
            return false;
        }
    }

    const QVariantList anyOfRequired = schema.value("anyOfRequired").toList();
    if (!anyOfRequired.isEmpty()) {
        bool anyGroupSatisfied = false;
        for (const auto& groupValue : anyOfRequired) {
            const QVariantList group = groupValue.toList();
            if (group.isEmpty()) {
                continue;
            }
            bool groupSatisfied = true;
            for (const auto& keyValue : group) {
                const QString key = keyValue.toString().trimmed();
                if (key.isEmpty()) {
                    continue;
                }
                if (!params.contains(key)) {
                    groupSatisfied = false;
                    break;
                }
            }
            if (groupSatisfied) {
                anyGroupSatisfied = true;
                break;
            }
        }
        if (!anyGroupSatisfied) {
            error = QString("%1 missing any required key group in anyOfRequired").arg(actionCode);
            return false;
        }
    }

    const QVariantMap properties = schema.value("properties").toMap();
    const bool allowUnknown = schema.value("allowUnknownParams", true).toBool();
    if (!allowUnknown) {
        for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
            if (it.key().startsWith("__")) {
                continue;
            }
            if (!properties.contains(it.key())) {
                error = QString("%1 contains unknown param '%2'").arg(actionCode, it.key());
                return false;
            }
        }
    }

    for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
        const QString key = it.key();
        if (!it.value().canConvert<QVariantMap>()) {
            error = QString("%1 inputSchema.properties['%2'] must be an object").arg(actionCode, key);
            return false;
        }

        if (!params.contains(key)) {
            continue;
        }

        const QVariantMap propRule = it.value().toMap();
        const QString expectedType = propRule.value("type").toString();
        if (!expectedType.isEmpty() && !matchesPrimitiveType(params.value(key), expectedType)) {
            error = QString("%1 param '%2' expects type '%3'").arg(actionCode, key, expectedType);
            return false;
        }

        const QVariantList enumValues = propRule.value("enum").toList();
        if (!enumValues.isEmpty() && !validateEnum(params.value(key), enumValues)) {
            error = QString("%1 param '%2' is outside enum set").arg(actionCode, key);
            return false;
        }
    }

    return true;
}

QVariantMap buildActionOutcome(qulonglong seq,
                               const QString& actionCode,
                               bool accepted,
                               bool success,
                               const QString& error,
                               const QVariant& result,
                               bool isAIInvoke,
                               HandlerType handlerType,
                               bool pending = false,
                               ActionErrorCode errorCode = ActionErrorCode::None) {
    QVariantMap outcome;
    const ActionErrorMeta meta = actionErrorMeta(errorCode);
    outcome.insert("seq", static_cast<qulonglong>(seq));
    outcome.insert("actionCode", actionCode);
    outcome.insert("accepted", accepted);
    outcome.insert("success", success);
    outcome.insert("error", error);
    outcome.insert("error_code", QString::fromLatin1(meta.code));
    outcome.insert("error_category", QString::fromLatin1(meta.category));
    outcome.insert("result", result);
    outcome.insert("isAIInvoke", isAIInvoke);
    outcome.insert("handlerType", static_cast<int>(handlerType));
    outcome.insert("pending", pending);
    return outcome;
}

} // namespace

ActionManager::ActionManager(QObject* parent)
    : QObject(parent) {

}

ActionManager::~ActionManager() {
    cleanupBeforeShutdown();
}

void ActionManager::cleanupBeforeShutdown() {
    m_acceptingActions = false;
    // Snapshot layers because onExit can synchronously change routing.
    const auto middleware = m_middlewareHandlers;
    const auto background = m_backgroundHandlers;
    if (m_activeHandler) exitHandler(m_activeHandler);
    if (m_suspendedHandler) exitHandler(m_suspendedHandler);
    for (const auto& handler : middleware) exitHandler(handler);
    for (const auto& handler : background) exitHandler(handler);
    // Queued completions from onExit must be settled before the registry dies.
    const auto ids = m_pendingInvocations.keys();
    for (const auto& id : ids) {
        const auto context = m_pendingInvocations.value(id).context;
        if (!context) continue;
        if (!context->invocationFinished()) {
            auto result = context->getResult().toMap();
            result.insert("cancelled", true);
            context->setResult(result);
        }
        finishInvocation(id, CompletionDisposition::Exit, true);
    }
    m_pendingInvocations.clear();
    m_handlerGenerations.clear();
    m_environmentSuspendedHandlers.clear();
    ActionHandlerRegistry::instance().clearCache();
}

bool ActionManager::checkAdmission(const QString& actionCode, bool aiInvoke,
                                   QVariantMap* receipt, const QVariantMap& metadata) {
    const QString error = m_admissionPolicy ? m_admissionPolicy(actionCode, aiInvoke) : QString();
    if (error.isEmpty()) return true;
    auto rejected = buildActionOutcome(++m_lastActionOutcomeSeq, actionCode,
        false, false, error, {}, aiInvoke, HandlerType::Exclusive, false,
        ActionErrorCode::SystemUnavailable);
    rejected.insert("metadata", metadata);
    rejected.insert("status", "failed");
    rejected.insert("async", false);
    if (metadata.contains("invocationId")) rejected.insert("invocationId", metadata.value("invocationId"));
    if (receipt) *receipt = rejected;
    m_lastActionOutcome = std::move(rejected);
    return false;
}

QVariantMap ActionManager::invokeActionWithReceipt(const QString& actionCode,
                                                   const QVariantMap& params,
                                                   const QVariantMap& metadata) {
    QVariantMap receipt;
    triggerActionInternal(actionCode, params, false, {}, metadata, &receipt);
    receipt.insert("metadata", metadata);
    return receipt;
}

namespace {
QVariantMap nativeOutcome(QVariantMap outcome) {
    const auto result = outcome.value("result").toMap();
    const bool cancelled = result.value("cancelled").toBool();
    const bool success = outcome.value("success").toBool() && !cancelled &&
        (!result.contains("success") || result.value("success").toBool());
    outcome.insert("success", success);
    outcome.insert("status", cancelled ? "cancelled" : success ? "completed" : "failed");
    if (!success && outcome.value("error").toString().isEmpty())
        outcome.insert("error", result.value("errorMessage", result.value("error")));
    return outcome;
}
}

QVariantMap ActionManager::invokeTrackedAction(const QString& actionCode,
                                               const QVariantMap& params,
                                               const QVariantMap& metadata,
                                               const std::shared_ptr<ActionContext>& completionOwner,
                                               CompletionDisposition ownerDisposition) {
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_pendingInvocations[id].completionOwner = completionOwner;
    m_pendingInvocations[id].ownerDisposition = ownerDisposition;
    auto invocationMetadata = completionOwner ? completionOwner->getInvocationMetadata() : QVariantMap{};
    for (auto it = metadata.cbegin(); it != metadata.cend(); ++it)
        invocationMetadata.insert(it.key(), it.value());
    invocationMetadata.insert("invocationId", id);
    QVariantMap receipt;
    triggerActionInternal(actionCode, params, false, id, invocationMetadata, &receipt);
    if (!receipt.value("pending").toBool()) m_pendingInvocations.remove(id);
    return receipt;
}

bool ActionManager::triggerAction(const QString& actionCode, const QVariantMap& params) {
    return triggerActionInternal(actionCode, params, false);
}

bool ActionManager::triggerActionInternal(const QString& actionCode,
                                          const QVariantMap& params,
                                          bool isAIInvoke,
                                          const QString& invocationId,
                                          const QVariantMap& invocationMetadata,
                                          QVariantMap* receipt) {
    const QString id = invocationId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : invocationId;
    if (!checkAdmission(actionCode, isAIInvoke, receipt, invocationMetadata)) {
        m_lastActionOutcome.insert("invocationId", id);
        if (receipt) *receipt = m_lastActionOutcome;
        return false;
    }
    const auto seq = ++m_lastActionOutcomeSeq;
    const auto handler = m_acceptingActions ? ActionHandlerRegistry::instance().getOrCreateHandler(actionCode) : HandlerPtr{};
    const auto type = handler ? handler->getHandlerType() : HandlerType::Exclusive;
    const auto reject = [&](ActionErrorCode code, const QString& message) {
        auto outcome = nativeOutcome(buildActionOutcome(seq, actionCode, false, false,
            message, {}, isAIInvoke, type, false, code));
        outcome.insert("invocationId", id);
        outcome.insert("metadata", invocationMetadata);
        outcome.insert("async", false);
        if (receipt) *receipt = outcome;
        m_lastActionOutcome = outcome;
        return false;
    };
    if (!m_acceptingActions)
        return reject(ActionErrorCode::SystemUnavailable, "ActionManager is shutting down");
    if (!handler)
        return reject(ActionErrorCode::InvalidParams, "No handler registered for action");
    if (!handler->supportsEnvironment(m_currentEnvironment))
        return reject(ActionErrorCode::SystemUnavailable,
            QStringLiteral("Action is unavailable in environment '%1'").arg(m_currentEnvironment));
    if (isAIInvoke && !handler->getAIDescriptor(actionCode).has_value())
        return reject(ActionErrorCode::InvalidParams, "Action is not available for AI invocation");
    if (m_pendingInvocations.value(id).context)
        return reject(ActionErrorCode::InvalidParams, "Invocation ID is already in use");
    if (m_exitingHandlers.contains(handler.get()))
        return reject(ActionErrorCode::SystemUnavailable, "Handler is exiting");
    for (const auto& pending : m_pendingInvocations) {
        if (pending.handler == handler && pending.context &&
            (!pending.context->invocationFinished() || pending.entering ||
             (pending.context->completionDisposition() == CompletionDisposition::Exit &&
              hasActivation(handler) && pending.generation == m_handlerGenerations.value(handler.get()))) &&
            !handler->acceptsWhilePending(actionCode))
            return reject(ActionErrorCode::SystemUnavailable, "Handler is waiting for completion");
    }
    const auto activeHandler = m_activeHandler;
    if (activeHandler && !activeHandler->prepareForAction(actionCode, type))
        return reject(ActionErrorCode::ContractValidation, "The current edit could not be saved");
    if (type == HandlerType::Exclusive) {
        if (m_suspendedHandler)
            return reject(ActionErrorCode::SystemUnavailable, "A handler is suspended");
        if (m_activeHandler && !(m_activeHandler == handler && handler->reuseActivation(actionCode))) {
            if (!m_retainedHandlers.contains(m_activeHandler.get()))
                return reject(ActionErrorCode::SystemUnavailable, "Another handler is active");
            exitHandler(m_activeHandler);
        }
    }

    connect(handler.get(), &IActionHandlerBase::requestBackgroundExecution,
            this, &ActionManager::onHandlerRequestBackground, Qt::UniqueConnection);
    connect(handler.get(), &IActionHandlerBase::requestResume,
            this, &ActionManager::onHandlerRequestResume, Qt::UniqueConnection);
    connect(handler.get(), &IActionHandlerBase::requestExit,
            this, &ActionManager::onHandlerRequestExit, Qt::UniqueConnection);
    connect(handler.get(), &IActionHandlerBase::invocationCompleted,
            this, &ActionManager::onHandlerInvocationCompleted,
            static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
    connect(handler.get(), &IActionHandlerBase::invocationStateReported,
            this, &ActionManager::onHandlerInvocationCompleted,
            static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));

    auto& pending = m_pendingInvocations[id];
    const auto context = std::make_shared<ActionContext>(m_actionEventFactory && !pending.completionOwner
        ? m_actionEventFactory(actionCode) : ActionContext::EventReporter{});
    context->setActionCode(actionCode);
    context->setParams(params);
    context->setInvocationId(id);
    context->setInvocationMetadata(invocationMetadata);
    pending.handler = handler;
    pending.context = context;
    const bool alreadyActivated = hasActivation(handler);
    if (!alreadyActivated) ++m_handlerGenerations[handler.get()];
    pending.generation = m_handlerGenerations.value(handler.get());
    pending.data = buildActionOutcome(seq, actionCode, true, true, {}, {}, isAIInvoke, type);
    pending.data.insert("invocationId", id);
    pending.data.insert("metadata", invocationMetadata);
    pending.entering = true;

    if (!alreadyActivated) {
        if (type == HandlerType::Exclusive) m_activeHandler = handler;
        else if (type == HandlerType::Middleware) m_middlewareHandlers.push_back(handler);
        else m_backgroundHandlers.push_back(handler);
    }
    ActionState state;
    try {
        emit actionTriggered(actionCode);
        state = isAIInvoke ? handler->onEnterForAI(context) : handler->onEnter(context);
    } catch (const std::exception& error) {
        context->setError(ActionErrorCode::Internal, QString::fromUtf8(error.what()));
        state = ActionState::FinishedAndExit;
    }
    m_pendingInvocations[id].entering = false;
    QVariantMap outcome;
    if (state == ActionState::Pending && context->invocationFinished()) {
        outcome = finishInvocation(id, context->completionDisposition(), false);
    } else if (state == ActionState::Pending) {
        m_retainedHandlers.erase(handler.get());
        if (context->invocationState().isEmpty()) context->setInvocationPending("running");
        outcome = m_pendingInvocations.value(id).data;
        outcome.insert("status", context->invocationState());
        outcome.insert("pending", true);
        outcome.insert("async", true);
        outcome.insert("result", context->getResult());
        outcome.insert("error", context->getError());
        if (context->hasError()) {
            const auto errorMeta = actionErrorMeta(context->getErrorCode());
            outcome.insert("success", false);
            outcome.insert("error_code", QString::fromLatin1(errorMeta.code));
            outcome.insert("error_category", QString::fromLatin1(errorMeta.category));
        }
        m_lastActionOutcome = outcome;
    } else {
        outcome = finishInvocation(id, state == ActionState::FinishedAndExit
            ? CompletionDisposition::Exit : CompletionDisposition::KeepActive, false);
    }
    if (receipt) *receipt = outcome;
    m_lastActionOutcome = outcome;
    return outcome.value("success").toBool();
}

QVariantList ActionManager::listActionsForAI() {
    if (!checkAdmission(QStringLiteral("@capabilities"), true)) return {};

    QVariantList list;
    auto actions = ActionHandlerRegistry::instance().getRegisteredActions();
    std::sort(actions.begin(), actions.end());

    for (const auto& actionCode : actions) {
        auto handler = ActionHandlerRegistry::instance().getOrCreateHandler(actionCode);
        if (!handler) {
            continue;
        }

        auto itemOpt = handler->getAIDescriptor(actionCode);
        if (!itemOpt) {
            continue;
        }
        QVariantMap item = *itemOpt;

        if (!exposeInCapabilityIndex(item) || !allowAIInvoke(item)) {
            continue;
        }
        if (!item.contains("actionCode")) {
            item.insert("actionCode", actionCode);
        }
        if (!item.contains("title")) {
            item.insert("title", actionCode);
        }
        if (!item.contains("description")) {
            item.insert("description", "No AI descriptor provided");
        }
        item.insert("handlerClass", handler->metaObject()->className());
        item.insert("handlerType", static_cast<int>(handler->getHandlerType()));
        item.insert("availableForAI", true);
        list.push_back(item);
    }

    return list;
}

QVariantList ActionManager::listActionSummariesForAI() {
    if (!checkAdmission(QStringLiteral("@capabilities"), true)) return {};

    QVariantList list;
    auto actions = ActionHandlerRegistry::instance().getRegisteredActions();
    std::sort(actions.begin(), actions.end());

    for (const auto& actionCode : actions) {
        auto handler = ActionHandlerRegistry::instance().getOrCreateHandler(actionCode);
        if (!handler) {
            continue;
        }

        auto itemOpt = handler->getAIDescriptor(actionCode);
        if (!itemOpt) {
            continue;
        }
        QVariantMap item = *itemOpt;

        if (!exposeInCapabilityIndex(item) || !allowAIInvoke(item)) {
            continue;
        }
        // Keep concise, discriminative metadata for model-side action selection.
        QVariantMap summary;
        summary.insert("actionCode", item.value("actionCode", actionCode));
        summary.insert("title", item.value("title", actionCode));
        summary.insert("description", item.value("description", ""));
        summary.insert("tags", item.value("tags", QVariantList{}));
        summary.insert("sideEffectLevel", item.value("sideEffectLevel", "write"));
        list.push_back(summary);
    }
    return list;
}

QVariantMap ActionManager::describeActionForAI(const QString& actionCode) {
    if (!checkAdmission(actionCode, true)) return m_lastActionOutcome;

    QVariantMap info;
    info.insert("actionCode", actionCode);

    auto handler = ActionHandlerRegistry::instance().getOrCreateHandler(actionCode);
    if (!handler) {
        info.insert("found", false);
        info.insert("availableForAI", false);
        info.insert("message", "Action not registered");
        return info;
    }

    info.insert("found", true);
    auto descriptorOpt = handler->getAIDescriptor(actionCode);
    info.insert("availableForAI", descriptorOpt.has_value());
    info.insert("handlerClass", handler->metaObject()->className());
    info.insert("handlerType", static_cast<int>(handler->getHandlerType()));

    if (descriptorOpt) {
        QVariantMap descriptor = *descriptorOpt;
        info.insert("descriptor", descriptor);
        info.insert("exposedInCapabilityIndex", exposeInCapabilityIndex(descriptor));
        info.insert("allowAIInvoke", allowAIInvoke(descriptor));
    }

    return info;
}

bool ActionManager::triggerActionByAI(const QString& actionCode,
                                      const QVariantMap& params,
                                      const QVariantMap& meta) {
    if (!checkAdmission(actionCode, true, nullptr, meta)) return false;

    const qulonglong invokeSeq = ++m_lastActionOutcomeSeq;
    auto handler = ActionHandlerRegistry::instance().getOrCreateHandler(actionCode);
    if (!handler) {
        LOG_WARN("No handler registered for AI action: {}", actionCode.toStdString());
        m_lastActionOutcome = buildActionOutcome(invokeSeq,
                                                 actionCode,
                                                 false,
                                                 false,
                                                 "No handler registered for AI action",
                                                 {},
                                                 true,
                                                 HandlerType::Exclusive,
                                                 false,
                                                 ActionErrorCode::InvalidParams);
        return false;
    }
    auto descriptorOpt = handler->getAIDescriptor(actionCode);
    if (!descriptorOpt) {
        LOG_WARN("AI action '{}' rejected: handler is not AI-available", actionCode.toStdString());
        m_lastActionOutcome = buildActionOutcome(invokeSeq,
                                                 actionCode,
                                                 false,
                                                 false,
                                                 "Handler is not AI-available",
                                                 {},
                                                 true,
                                                 handler->getHandlerType(), false, ActionErrorCode::InvalidParams);
        return false;
    }

    QVariantMap descriptor = *descriptorOpt;
    if (!allowAIInvoke(descriptor)) {
        LOG_WARN("AI action '{}' rejected: descriptor allowAIInvoke=false", actionCode.toStdString());
        m_lastActionOutcome = buildActionOutcome(invokeSeq,
                                                 actionCode,
                                                 false,
                                                 false,
                                                 "Action not allowed for AI invocation",
                                                 {},
                                                 true,
                                                 handler->getHandlerType(), false, ActionErrorCode::InvalidParams);
        return false;
    }

    QString validationError;
    if (!validateWithContract(actionCode, params, descriptor, validationError)) {
        LOG_WARN("AI action '{}' rejected by contract validation: {}",
                 actionCode.toStdString(),
                 validationError.toStdString());
        m_lastActionOutcome = buildActionOutcome(invokeSeq,
                                                 actionCode,
                                                 false,
                                                 false,
                                                 validationError,
                                                 {},
                                                 true,
                                                 handler->getHandlerType(), false, ActionErrorCode::ContractValidation);
        return false;
    }

    const QString invocationId = meta.value("invocationId").toString().trimmed();
    const ScopedTransactionContextMetadata txScope(actionCode, meta);
    const bool accepted = triggerActionInternal(actionCode, params, true, invocationId, meta);

    QVariantMap outcome = m_lastActionOutcome;
    if (outcome.value("actionCode").toString() != actionCode) {
        outcome = buildActionOutcome(invokeSeq,
                                     actionCode,
                                     accepted,
                                     accepted,
                                     accepted ? QString() : QString("Action rejected"),
                                     {},
                                     true,
                                     handler->getHandlerType(),
                                     false,
                                     accepted ? ActionErrorCode::None : ActionErrorCode::Internal);
    }
    outcome.insert("contractValidated", true);
    m_lastActionOutcome = outcome;

    const bool success = outcome.value("success", accepted).toBool();
    return accepted && success;
}

QVariantMap ActionManager::invokeActionByAI(const QString& actionCode,
                                            const QVariantMap& params,
                                            const QVariantMap& meta) {
    QVariantMap invocationMeta = meta;
    invocationMeta.insert("invocationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    triggerActionByAI(actionCode, params, invocationMeta);
    auto receipt = m_lastActionOutcome;
    if (!receipt.contains("status")) receipt = nativeOutcome(receipt);
    if (!receipt.contains("invocationId")) receipt.insert("invocationId", invocationMeta.value("invocationId"));
    receipt.insert("async", receipt.value("pending").toBool());
    return receipt;
}

QVariantMap ActionManager::finishInvocation(const QString& id, CompletionDisposition disposition, bool async) {
    const auto pending = m_pendingInvocations.value(id);
    if (!pending.context) return {};
    const auto context = pending.context;
    context->finishInvocation(disposition);
    auto outcome = pending.data;
    const auto errorMeta = actionErrorMeta(context->getErrorCode());
    outcome.insert("success", !context->hasError());
    outcome.insert("error", context->getError());
    outcome.insert("error_code", QString::fromLatin1(errorMeta.code));
    outcome.insert("error_category", QString::fromLatin1(errorMeta.category));
    outcome.insert("result", context->getResult());
    outcome.insert("pending", false);
    outcome.insert("async", async);
    outcome = nativeOutcome(outcome);
    if (m_handlerGenerations.value(pending.handler.get()) == pending.generation) {
        if (disposition == CompletionDisposition::Exit) exitHandler(pending.handler);
        else if (hasActivation(pending.handler)) m_retainedHandlers.insert(pending.handler.get());
    }
    outcome.insert("released", !hasActivation(pending.handler) ||
        m_handlerGenerations.value(pending.handler.get()) != pending.generation);
    m_pendingInvocations.remove(id);
    context->reportCompletion(outcome.value("success").toBool(), outcome.value("status") == "cancelled");

    m_lastActionOutcome = outcome;
    emit invocationStateChanged(id, outcome);
    emit actionCompleted(context->getActionCode(), outcome.value("success").toBool());
    // The synchronous caller already has its terminal receipt.
    if (async) emit invocationCompleted(id, outcome);
    // A delegated asynchronous child owns the business outcome of its parent.
    // The parent has its own invocation identity and Journal reporter.
    if (async && pending.completionOwner) {
        const auto owner = pending.completionOwner;
        if (m_pendingInvocations.contains(owner->getInvocationId())) {
            auto result = owner->getResult().toMap();
            result.insert("importOutcome", outcome);
            result.insert("success", outcome.value("success").toBool() && !owner->hasError());
            result.insert("cancelled", outcome.value("status") == "cancelled");
            owner->setResult(result);
            if (context->hasError()) owner->setError(context->getErrorCode(), context->getError());
            if (m_pendingInvocations.value(owner->getInvocationId()).entering)
                owner->finishInvocation(pending.ownerDisposition);
            else finishInvocation(owner->getInvocationId(), pending.ownerDisposition, true);
        }
    }
    resumeSuspendedHandler();
    return outcome;
}

void ActionManager::onHandlerInvocationCompleted(const QString& invocationId,
                                                 const QVariantMap& handlerOutcome) {
    const auto pending = m_pendingInvocations.value(invocationId);
    if (!pending.context || sender() != pending.handler.get()) return;
    if (handlerOutcome.value("pending").toBool()) {
        if (pending.context->invocationFinished()) return;
        auto state = pending.data;
        for (auto it = handlerOutcome.cbegin(); it != handlerOutcome.cend(); ++it)
            state.insert(it.key(), it.value());
        emit invocationStateChanged(invocationId, state);
        if (pending.completionOwner) {
            const auto ownerId = pending.completionOwner->getInvocationId();
            const auto parent = m_pendingInvocations.value(ownerId);
            if (parent.context && !parent.context->invocationFinished()) {
                parent.context->setInvocationPending(state.value("status").toString());
                auto parentState = parent.data;
                parentState.insert("status", state.value("status"));
                parentState.insert("pending", true);
                emit invocationStateChanged(ownerId, parentState);
            }
        }
        return;
    }
    if (!pending.entering)
        finishInvocation(invocationId, pending.context->completionDisposition(), true);
}

QVariantMap ActionManager::triggerActionSequenceByAI(const QVariantList& steps,
                                                     const QVariantMap& meta) {
    if (!checkAdmission(QStringLiteral("@sequence"), true, nullptr, meta)) return m_lastActionOutcome;

    QVariantMap result;
    result.insert("success", false);
    result.insert("totalSteps", steps.size());
    result.insert("executedSteps", 0);
    QVariantList stepResults;
    result.insert("stepResults", stepResults);

    if (steps.isEmpty()) {
        result.insert("success", true);
        result.insert("message", "No steps to execute");
        return result;
    }

    for (int i = 0; i < steps.size(); ++i) {
        const QVariant stepValue = steps.at(i);
        if (!stepValue.canConvert<QVariantMap>()) {
            result.insert("error", "Invalid step type (expect object)");
            result.insert("failedStepIndex", i);
            return result;
        }

        const QVariantMap step = stepValue.toMap();
        const QString actionCode = step.value("actionCode").toString().trimmed();
        if (actionCode.isEmpty()) {
            result.insert("error", "Missing actionCode");
            result.insert("failedStepIndex", i);
            return result;
        }

        const QVariantMap params = step.value("params").toMap();
        QVariantMap stepMeta = meta;
        const QVariantMap stepMetaOverride = step.value("meta").toMap();
        for (auto it = stepMetaOverride.begin(); it != stepMetaOverride.end(); ++it) {
            stepMeta.insert(it.key(), it.value());
        }

        QVariantMap stepReceipt = invokeActionByAI(actionCode, params, stepMeta);
        if (stepReceipt.value("pending").toBool()) {
            const auto id = stepReceipt.value("invocationId").toString();
            QEventLoop completionLoop;
            const auto connection = connect(this, &ActionManager::invocationCompleted, &completionLoop,
                [&](const QString& completedId, const QVariantMap& outcome) {
                    if (completedId != id) return;
                    stepReceipt = outcome;
                    completionLoop.quit();
                });
            completionLoop.exec();
            disconnect(connection);
        }
        const bool ok = stepReceipt.value("success").toBool() && !stepReceipt.value("pending").toBool();
        if (stepReceipt.value("actionCode").toString() != actionCode) {
            stepReceipt.insert("actionCode", actionCode);
            stepReceipt.insert("success", ok);
        }
        stepReceipt.insert("stepIndex", i);
        stepReceipt.insert("requestedParams", params);
        stepResults.push_back(stepReceipt);
        result.insert("stepResults", stepResults);

        if (!ok) {
            QString error = stepReceipt.value("error").toString().trimmed();
            if (error.isEmpty()) {
                error = "Step execution failed";
            }
            result.insert("error", error);
            result.insert("failedStepIndex", i);
            result.insert("failedActionCode", actionCode);
            result.insert("executedSteps", i);
            return result;
        }

        result.insert("executedSteps", i + 1);
    }

    result.insert("success", true);
    return result;
}

bool ActionManager::hasActivation(const HandlerPtr& handler) const {
    return handler && (m_activeHandler == handler || m_suspendedHandler == handler ||
        std::find(m_middlewareHandlers.begin(), m_middlewareHandlers.end(), handler) != m_middlewareHandlers.end() ||
        std::find(m_backgroundHandlers.begin(), m_backgroundHandlers.end(), handler) != m_backgroundHandlers.end());
}

void ActionManager::exitHandler(const HandlerPtr& handlerRef) {
    const auto handler = handlerRef;
    if (!hasActivation(handler) || !m_exitingHandlers.insert(handler.get()).second) return;
    handler->onExit();
    if (m_activeHandler == handler) m_activeHandler.reset();
    if (m_suspendedHandler == handler) {
        m_suspendedHandler.reset();
        m_resumeRequested = false;
    }
    std::erase(m_middlewareHandlers, handler);
    std::erase(m_backgroundHandlers, handler);
    m_retainedHandlers.erase(handler.get());
    m_environmentSuspendedHandlers.erase(handler.get());
    m_exitingHandlers.erase(handler.get());
    // An explicit exit cancels pending work unless the handler already reported
    // its terminal business result during cleanup.
    const auto ids = m_pendingInvocations.keys();
    for (const auto& id : ids) {
        const auto pending = m_pendingInvocations.value(id);
        if (pending.handler != handler || !pending.context || pending.context->invocationFinished()) continue;
        // A delegated child reports its actual terminal outcome even if its
        // parent's input activation ends first.
        const bool delegated = std::any_of(m_pendingInvocations.cbegin(), m_pendingInvocations.cend(),
            [&](const PendingInvocation& child) { return child.completionOwner == pending.context; });
        if (delegated) continue;
        auto result = pending.context->getResult().toMap();
        result.insert("cancelled", true);
        pending.context->setResult(result);
        if (pending.entering) pending.context->finishInvocation(CompletionDisposition::Exit);
        else finishInvocation(id, CompletionDisposition::Exit, true);
    }
}

bool ActionManager::canRunHandler(const HandlerPtr& handler) const {
    return hasActivation(handler) && handler->isActive() &&
           handler->supportsEnvironment(m_currentEnvironment);
}

void ActionManager::setEnvironment(const QString& environment) {
    const QString target = environment.trimmed();
    if (target.isEmpty()) {
        LOG_WARN("ActionManager: ignoring empty environment");
        return;
    }
    if (target == m_currentEnvironment) {
        return;
    }

    std::vector<HandlerPtr> knownHandlers;
    std::unordered_set<IActionHandlerBase*> knownPointers;
    const auto appendUnique = [&knownHandlers, &knownPointers](const HandlerPtr& handler) {
        if (handler && knownPointers.insert(handler.get()).second) {
            knownHandlers.push_back(handler);
        }
    };

    appendUnique(m_activeHandler);
    appendUnique(m_suspendedHandler);
    for (const auto& handler : m_middlewareHandlers) {
        appendUnique(handler);
    }
    for (const auto& handler : m_backgroundHandlers) {
        appendUnique(handler);
    }

    for (auto it = m_environmentSuspendedHandlers.begin();
         it != m_environmentSuspendedHandlers.end();) {
        if (knownPointers.find(*it) == knownPointers.end()) {
            it = m_environmentSuspendedHandlers.erase(it);
        } else {
            ++it;
        }
    }

    const QString previous = m_currentEnvironment;
    m_currentEnvironment = target;
    for (const auto& handler : knownHandlers) {
        const bool supported = handler->supportsEnvironment(target);
        const bool suspendedByEnvironment =
            m_environmentSuspendedHandlers.find(handler.get()) !=
            m_environmentSuspendedHandlers.end();

        if (!supported && hasActivation(handler) && !suspendedByEnvironment && handler != m_suspendedHandler) {
            handler->onSuspend();
            if (hasActivation(handler)) m_environmentSuspendedHandlers.insert(handler.get());
        } else if (supported && suspendedByEnvironment) {
            m_environmentSuspendedHandlers.erase(handler.get());
            handler->onResume();
        }
    }

    LOG_INFO("ActionManager: environment changed from '{}' to '{}'",
             previous.toStdString(), target.toStdString());
}

bool ActionManager::onMousePressEvent(QMouseEvent* event) {
    return onMousePressEvent(MouseInputEvent{0, event});
}

bool ActionManager::onMousePressEvent(const MouseInputEvent& input) {
    QMouseEvent* event = input.event;
    if (!event) {
        return false;
    }
    if (!m_acceptingActions) {
        return false;  // 关闭时不处理事件
    }

    LOG_DEBUG("🖱️ ActionManager::onMousePressEvent called at ({}, {}) button={}",
             event->pos().x(), event->pos().y(), (int)event->button());

    // 先让活跃Handler处理
    const auto active = m_activeHandler;
    if (canRunHandler(active) && active->onMousePressEvent(input)) {
        LOG_DEBUG("Active handler {} handled mouse press", active->metaObject()->className());
        return true;
    }

    // 然后是中间层
    for (const auto& handler : std::vector<HandlerPtr>(m_middlewareHandlers)) {
        if (canRunHandler(handler) && handler->onMousePressEvent(input)) {
            return true;
        }
    }

    // 最后是后台层
    LOG_DEBUG("🖱️ ActionManager: Checking {} background handlers", m_backgroundHandlers.size());
    for (const auto& handler : std::vector<HandlerPtr>(m_backgroundHandlers)) {
        LOG_DEBUG("🖱️ ActionManager: Trying background handler {}", handler->metaObject()->className());
        if (canRunHandler(handler) && handler->onMousePressEvent(input)) {
            LOG_DEBUG("🖱️ Background handler {} handled mouse press",
                      handler->metaObject()->className());
            return true;
        }
    }

    return false;
}

bool ActionManager::onMouseMoveEvent(QMouseEvent* event) {
    return onMouseMoveEvent(MouseInputEvent{0, event});
}

bool ActionManager::onMouseMoveEvent(const MouseInputEvent& input) {
    QMouseEvent* event = input.event;
    if (!event) {
        return false;
    }
    if (!m_acceptingActions) {
        return false;  // 关闭时不处理事件
    }

    LOG_DEBUG("ActionManager::onMouseMoveEvent - activeHandler={}, pos=({},{})",
              m_activeHandler ? "YES" : "NO", event->pos().x(), event->pos().y());

    if (canRunHandler(m_activeHandler)) {
        LOG_DEBUG("Calling activeHandler->onMouseMoveEvent");
        if (m_activeHandler->onMouseMoveEvent(input)) {
            return true;
        }
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_middlewareHandlers)) {
        if (canRunHandler(handler) && handler->onMouseMoveEvent(input)) {
            return true;
        }
    }

    // 特殊处理：对于鼠标移动事件，让所有背景处理器都有机会处理
    // 这样可以确保 hover 功能在相机操作时仍然工作
    bool handled = false;
    for (const auto& handler : std::vector<HandlerPtr>(m_backgroundHandlers)) {
        if (canRunHandler(handler) && handler->onMouseMoveEvent(input)) {
            handled = true;
            // 不要立即返回，继续让其他背景处理器处理
        }
    }

    return handled;
}

bool ActionManager::onMouseReleaseEvent(QMouseEvent* event) {
    return onMouseReleaseEvent(MouseInputEvent{0, event});
}

bool ActionManager::onMouseReleaseEvent(const MouseInputEvent& input) {
    QMouseEvent* event = input.event;
    if (!event) {
        return false;
    }
    if (!m_acceptingActions) {
        return false;  // 关闭时不处理事件
    }

    if (canRunHandler(m_activeHandler) && m_activeHandler->onMouseReleaseEvent(input)) {
        return true;
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_middlewareHandlers)) {
        if (canRunHandler(handler) && handler->onMouseReleaseEvent(input)) {
            return true;
        }
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_backgroundHandlers)) {
        if (canRunHandler(handler) && handler->onMouseReleaseEvent(input)) {
            return true;
        }
    }

    return false;
}

bool ActionManager::onKeyPressEvent(QKeyEvent* event) {
    return onKeyPressEvent(KeyInputEvent{0, event});
}

bool ActionManager::onKeyPressEvent(const KeyInputEvent& input) {
    QKeyEvent* event = input.event;
    if (!event) {
        return false;
    }
    if (!m_acceptingActions) {
        return false;
    }

    if (canRunHandler(m_activeHandler) && m_activeHandler->onKeyPressEvent(input)) {
        return true;
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_middlewareHandlers)) {
        if (canRunHandler(handler) && handler->onKeyPressEvent(input)) {
            return true;
        }
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_backgroundHandlers)) {
        if (canRunHandler(handler) && handler->onKeyPressEvent(input)) {
            return true;
        }
    }

    return false;
}

bool ActionManager::onKeyReleaseEvent(QKeyEvent* event) {
    return onKeyReleaseEvent(KeyInputEvent{0, event});
}

bool ActionManager::onKeyReleaseEvent(const KeyInputEvent& input) {
    QKeyEvent* event = input.event;
    if (!event) {
        return false;
    }
    if (!m_acceptingActions) {
        return false;
    }

    if (canRunHandler(m_activeHandler) && m_activeHandler->onKeyReleaseEvent(input)) {
        return true;
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_middlewareHandlers)) {
        if (canRunHandler(handler) && handler->onKeyReleaseEvent(input)) {
            return true;
        }
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_backgroundHandlers)) {
        if (canRunHandler(handler) && handler->onKeyReleaseEvent(input)) {
            return true;
        }
    }

    return false;
}

void ActionManager::deactivateActiveHandler() {
    if (m_activeHandler) exitHandler(m_activeHandler);
    resumeSuspendedHandler();
}

void ActionManager::onHandlerRequestExit() {
    auto* requestingHandler = qobject_cast<IActionHandlerBase*>(sender());
    if (!requestingHandler) return;
    if (m_activeHandler.get() == requestingHandler) exitHandler(m_activeHandler);
    else if (m_suspendedHandler.get() == requestingHandler) exitHandler(m_suspendedHandler);
    else {
        const auto middleware = m_middlewareHandlers;
        const auto background = m_backgroundHandlers;
        for (const auto& handler : middleware) if (handler.get() == requestingHandler) exitHandler(handler);
        for (const auto& handler : background) if (handler.get() == requestingHandler) exitHandler(handler);
    }
    resumeSuspendedHandler();
}

bool ActionManager::onWheelEvent(QWheelEvent* event) {
    return onWheelEvent(WheelInputEvent{0, event});
}

bool ActionManager::onWheelEvent(const WheelInputEvent& input) {
    QWheelEvent* event = input.event;
    if (!event) {
        return false;
    }
    if (!m_acceptingActions) {
        return false;  // 关闭时不处理事件
    }

    if (canRunHandler(m_activeHandler) && m_activeHandler->onWheelEvent(input)) {
        return true;
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_middlewareHandlers)) {
        if (canRunHandler(handler) && handler->onWheelEvent(input)) {
            return true;
        }
    }

    for (const auto& handler : std::vector<HandlerPtr>(m_backgroundHandlers)) {
        if (canRunHandler(handler) && handler->onWheelEvent(input)) {
            return true;
        }
    }

    return false;
}

void ActionManager::onHandlerRequestBackground() {
    if (!m_activeHandler || sender() != m_activeHandler.get() || m_suspendedHandler) return;
    m_suspendedHandler = std::exchange(m_activeHandler, {});
    m_suspendedHandler->onSuspend();
}

void ActionManager::onHandlerRequestResume() {
    if (!m_suspendedHandler || sender() != m_suspendedHandler.get()) return;
    m_resumeRequested = true;
    resumeSuspendedHandler();
}

void ActionManager::resumeSuspendedHandler() {
    if (!m_acceptingActions || !m_resumeRequested || !m_suspendedHandler || m_activeHandler) return;
    m_resumeRequested = false;
    m_activeHandler = std::exchange(m_suspendedHandler, {});
    m_activeHandler->onResume();
}

void ActionManager::stopAcceptingActions() {
    // LOG_INFO("ActionManager stopping accepting actions");
    m_acceptingActions = false;
}

REGISTER_BASE_INTERACTION_QML_SINGLETON(ActionManager, "ActionManager")

ActionManager* ActionManager::getInstance()
{
    static auto* instance = new ActionManager();
    return instance;
}
