#include <DocumentManager.hpp>

#include <AppDBTypes.hpp>
#include <Foundation/Log.h>

#include <cstdio>
#include <mutex>
#include <QCoreApplication>
#include <QMetaObject>
#include <utility>

using GeoPlatform::Document::BaseDocument;

DocumentManager* DocumentManager::instance() {
    static auto* const document = new DocumentManager();
    return document;
}

DocumentManager::DocumentManager() {
    // Subscribe before App observers so they see the new active window when a
    // deletion (including history replay) reaches them.
    m_windowSubscription = m_document.subscribe(
        [this](const ChangeNotification& change) { updateActiveWindowAfterRemoval(change); });
    m_undoRedoManager = new UndoRedoManager(m_document);
    setDocumentRegistry(this);
    m_tempSettledSubscription = m_document.addTransactionSettledListener([this](const auto&) {
        scheduleTemporaryCleanup();
    });
}

DocumentManager::~DocumentManager() {
    if (documentRegistry() == this) setDocumentRegistry(nullptr);
    m_document.removeTransactionSettledListener(m_tempSettledSubscription);
    m_document.unsubscribe(m_windowSubscription);
    delete m_undoRedoManager;
}

void DocumentManager::notifyPropertyChanged(AutoRegisterDB* object, const std::string& fieldName) {
    if (object) m_document.notifyPropertyChanged(object->getDBInstanceID(), *object, fieldName);
}

void DocumentManager::notifyDerivedPropertyChanged(AutoRegisterDB* object, const std::string& fieldName) {
    if (object) m_document.notifyDerivedPropertyChanged(object->getDBInstanceID(), *object, fieldName);
}

void DocumentManager::notifyPropertyChangeIsolatingListeners(AutoRegisterDB* object, const std::string& fieldName) {
    if (object) {
        m_document.notifyPropertyChanged(object->getDBInstanceID(), *object, fieldName,
                                         BaseDocument::ListenerErrors::Isolate);
    }
}

void DocumentManager::flushPendingChanges() {
    m_document.flushPendingChanges();
}

DBInstanceID DocumentManager::registerDBInstance(std::shared_ptr<AutoRegisterDB> instance, trans::TypeID dbType,
                                                  bool recordCreation) {
    if (!instance) return DBInstanceID{};

    const auto id = instance->getDBInstanceID();
    const auto history = recordCreation ? BaseDocument::CreationHistory::Record : BaseDocument::CreationHistory::Skip;
    return m_document.registerObject(id, dbType, std::move(instance), history) ? id : DBInstanceID{};
}

bool DocumentManager::unregisterDBInstance(const DBInstanceID& id) {
    return m_document.removeObject(id);
}

void DocumentManager::unregisterDestroyedInstance(const DBInstanceID& id, const AutoRegisterDB* expected) noexcept {
    try {
        if (getDBInstance(id).get() == expected) unregisterDBInstance(id);
    } catch (...) {
        std::fputs("DocumentManager: object destruction cleanup failed\n", stderr);
    }
}

void DocumentManager::removeTemporaryInstance(const std::shared_ptr<AutoRegisterDB>& instance) noexcept {
    if (!instance || !instance->isTempDB()) return;
    try {
        const auto id = instance->getDBInstanceID();
        if (getDBInstance(id) != instance) return;
        try {
            if (unregisterDBInstance(id)) return;
        } catch (...) {
            std::fputs("DocumentManager: temporary object removal failed\n", stderr);
        }
        if (getDBInstance(id) == instance) m_pendingTemporaryCleanup[id] = instance;
    } catch (...) {
        std::fputs("DocumentManager: could not retain temporary cleanup request\n", stderr);
    }
}

void DocumentManager::scheduleTemporaryCleanup() {
    if (m_pendingTemporaryCleanup.empty() || m_tempCleanupQueued || m_document.transactionState() != GeoPlatform::Document::TransactionState::Idle) return;
    if (auto* application = QCoreApplication::instance()) {
        m_tempCleanupQueued = QMetaObject::invokeMethod(application, [this] {
            m_tempCleanupQueued = false;
            if (m_document.transactionState() != GeoPlatform::Document::TransactionState::Idle) return;
            auto pending = std::exchange(m_pendingTemporaryCleanup, {});
            TransientUpdateGuard transient;
            for (const auto& [id, object] : pending) {
                if (auto instance = object.lock(); getDBInstance(id) == instance) removeTemporaryInstance(instance);
            }
        }, Qt::QueuedConnection);
    }
    if (!m_tempCleanupQueued) std::fputs("DocumentManager: could not schedule temporary cleanup\n", stderr);
}

