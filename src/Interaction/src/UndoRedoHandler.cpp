#include "UndoRedoHandler.hpp"
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(UndoRedoHandler, "edit.undo", "edit.redo", "edit.clear_history")
#include "ActionHandlerRegistry.hpp"
#include <DocumentManager.hpp>
#include "AIDescriptorHelper.hpp"
#include "Foundation/Log.h"
#include "transdb.h"
#include <QVariantList>

UndoRedoHandler::UndoRedoHandler(QObject* parent)
    : StandardActionHandler(parent) {
}

ActionState UndoRedoHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);

    QString actionCode = context->getActionCode();

    // 根据actionCode执行不同的操作
    if (actionCode == "edit.undo") {
        performUndo();
    } else if (actionCode == "edit.redo") {
        performRedo();
    } else if (actionCode == "edit.clear_history") {
        clearHistory();
    } else {
        LOG_WARN("Unknown undo/redo action: {}", actionCode.toStdString());
    }
    return ActionState::FinishedAndExit;
}

ActionState UndoRedoHandler::onEnterForAI(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);

    const QString actionCode = getActionCode();
    if (actionCode == "edit.undo") {
        performUndo();
    } else if (actionCode == "edit.redo") {
        performRedo();
    } else {
        if (context) {
            context->setError(ActionErrorCode::InvalidParams, 
                QString("AI invoke not supported for action '%1'. Allowed: edit.undo/edit.redo")
                    .arg(actionCode));
        }
        LOG_WARN("UndoRedoHandler AI invoke rejected for action '{}'",
                 actionCode.toStdString());
    }

    return ActionState::FinishedAndExit;
}

const QHash<QString, QVariantMap>& UndoRedoHandler::aiDescriptorTable() const {
    static const QHash<QString, QVariantMap> table = {
        {"edit.undo", makeDescriptor(
            "edit.undo",
            "Undo",
            "Undo the last user-editable operation.",
            "write",
            {},
            {"history", "undo"}
        )},
        {"edit.redo", makeDescriptor(
            "edit.redo",
            "Redo",
            "Redo the latest undone operation.",
            "write",
            {},
            {"history", "redo"}
        )}
    };
    return table;
}

void UndoRedoHandler::performUndo() {
    auto* docManager = DocumentManager::instance();
    if (docManager) {
        if (docManager->canUndo()) {
            const std::string desc = DocumentManager::instance()->transactionDocument().getNextUndoDescription();
            LOG_INFO("UndoRedoHandler::performUndo executing: '{}'", desc);
            const bool applied = docManager->undo();
            m_context->setResult(QVariantMap{{"actionCode", getActionCode()}, {"applied", applied}});
            if (!applied) m_context->setError(ActionErrorCode::ContractValidation, "Could not undo the transaction");
        } else {
            LOG_DEBUG("Nothing to undo");
            m_context->setResult(QVariantMap{{"actionCode", getActionCode()}, {"applied", false}});
        }
    }
}

void UndoRedoHandler::performRedo() {
    auto* docManager = DocumentManager::instance();
    if (docManager) {
        if (docManager->canRedo()) {
            const std::string desc = DocumentManager::instance()->transactionDocument().getNextRedoDescription();
            LOG_INFO("UndoRedoHandler::performRedo executing: '{}'", desc);
            const bool applied = docManager->redo();
            m_context->setResult(QVariantMap{{"actionCode", getActionCode()}, {"applied", applied}});
            if (!applied) m_context->setError(ActionErrorCode::ContractValidation, "Could not redo the transaction");
        } else {
            LOG_DEBUG("Nothing to redo");
            m_context->setResult(QVariantMap{{"actionCode", getActionCode()}, {"applied", false}});
        }
    }
}

void UndoRedoHandler::clearHistory() {
    auto* docManager = DocumentManager::instance();
    if (docManager && docManager->getUndoRedoManager()) {
        const bool applied = docManager->getUndoRedoManager()->clear();
        m_context->setResult(QVariantMap{{"actionCode", getActionCode()}, {"applied", applied}});
        if (!applied) m_context->setError(ActionErrorCode::ContractValidation, "Document history is busy");
    }
}
