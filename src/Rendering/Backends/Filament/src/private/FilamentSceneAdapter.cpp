#include "FilamentSceneAdapter.hpp"

#include "FilamentDBSyncFactory.hpp"
#include "FilamentEnvironmentController.hpp"
#include "FilamentMaterialLibrary.hpp"
#include "IFilamentDBSync.hpp"

#include "Foundation/Log.h"

#include <AutoRegisterDB.hpp>
#include <IDocumentReadView.hpp>

#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/Scene.h>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace GeoPlatform::Rendering {

struct FilamentSceneAdapter::Impl {
    struct UpdateScope {
        DBInstanceID id;
        const IFilamentDBSync* sync{};
        std::weak_ptr<const AutoRegisterDB> object;
        bool accepting{true};
    };
    struct PendingUpdate {
        std::weak_ptr<UpdateScope> scope;
        SyncUpdate update;
    };
    struct UpdateQueue {
        std::mutex mutex;
        std::function<void()> wake;
        std::unordered_map<DBInstanceID::ValueType, std::shared_ptr<UpdateScope>> scopes;
        std::vector<PendingUpdate> pending;

        FilamentDBSyncFactory::PropertyChangeFilter propertyChangeFilter;
        DBInstanceID cameraId;
        bool accepting{true};
        std::vector<DocumentChange> pendingChanges;

        void retireLocked(DBInstanceID id) {
            if (const auto scope = scopes.find(id.getValue()); scope != scopes.end()) {
                scope->second->accepting = false;
                scopes.erase(scope);
            }
        }

        void retire(DBInstanceID id) {
            std::lock_guard lock(mutex);
            retireLocked(id);
        }

        void enqueue(const DocumentChange& change) {
            if (change.changeType == ChangeType::PROPERTY_CHANGED &&
                propertyChangeFilter && !propertyChangeFilter(change)) return;
            std::lock_guard lock(mutex);
            if (!accepting) return;
            enqueueChange(change);
            if (change.changeType == ChangeType::OBJECT_DELETED) retireLocked(change.id);
            if (wake) wake();
        }

        void close() {
            std::lock_guard lock(mutex);
            accepting = false;
            wake = {};
            for (const auto& entry : scopes) entry.second->accepting = false;
            scopes.clear();
            pending.clear();
            pendingChanges.clear();
        }

        void enqueueChange(DocumentChange change) {
            if (change.changeType == ChangeType::OBJECT_DELETED ||
                change.changeType == ChangeType::OBJECT_CREATED) {
                // Lifecycle transitions make every earlier property snapshot for
                // this object obsolete. Synchronization reads the latest Document
                // state when the renderer resumes.
                pendingChanges.erase(
                    std::remove_if(
                        pendingChanges.begin(), pendingChanges.end(),
                        [&change](const DocumentChange& pending) {
                            return pending.id == change.id &&
                                !(change.changeType == ChangeType::OBJECT_CREATED &&
                                  pending.changeType == ChangeType::OBJECT_DELETED);
                        }),
                    pendingChanges.end());
                pendingChanges.push_back(std::move(change));
                return;
            }
            const auto lifecycle = std::find_if(
                pendingChanges.rbegin(), pendingChanges.rend(),
                [&change](const DocumentChange& pending) {
                    return pending.id == change.id &&
                        (pending.changeType == ChangeType::OBJECT_CREATED ||
                         pending.changeType == ChangeType::OBJECT_DELETED);
                });
            if (lifecycle != pendingChanges.rend() &&
                lifecycle->changeType == ChangeType::OBJECT_DELETED) {
                return;
            }
            if (change.id == cameraId &&
                change.changeType == ChangeType::PROPERTY_CHANGED) {
                pendingChanges.erase(
                    std::remove_if(
                        pendingChanges.begin(), pendingChanges.end(),
                        [&change](const DocumentChange& pending) {
                            return pending.id == change.id &&
                                   pending.changeType ==
                                       ChangeType::PROPERTY_CHANGED;
                        }),
                    pendingChanges.end());
                pendingChanges.push_back(std::move(change));
                return;
            }
            const auto sameProperty = std::find_if(
                pendingChanges.begin(), pendingChanges.end(),
                [&change](const DocumentChange& pending) {
                    return pending.changeType == ChangeType::PROPERTY_CHANGED &&
                           pending.id == change.id &&
                           pending.dbType == change.dbType &&
                           pending.propertyName == change.propertyName;
                });
            if (sameProperty != pendingChanges.end()) {
                *sameProperty = std::move(change);
            } else {
                pendingChanges.push_back(std::move(change));
            }
        }
    };
    filament::Engine& engine;
    filament::Scene& scene;
    filament::Camera& camera;
    RendererInstanceContext rendererContext;
    std::shared_ptr<IDocumentReadView> document;
    std::function<void()> frameRequest;
    std::shared_ptr<UpdateQueue> updates = std::make_shared<UpdateQueue>();
    std::unique_ptr<FilamentMaterialLibrary> materialLibrary;
    std::unique_ptr<FilamentEnvironmentController> environmentController;
    FilamentDBSyncFactory& syncFactory = FilamentDBSyncFactory::instance();
    std::unordered_map<DBInstanceID::ValueType, std::unique_ptr<IFilamentDBSync>> syncs;
    IDocumentReadView::SubscriptionId subscription{0};
    mutable std::mutex pickMutex;
    std::uint64_t pickGeneration{1};
    std::unordered_map<std::uint32_t, FilamentSceneAdapter::PickIdentity>
        pickIdentities;
    std::unordered_map<std::uint32_t, std::weak_ptr<UpdateScope>> pickScopes;
    bool shutdownComplete{false};