std::shared_ptr<AutoRegisterDB> DocumentManager::getDBInstance(const DBInstanceID& id) const {
    return getDB<AutoRegisterDB>(id);
}

std::vector<std::shared_ptr<AutoRegisterDB>> DocumentManager::getDBInstancesByType(trans::TypeID dbType) const {
    const auto objects = m_document.getObjects(dbType);
    std::vector<std::shared_ptr<AutoRegisterDB>> result;
    result.reserve(objects.size());
    for (const auto& object : objects) {
        result.emplace_back(std::static_pointer_cast<AutoRegisterDB>(object));
    }
    return result;
}

std::vector<DBInstanceID> DocumentManager::getAllDBInstanceIds(trans::TypeID dbType) const {
    return m_document.objectIds(dbType);
}

trans::TypeID DocumentManager::getDBInstanceType(const DBInstanceID& id) const {
    return m_document.objectType(id);
}

bool DocumentManager::registerOwnershipRelation(trans::TypeID parentType, trans::TypeID childType,
                                                const std::string& relationName, bool many,
                                                DBRelationDeletePolicy deletePolicy) {
    return m_document.registerOwnershipRule(parentType, childType, relationName, many, deletePolicy);
}

bool DocumentManager::registerDependencyRule(trans::TypeID sourceType, trans::TypeID targetType,
                                             const std::string& relationName, const std::string& ruleName,
                                             std::set<std::string> watchedProperties, DBRelationUpdateFunction update,
                                             DBRelationAttachFunction attach, DBRelationDetachFunction detach) {
    return m_document.registerDependencyRule(sourceType, targetType, relationName, ruleName,
                                             std::move(watchedProperties), std::move(update),
                                             std::move(attach), std::move(detach));
}

bool DocumentManager::registerDependencyReference(trans::TypeID targetType, const std::string& fieldName,
                                                  trans::TypeID sourceType, const std::string& relationName) {
    return m_document.registerDependencyReference(targetType, fieldName, sourceType, relationName);
}

bool DocumentManager::attachOwnedChild(const DBInstanceID& parentId, const DBInstanceID& childId,
                                       const std::string& relationName) {
    return m_document.attachOwnedChild(parentId, childId, relationName);
}

bool DocumentManager::detachOwnedChild(const DBInstanceID& childId) {
    return m_document.detachOwnedChild(childId);
}

DBInstanceID DocumentManager::getOwner(const DBInstanceID& childId) const {
    return m_document.getOwner(childId);
}

std::vector<DBInstanceID> DocumentManager::getOwnedChildren(const DBInstanceID& parentId,
                                                           const std::string& relationName) const {
    return m_document.getOwnedChildren(parentId, relationName);
}

std::vector<DocumentManager::OwnershipEdge> DocumentManager::getOwnershipEdges() const {
    return m_document.getOwnershipEdges();
}

std::vector<DocumentManager::DependencyRelationEdge> DocumentManager::getDependencyRelationEdges() const {
    return m_document.getDependencyRelationEdges();
}

void DocumentManager::rebuildRelationsFromReferenceFields() {
    m_document.rebuildRelationsFromReferenceFields();
}

DocumentManager::ListenerID DocumentManager::addChangeListener(ChangeListener listener) {
    return m_document.subscribe(std::move(listener));
}

void DocumentManager::removeChangeListener(ListenerID id) {
    m_document.unsubscribe(id);
}

DocumentManager::ListenerID DocumentManager::addActiveWindowListener(
    ActiveWindowListener listener) {
    if (!listener) {
        return 0;
    }

    std::unique_lock<std::shared_mutex> lock(m_activeWindowListenerMutex);
    const ListenerID id = ++m_nextActiveWindowListenerId;
    m_activeWindowListeners[id] = std::move(listener);
    return id;
}

void DocumentManager::removeActiveWindowListener(ListenerID id) {
    std::unique_lock<std::shared_mutex> lock(m_activeWindowListenerMutex);
    m_activeWindowListeners.erase(id);
}

void DocumentManager::notifyActiveWindowListeners(
    const DBInstanceID& oldWindowId,
    const DBInstanceID& newWindowId) {
    std::vector<ActiveWindowListener> listeners;
    {
        std::shared_lock<std::shared_mutex> lock(m_activeWindowListenerMutex);
        listeners.reserve(m_activeWindowListeners.size());
        for (const auto& [id, listener] : m_activeWindowListeners) {
            (void)id;
            if (listener) {
                listeners.push_back(listener);
            }
        }
    }

    for (const auto& listener : listeners) {
        listener(oldWindowId, newWindowId);
    }
}

