#pragma once

#include <AutoRegisterDB.hpp>
#include <BaseDocument/BaseDocument.hpp>
#include <DBRelationTypes.hpp>
#include <IDocumentRegistry.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <UndoRedoManager.hpp>

#include <map>
#include <shared_mutex>

// App-facing document facade for typed DBs, window state and QML history.
class DocumentManager : public IDocumentRegistry {
public:
    using ChangeNotification = GeoPlatform::Document::DocumentChange;
    using ChangeListener = GeoPlatform::Document::BaseDocument::ChangeListener;
    using ListenerID = GeoPlatform::Document::BaseDocument::SubscriptionId;
    using OwnershipEdge = GeoPlatform::Document::BaseDocument::OwnershipEdge;
    using DependencyRelationEdge = GeoPlatform::Document::BaseDocument::DependencyRelationEdge;
    using ActiveWindowListener = std::function<void(const DBInstanceID&, const DBInstanceID&)>;

    static DocumentManager* instance();
    ~DocumentManager() override;

    void notifyPropertyChanged(AutoRegisterDB* object, const std::string& fieldName = {}) override;
    void notifyPropertyChangeIsolatingListeners(AutoRegisterDB* object, const std::string& fieldName);
    void flushPendingChanges();

    DBInstanceID registerDBInstance(std::shared_ptr<AutoRegisterDB> instance, trans::TypeID dbType,
                                    bool recordCreation = false) override;
    bool unregisterDBInstance(const DBInstanceID& id) override;
    void unregisterDestroyedInstance(const DBInstanceID& id, const AutoRegisterDB* expected) noexcept override;
    void removeTemporaryInstance(const std::shared_ptr<AutoRegisterDB>& instance) noexcept;
    std::shared_ptr<AutoRegisterDB> getDBInstance(const DBInstanceID& id) const;
    std::vector<std::shared_ptr<AutoRegisterDB>> getDBInstancesByType(trans::TypeID dbType) const;
    std::vector<DBInstanceID> getAllDBInstanceIds(trans::TypeID dbType = {}) const;
    trans::TypeID getDBInstanceType(const DBInstanceID& id) const;

    template <typename T>
    std::shared_ptr<T> getTypedDBInstance(const DBInstanceID& id, trans::TypeID expectedType) const {
        if (!expectedType.isValid()) return nullptr;
        return std::dynamic_pointer_cast<T>(m_document.getObject(id, expectedType));
    }

    template <typename T>
    std::shared_ptr<const T> getConstDB(const DBInstanceID& id) const {
        return std::dynamic_pointer_cast<const T>(m_document.getObject(id));
    }

    template <typename T>
    std::shared_ptr<T> getDB(const DBInstanceID& id) const {
        return std::dynamic_pointer_cast<T>(m_document.getObject(id));
    }

    bool registerOwnershipRelation(trans::TypeID parentType, trans::TypeID childType,
                                   const std::string& relationName, bool many,
                                   DBRelationDeletePolicy deletePolicy = DBRelationDeletePolicy::CascadeDelete,
                                   GeoPlatform::Document::DBOwnershipChangePropagation propagation =
                                       GeoPlatform::Document::DBOwnershipChangePropagation::Disabled);
    bool registerDependencyRule(trans::TypeID sourceType, trans::TypeID targetType,
                                const std::string& relationName, const std::string& ruleName,
                                std::set<std::string> watchedProperties, DBRelationUpdateFunction update,
                                DBRelationAttachFunction attach = {}, DBRelationDetachFunction detach = {});
    bool registerDependencyReference(trans::TypeID targetType, const std::string& fieldName,
                                     trans::TypeID sourceType, const std::string& relationName);
    bool attachOwnedChild(const DBInstanceID& parentId, const DBInstanceID& childId, const std::string& relationName);
    bool detachOwnedChild(const DBInstanceID& childId);
    DBInstanceID getOwner(const DBInstanceID& childId) const;
    std::vector<DBInstanceID> getOwnedChildren(const DBInstanceID& parentId,
                                              const std::string& relationName = {}) const;
    std::vector<OwnershipEdge> getOwnershipEdges() const;
    std::vector<DependencyRelationEdge> getDependencyRelationEdges() const;
    void rebuildRelationsFromReferenceFields();

    void registerHandlerToWindow(std::weak_ptr<void> handler, const DBInstanceID& windowId);
    void unregisterHandlerFromWindow(std::weak_ptr<void> handler);
    bool setActiveWindow(const DBInstanceID& windowId);
    DBInstanceID getActiveWindowId() const;
    bool clearAllGeometry();
    GeoPlatform::Document::BaseDocument* transactionDocumentPort() override { return &m_document; }
    GeoPlatform::Document::BaseDocument& transactionDocument() { return m_document; }

    UndoRedoManager* getUndoRedoManager() const { return m_undoRedoManager; }
    bool undo();
    bool redo();
    bool canUndo() const;
    bool canRedo() const;

    ListenerID addChangeListener(ChangeListener listener);
    void removeChangeListener(ListenerID id);
    ListenerID addActiveWindowListener(ActiveWindowListener listener);
    void removeActiveWindowListener(ListenerID id);

private:
    DocumentManager();
    void scheduleTemporaryCleanup();
    ListenerID m_tempSettledSubscription = 0;
    bool m_tempCleanupQueued = false;
    std::map<DBInstanceID, std::weak_ptr<AutoRegisterDB>> m_pendingTemporaryCleanup;
    void updateActiveWindowAfterRemoval(const ChangeNotification& change);
    void notifyActiveWindowListeners(const DBInstanceID& oldWindowId, const DBInstanceID& newWindowId);

    GeoPlatform::Document::BaseDocument m_document;
    ListenerID m_windowSubscription = 0;
    UndoRedoManager* m_undoRedoManager = nullptr;

    mutable std::shared_mutex m_windowMutex;
    DBInstanceID m_activeWindowId;
    std::map<void*, DBInstanceID> m_handlerToWindow;

    mutable std::shared_mutex m_activeWindowListenerMutex;
    std::map<ListenerID, ActiveWindowListener> m_activeWindowListeners;
    ListenerID m_nextActiveWindowListenerId = 0;
};