    Impl(
        filament::Engine& engineRef,
        filament::Scene& sceneRef,
        filament::Camera& cameraRef,
        RendererInstanceContext context,
        std::shared_ptr<IDocumentReadView> documentView,
        std::function<void()> request)
        : engine(engineRef),
          scene(sceneRef),
          camera(cameraRef),
          rendererContext(context),
          document(std::move(documentView)),
          frameRequest(std::move(request)),
          materialLibrary(std::make_unique<FilamentMaterialLibrary>(engine)),
          environmentController(
              std::make_unique<FilamentEnvironmentController>(engine, scene)) {
        updates->wake = frameRequest;
        updates->propertyChangeFilter = syncFactory.propertyChangeFilter();
        updates->cameraId = rendererContext.cameraId;
    }

    IFilamentDBSync* ensureSync(
        DBInstanceID id,
        trans::TypeID type,
        FilamentSceneAdapter& owner) {
        if (!id.isValid() || !document) return nullptr;
        const auto existing = syncs.find(id.getValue());
        if (existing != syncs.end()) return existing->second.get();
        if (!syncFactory.supports(type, rendererContext.role)) return nullptr;
        const auto scope = std::make_shared<UpdateScope>();
        scope->id = id;
        {
            std::lock_guard lock(updates->mutex);
            if (!updates->accepting) return nullptr;
            // Reserve the scope before reading the object so that a DELETE
            // delivered during construction can retire this exact reservation.
            updates->scopes[id.getValue()] = scope;
        }
        const auto db = document->getDB(id);
        auto sync = db ? syncFactory.createDBSync(id, type, rendererContext, db, owner) : nullptr;
        if (!sync || document->getDB(id) != db) {
            updates->retire(id);
            return nullptr;
        }
        auto* result = sync.get();
        {
            std::lock_guard lock(updates->mutex);
            if (!scope->accepting) return nullptr;
            scope->object = db;
            scope->sync = result;
        }
        syncs.emplace(id.getValue(), std::move(sync));
        result->initialize();
        return result;
    }

    void removeSync(DBInstanceID id) {
        updates->retire(id);
        const auto found = syncs.find(id.getValue());
        if (found == syncs.end()) return;
        found->second->shutdown();
        syncs.erase(found);
    }

    void synchronizeDefaultEnvironment(FilamentSceneAdapter& owner) {
        syncFactory.synchronizeEnvironment(owner);
    }

    bool initialize(FilamentSceneAdapter& owner) {
        if (!document) {
            LOG_ERROR("FilamentSceneAdapter: initialization requires Document");
            return false;
        }
        synchronizeDefaultEnvironment(owner);

        subscription = document->subscribe([mailbox = std::weak_ptr(updates)](const DocumentChange& change) {
            if (const auto queue = mailbox.lock()) queue->enqueue(change);
        });

        for (const trans::TypeID type :
             syncFactory.registeredTypes(rendererContext.role)) {
            auto objects = document->getDBs(type);
            std::sort(
                objects.begin(), objects.end(),
                [](const auto& lhs, const auto& rhs) {
                    if (!lhs) return false;
                    if (!rhs) return true;
                    return lhs->getDBInstanceID().getValue() <
                        rhs->getDBInstanceID().getValue();
                });
            for (const auto& object : objects) {
                if (object) {
                    ensureSync(object->getDBInstanceID(), type, owner);
                }
            }
        }
        LOG_INFO(
            "FilamentSceneAdapter: initialized {} per-DB sync(s)",
            syncs.size());
        return true;
    }