void DocumentManager::updateActiveWindowAfterRemoval(const ChangeNotification& change) {
    if (change.changeType != ChangeType::OBJECT_DELETED || change.dbType != AppDBTypes::WINDOW_DB) return;

    DBInstanceID replacement;
    {
        std::unique_lock lock(m_windowMutex);
        if (change.id != m_activeWindowId) return;
        const auto windows = m_document.objectIds(AppDBTypes::WINDOW_DB);
        if (!windows.empty()) replacement = windows.front();
        m_activeWindowId = replacement;
    }
    LOG_INFO("DocumentManager: Active window {} removed, replacement is {}",
             change.id.getValue(), replacement.getValue());
    notifyActiveWindowListeners(change.id, replacement);
}

bool DocumentManager::clearAllGeometry() {
    auto edit = m_document.beginTransaction("Clear All Geometry");
    if (!edit) return false;

    const trans::TypeID geometryTypes[] = {
        AppDBTypes::GLB_DB,
        AppDBTypes::MODEL_OBJECT_DB,
    };
    for (const trans::TypeID type : geometryTypes) {
        const auto ids = getAllDBInstanceIds(type);
        for (const auto& id : ids) {
            if (getDBInstance(id) && !unregisterDBInstance(id)) return false;
        }
    }

    edit->commit();
    return true;
}

bool DocumentManager::undo() {
    return m_undoRedoManager && m_undoRedoManager->undo();
}

bool DocumentManager::redo() {
    return m_undoRedoManager && m_undoRedoManager->redo();
}

bool DocumentManager::canUndo() const {
    return m_undoRedoManager ? m_undoRedoManager->canUndo() : false;
}

bool DocumentManager::canRedo() const {
    return m_undoRedoManager ? m_undoRedoManager->canRedo() : false;
}

bool DocumentManager::setActiveWindow(const DBInstanceID& windowId) {
    DBInstanceID oldActiveId = INVALID_DB_ID;
    {
        std::unique_lock<std::shared_mutex> lock(m_windowMutex);

        // 验证窗口存在
        if (m_document.objectType(windowId) != AppDBTypes::WINDOW_DB) {
            LOG_ERROR("DocumentManager::setActiveWindow - Window ID {} not found", windowId.getValue());
            return false;
        }

        oldActiveId = m_activeWindowId;
        if (oldActiveId == windowId) {
            return true;
        }
        m_activeWindowId = windowId;
    }

    LOG_INFO("DocumentManager: Active window changed from {} to {}",
             oldActiveId.getValue(), windowId.getValue());
    notifyActiveWindowListeners(oldActiveId, windowId);
    return true;
}

DBInstanceID DocumentManager::getActiveWindowId() const {
    std::shared_lock<std::shared_mutex> lock(m_windowMutex);
    return m_activeWindowId;
}

void DocumentManager::registerHandlerToWindow(std::weak_ptr<void> handler, const DBInstanceID& windowId) {
    // 使用弱引用的地址作为唯一标识
    auto handlerPtr = handler.lock();
    if (!handlerPtr) {
        LOG_WARN("DocumentManager::registerHandlerToWindow - Handler has expired");
        return;
    }

    std::unique_lock<std::shared_mutex> lock(m_windowMutex);

    // 验证窗口存在
    if (!m_document.getObject(windowId)) {
        LOG_ERROR("DocumentManager::registerHandlerToWindow - Window ID {} not found", windowId.getValue());
        return;
    }

    void* handlerAddress = handlerPtr.get();
    m_handlerToWindow[handlerAddress] = windowId;

    LOG_DEBUG("DocumentManager: Registered handler {} to window {}",
              handlerAddress, windowId.getValue());
}

void DocumentManager::unregisterHandlerFromWindow(std::weak_ptr<void> handler) {
    auto handlerPtr = handler.lock();
    if (!handlerPtr) {
        // Handler 已经被销毁，这是正常情况
        return;
    }

    std::unique_lock<std::shared_mutex> lock(m_windowMutex);
    void* handlerAddress = handlerPtr.get();

    auto it = m_handlerToWindow.find(handlerAddress);
    if (it != m_handlerToWindow.end()) {
        LOG_DEBUG("DocumentManager: Unregistered handler {} from window {}",
                  handlerAddress, it->second.getValue());
        m_handlerToWindow.erase(it);
    }
}
