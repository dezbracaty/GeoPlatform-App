#include <UndoRedoManager.hpp>
#include "DocumentRegistration.hpp"
#include <TransactionManager.hpp>
#include <DocumentManager.hpp>
#include <QQmlEngine>
#include <QJSEngine>

UndoRedoManager* UndoRedoManager::instance() {
    return DocumentManager::instance()->getUndoRedoManager();
}

UndoRedoManager::UndoRedoManager(GeoPlatform::Document::BaseDocument& document, QObject* parent)
    : QObject(parent), m_document(document) {
    setupConnections();
    updateState();
}

UndoRedoManager::~UndoRedoManager() {
    auto& history = TransactionManager::instance();
    history.onUndoStackChanged = {};
    history.onRedoStackChanged = {};
}

void UndoRedoManager::setupConnections() {
    // 设置TransactionManager的回调
    TransactionManager::instance().onUndoStackChanged = [this]() {
        updateState();
    };

    TransactionManager::instance().onRedoStackChanged = [this]() {
        updateState();
    };
}

void UndoRedoManager::updateState() {
    // 更新可撤销状态
    bool newCanUndo = TransactionManager::instance().canUndo();
    if (m_canUndo != newCanUndo) {
        m_canUndo = newCanUndo;
        emit canUndoChanged(m_canUndo);
    }

    // 更新可重做状态
    bool newCanRedo = TransactionManager::instance().canRedo();
    if (m_canRedo != newCanRedo) {
        m_canRedo = newCanRedo;
        emit canRedoChanged(m_canRedo);
    }

    // 更新撤销描述
    QString newUndoDesc = QString::fromStdString(TransactionManager::instance().getNextUndoDescription());
    if (m_undoDescription != newUndoDesc) {
        m_undoDescription = newUndoDesc;
        emit undoDescriptionChanged(m_undoDescription);
    }

    // 更新重做描述
    QString newRedoDesc = QString::fromStdString(TransactionManager::instance().getNextRedoDescription());
    if (m_redoDescription != newRedoDesc) {
        m_redoDescription = newRedoDesc;
        emit redoDescriptionChanged(m_redoDescription);
    }
}

bool UndoRedoManager::canUndo() const {
    return m_canUndo;
}

bool UndoRedoManager::canRedo() const {
    return m_canRedo;
}

QString UndoRedoManager::undoDescription() const {
    return m_undoDescription;
}

QString UndoRedoManager::redoDescription() const {
    return m_redoDescription;
}

bool UndoRedoManager::undo() {
    if (!TransactionManager::instance().canUndo()) {
        return false;
    }

    QString description = m_undoDescription;

    if (m_document.undo()) {
        emit undoExecuted(description);
        updateState();
        return true;
    }
    return false;
}

bool UndoRedoManager::redo() {
    if (!TransactionManager::instance().canRedo()) {
        return false;
    }

    QString description = m_redoDescription;

    if (m_document.redo()) {
        emit redoExecuted(description);
        updateState();
        return true;
    }
    return false;
}

void UndoRedoManager::clear() {
    TransactionManager::instance().clear();
    updateState();
}

void UndoRedoManager::testConnection() {
    // Test connection function - no longer needed for debugging
}

REGISTER_DOCUMENT_QML_SINGLETON_CUSTOM(
    UndoRedoManager,
    "UndoRedoManager",
    [](QQmlEngine* engine, QJSEngine* scriptEngine) -> QObject* {
        Q_UNUSED(engine)
        Q_UNUSED(scriptEngine)
        return DocumentManager::instance()->getUndoRedoManager();
    })