    void processChanges(FilamentSceneAdapter& owner) {
        std::vector<DocumentChange> changes;
        {
            std::lock_guard lock(updates->mutex);
            changes.swap(updates->pendingChanges);
        }
        if (changes.empty()) return;

        // Directly rendered DB lifecycle remains adapter infrastructure.
        // Related DB semantics are deliberately left to each DBSync below.
        std::unordered_set<DBInstanceID::ValueType> initializedSyncs;
        for (const auto& change : changes) {
            if (!syncFactory.supports(change.dbType, rendererContext.role)) {
                continue;
            }
            if (change.changeType == ChangeType::OBJECT_DELETED) {
                removeSync(change.id);
            } else {
                const auto rawId = change.id.getValue();
                const bool existed = syncs.contains(rawId);
                if (ensureSync(change.id, change.dbType, owner) && !existed) {
                    initializedSyncs.insert(rawId);
                }
            }
        }

        std::unordered_map<
            DBInstanceID::ValueType, std::vector<DocumentChange>>
            changesBySync;
        for (const auto& change : changes) {
            const auto rawId = change.id.getValue();
            // initialize() consumed the latest complete DB snapshot. Replaying
            // the same queued creation/property facts would rebuild it twice.
            if (initializedSyncs.contains(rawId) || !syncs.contains(rawId)) {
                continue;
            }
            changesBySync[rawId].push_back(change);
        }

        for (auto& [rawId, syncChanges] : changesBySync) {
            const auto syncIt = syncs.find(rawId);
            if (syncIt != syncs.end() && syncIt->second) {
                syncIt->second->applyChanges(syncChanges);
            }
        }
    }

    void processUpdates() {
        std::vector<PendingUpdate> pending;
        {
            std::lock_guard lock(updates->mutex);
            pending.swap(updates->pending);
        }
        for (auto& work : pending) {
            const auto scope = work.scope.lock();
            if (!scope) continue;
            {
                std::lock_guard lock(updates->mutex);
                if (!scope->accepting) continue;
            }
            const auto found = syncs.find(scope->id.getValue());
            const auto object = scope->object.lock();
            if (found != syncs.end() && found->second.get() == scope->sync &&
                object && document->getDB(scope->id) == object) {
                work.update(*found->second);
            }
        }
    }

    void stopAcceptingUpdates() {
        updates->close();
        if (document && subscription != 0) {
            document->unsubscribe(subscription);
            subscription = 0;
        }
    }

    void shutdown() {
        if (shutdownComplete) return;
        shutdownComplete = true;
        stopAcceptingUpdates();
        for (auto& [id, sync] : syncs) {
            (void)id;
            sync->shutdown();
        }
        syncs.clear();
        environmentController->shutdown();
        {
            std::lock_guard lock(pickMutex);
            if (!pickIdentities.empty()) {
                pickIdentities.clear();
                ++pickGeneration;
            }
        }
        document.reset();
        frameRequest = {};
    }
};

FilamentSceneAdapter::FilamentSceneAdapter(
    filament::Engine& engine,
    filament::Scene& scene,
    filament::Camera& camera,
    RendererInstanceContext rendererContext,
    std::shared_ptr<IDocumentReadView> document,
    std::function<void()> requestFrame)
    : m_impl(std::make_unique<Impl>(
          engine, scene, camera, rendererContext,
          std::move(document), std::move(requestFrame))) {
    m_impl->initialize(*this);
}

FilamentSceneAdapter::~FilamentSceneAdapter() {
    if (m_impl) m_impl->shutdown();
}

void FilamentSceneAdapter::stopAcceptingUpdates() {
    m_impl->stopAcceptingUpdates();
}

void FilamentSceneAdapter::synchronize(const QSize& viewportSize) {
    if (!m_impl) return;
    m_impl->processChanges(*this);
    m_impl->processUpdates();
    m_impl->synchronizeDefaultEnvironment(*this);
    // View-dependent presentation must see this frame's camera, regardless of
    // the unordered synchronization registry's iteration order.
    const auto cameraId = m_impl->rendererContext.cameraId;
    const auto camera = cameraId.isValid()
        ? m_impl->syncs.find(cameraId.getValue()) : m_impl->syncs.end();
    if (camera != m_impl->syncs.end()) {
        camera->second->synchronize(viewportSize);
    }
    for (auto it = m_impl->syncs.begin(); it != m_impl->syncs.end(); ++it) {
        if (it != camera) it->second->synchronize(viewportSize);
    }
}

filament::Engine& FilamentSceneAdapter::engine() const noexcept {
    return m_impl->engine;
}

filament::Scene& FilamentSceneAdapter::scene() const noexcept {
    return m_impl->scene;
}

filament::Camera& FilamentSceneAdapter::camera() const noexcept {
    return m_impl->camera;
}

FilamentMaterialLibrary&
FilamentSceneAdapter::materialLibrary() const noexcept {
    return *m_impl->materialLibrary;
}

FilamentEnvironmentController&
FilamentSceneAdapter::environmentController() const noexcept {
    return *m_impl->environmentController;
}

const RendererInstanceContext&
FilamentSceneAdapter::rendererContext() const noexcept {
    return m_impl->rendererContext;
}

const std::shared_ptr<IDocumentReadView>&
FilamentSceneAdapter::document() const noexcept {
    return m_impl->document;
}

void FilamentSceneAdapter::requestFrame() const {
    if (m_impl->frameRequest) m_impl->frameRequest();
}

FilamentSceneAdapter::SyncUpdateSubmitter FilamentSceneAdapter::updateSubmitter(
    IFilamentDBSync& sync) {
    const auto id = sync.objectId();
    const auto found = m_impl->syncs.find(id.getValue());
    if (found == m_impl->syncs.end() || found->second.get() != &sync) return {};
    const auto& queue = m_impl->updates;
    std::lock_guard lock(queue->mutex);
    const auto scope = queue->scopes.find(id.getValue());
    if (scope == queue->scopes.end()) return {};
    return [weakQueue = std::weak_ptr(queue), weakScope = std::weak_ptr(scope->second)](
               SyncUpdate update) {
        const auto queue = weakQueue.lock();
        if (!queue || !update) return false;
        std::lock_guard lock(queue->mutex);
        const auto scope = weakScope.lock();
        if (!scope || !scope->accepting || !queue->wake) return false;
        queue->pending.push_back({scope, std::move(update)});
        queue->wake();
        return true;
    };
}

void FilamentSceneAdapter::bindPickIdentity(
    std::uint32_t entityId,
    DBInstanceID objectId,
    DBInstanceID partId) {
    if (entityId == 0 || !objectId.isValid()) return;
    std::lock_guard lock(m_impl->pickMutex);
    const PickIdentity identity{objectId, partId};
    const auto existing = m_impl->pickIdentities.find(entityId);
    const auto& queue = m_impl->updates;
    std::lock_guard queueLock(queue->mutex);
    const auto scope = queue->scopes.find(objectId.getValue());
    if (scope == queue->scopes.end()) return;
    if (existing != m_impl->pickIdentities.end() && existing->second == identity &&
        m_impl->pickScopes[entityId].lock() == scope->second) return;
    m_impl->pickScopes[entityId] = scope->second;
    m_impl->pickIdentities.insert_or_assign(entityId, identity);
    ++m_impl->pickGeneration;
}

void FilamentSceneAdapter::unbindPickIdentity(std::uint32_t entityId) {
    std::lock_guard lock(m_impl->pickMutex);
    m_impl->pickScopes.erase(entityId);
    if (m_impl->pickIdentities.erase(entityId) != 0) {
        ++m_impl->pickGeneration;
    }
}

void FilamentSceneAdapter::markPickGeometryChanged() {
    std::lock_guard lock(m_impl->pickMutex);
    ++m_impl->pickGeneration;
}

std::shared_ptr<const FilamentSceneAdapter::PickIdentitySnapshot>
FilamentSceneAdapter::pickIdentitySnapshot() const {
    std::lock_guard lock(m_impl->pickMutex);
    auto result = std::make_shared<PickIdentitySnapshot>();
    result->sceneGeneration = m_impl->pickGeneration;
    result->identities = m_impl->pickIdentities;
    const auto mailbox = std::weak_ptr(m_impl->updates);
    for (const auto& [entity, binding] : m_impl->pickScopes) {
        result->validity.emplace(entity, [mailbox, binding](const auto& documentObject) {
            const auto queue = mailbox.lock();
            const auto scope = binding.lock();
            if (!queue || !scope || !documentObject) return false;
            std::lock_guard lock(queue->mutex);
            const auto active = queue->scopes.find(scope->id.getValue());
            return scope->accepting && active != queue->scopes.end() &&
                active->second == scope && scope->object.lock() == documentObject;
        });
    }
    return result;
}

std::uint64_t FilamentSceneAdapter::sceneGeneration() const noexcept {
    std::lock_guard lock(m_impl->pickMutex);
    return m_impl->pickGeneration;
}

} // namespace GeoPlatform::Rendering
