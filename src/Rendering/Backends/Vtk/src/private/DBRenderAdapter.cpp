#include "DBRenderAdapter.hpp"
#include "renderThread.hpp"
#include "PickExecutor.hpp"
#include <SystemTypes.hpp>
#include "Foundation/Log.h"

// DBSync includes (新架构)
#include "IDBSync.hpp"
#include "VtkDBSyncFactory.hpp"
#include <TransDBTypes.hpp>
#include "RenderingContext.hpp"
// 不再需要包含各个具体的DBSync实现类

// VTK includes (仅保留DBRenderAdapter实际需要的)
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkCamera.h>
#include <vtkRendererCollection.h>
#include <chrono>
#include <set>
#include <utility>


DBRenderAdapter::DBRenderAdapter(
    std::shared_ptr<RenderThread> renderThread,
    GeoPlatform::Rendering::RendererInstanceContext rendererContext,
    std::shared_ptr<IDocumentReadView> document,
    QObject* parent)
    : QObject(parent),
      m_renderThread(std::move(renderThread)),
      m_document(std::move(document)),
      m_rendererContext(rendererContext),
      m_viewPolicy(VtkDBSyncFactory::getInstance().viewPolicy()),
      m_initialized(false),
      m_processingUpdates(false) {
    // 不在构造函数中创建定时器，因为可能在非主线程

    // 初始化默认的渲染上下文
    m_renderingContext = std::make_unique<RenderingContext>();

    // LOG_INFO("DBRenderAdapter created");
}

DBRenderAdapter::~DBRenderAdapter() {
    shutdown(false);
}

void DBRenderAdapter::initialize() {
    if (m_initialized) {
        return;
    }

    if (!m_document) {
        LOG_ERROR("Document read view not available");
        return;
    }

    // 注册变化监听器
    m_listenerId = m_document->subscribe(
        [weak = weak_from_this()](const DocumentChange& notification) {
            auto self = weak.lock();
            if (!self) return;
            switch (notification.changeType) {
                case ChangeType::OBJECT_CREATED:
                case ChangeType::OBJECT_DELETED:
                case ChangeType::PROPERTY_CHANGED:
                    // Document callbacks may run on the GUI or a worker thread.
                    // Never touch the renderer-owned DBSync map here; reconcile
                    // every lifecycle event on the RenderThread queue.
                    self->scheduleUpdate(notification);
                    break;
                default:
                    break;
            }
        });

    m_initialized = true;
    // LOG_INFO("DBRenderAdapter initialized with listener ID: {}", m_listenerId);

    // 检查是否有已经存在的DB实例需要创建DBSync（可能在DBRenderAdapter初始化之前创建）
    // 统一架构：只使用VtkDBSyncFactory
    auto registeredTypes =
        VtkDBSyncFactory::getInstance().getRegisteredTypes(m_rendererContext.role);

    LOG_DEBUG("Scanning for existing DB instances - Found {} registered DBSync types", registeredTypes.size());

    for (const trans::TypeID typeId : registeredTypes) {
        // 获取该类型的所有DB实例
        auto existingInstances = m_document->getDBs(typeId);

        for (const auto& dbInstance : existingInstances) {
            if (dbInstance) {
                DBInstanceID instanceId = dbInstance->getDBInstanceID();

                if (!acceptsDBInstance(typeId, dbInstance)) {
                    continue;
                }

                // 如果还没有处理过这个实例，创建ContextualDBSync
                if (!m_dbSyncs.contains(instanceId)) {
                    // 统一架构：只使用VtkDBSyncFactory
                    auto contextualSync = VtkDBSyncFactory::getInstance().createDBSync(
                        typeId, m_rendererContext.role, dbInstance);
                    if (contextualSync) {
                        contextualSync->setDocumentReadView(m_document);
                        // 根据 DBSync 声明的层级获取对应的渲染器
                        RenderLayer layer = contextualSync->getDefaultRenderLayer();
                        auto layerRenderer = m_renderThread->getRendererForLayer(layer);

                        if (m_renderingContext) {
                            contextualSync->setRenderingContext(*m_renderingContext);
                        }
                        contextualSync->initialize(instanceId, layerRenderer, m_renderThread);
                        m_dbSyncs[instanceId] = contextualSync;
                        // LOG_INFO("Created DBSync for existing {} (ID: {})",
                        //          typeId.getValue(), instanceId.toString());
                    } else {
                        // 统一架构：如果没有ContextualDBSync实现，报错而不是回退
                        LOG_ERROR("No DBSync implementation found for TypeID: {} (ID: {}). All DB types must have DBSync implementation!",
                                  typeId.getValue(), instanceId.toString());
                    }
                }
            }
        }
    }
}

void DBRenderAdapter::stopAcceptingUpdates() {
    {
        QMutexLocker locker(&m_pendingUpdatesMutex);
        m_acceptUpdates = false;
        m_pendingUpdates.clear();
        m_deferredUpdates.clear();
        m_cameraUpdatePending = false;
    }
    if (m_document && m_listenerId != 0) {
        m_document->unsubscribe(m_listenerId);
        m_listenerId = 0;
    }
    // DBSyncs need no document access after production has stopped. Keep the
    // native scene for context-owned teardown, but detach its logical readers.
    for (auto& sync : m_dbSyncs) sync->setDocumentReadView({});
    m_document.reset();
}

void DBRenderAdapter::shutdown(bool cleanupNativeScene) {
    stopAcceptingUpdates();
    // Subscription ownership is independent of graphics state. Stop callbacks
    // first so no new work can race teardown, even after context loss.
    if (m_document && m_listenerId != 0) {
        m_document->unsubscribe(m_listenerId);
        m_listenerId = 0;
    }

    if (cleanupNativeScene) {
        for (auto it = m_dbSyncs.begin(); it != m_dbSyncs.end();) {
            it.value()->cleanup(it.key());
            it = m_dbSyncs.erase(it);
        }
    }

    // Dropping logical runtime ownership is also context-independent. In the
    // context-loss path explicit VTK scene cleanup is skipped, but the adapter
    // and every DBSync must still release their shared RenderThread references
    // so RenderThread <-> DBRenderAdapter/DBSync cycles cannot survive shutdown.
    m_dbSyncs.clear();
    {
        QMutexLocker pendingLocker(&m_pendingUpdatesMutex);
        m_pendingUpdates.clear();
        m_deferredUpdates.clear();
        m_cameraUpdatePending = false;
    }
    {
        QMutexLocker commandLocker(&m_commandQueueMutex);
        m_initialized = false;
        m_commandQueue.clear();
    }
    m_document.reset();
    { QMutexLocker locker(&m_pendingUpdatesMutex); m_renderThread.reset(); }

    // LOG_INFO("DBRenderAdapter shutdown");
}

void DBRenderAdapter::setRenderer(vtkSmartPointer<vtkRenderer> renderer) {
    m_renderer = renderer;
    // LOG_INFO("Renderer set for DBRenderAdapter");

    // 初始化PickExecutor
    initializePickExecutor(renderer);

}

void DBRenderAdapter::scheduleUpdate(const DocumentChange& change) {
    const auto& id = change.id;
    const auto type = change.changeType;
    const auto& propertyName = change.propertyName;
    PendingUpdate update{id, type, propertyName};
    if (type == ChangeType::PROPERTY_CHANGED && !propertyName.empty() &&
        id == m_rendererContext.windowId && id.isValid() && m_viewPolicy.affectedTypes) {
        update.affectedTypes = m_viewPolicy.affectedTypes(m_rendererContext, change);
    }

    // 保护待更新队列的访问
    QMutexLocker locker(&m_pendingUpdatesMutex);
    if (!m_acceptUpdates) return;

    if (m_suspended) {
        const auto objectWideKey = std::make_pair(id, std::string{});
        const auto eraseObjectUpdates = [this, &id]() {
            for (auto it = m_deferredUpdates.begin();
                 it != m_deferredUpdates.end();) {
                if (it->first.first == id && it->second.affectedTypes.empty()) {
                    it = m_deferredUpdates.erase(it);
                } else {
                    ++it;
                }
            }
        };

        // Lifecycle changes dominate property changes. Creation initializes
        // the latest DB snapshot, while deletion makes every earlier update
        // obsolete. An empty property name likewise means a full-state sync.
        // A view notification also affects other objects and survives a
        // full-state update for the notification's own DB.
        if (!update.affectedTypes.empty()) {
            m_deferredUpdates.insert_or_assign(
                std::make_pair(id, propertyName), std::move(update));
        } else if (type == ChangeType::OBJECT_DELETED ||
                   type == ChangeType::OBJECT_CREATED) {
            eraseObjectUpdates();
            update.propertyName.clear();
            m_deferredUpdates.insert_or_assign(objectWideKey, std::move(update));
        } else {
            const auto objectWide = m_deferredUpdates.find(objectWideKey);
            if (objectWide != m_deferredUpdates.end()) {
                // Created/deleted/full-sync already covers this property.
                return;
            }
            if (propertyName.empty()) {
                eraseObjectUpdates();
                m_deferredUpdates.emplace(objectWideKey, std::move(update));
            } else {
                m_deferredUpdates.insert_or_assign(
                    std::make_pair(id, propertyName),
                    std::move(update));
            }
        }
        return;
    }

    if (update.affectedTypes.empty() && id == m_rendererContext.cameraId &&
        type == ChangeType::PROPERTY_CHANGED) {
        m_cameraUpdatePending = true;
    } else {
        m_pendingUpdates.enqueue(std::move(update));
    }
    const auto renderThread = m_renderThread;
    locker.unlock();

    // Explicitly wake the renderer for startup and non-continuous transitions;
    // requestRender() itself coalesces repeated wake-ups.
    if (renderThread) {
        renderThread->requestRender();
    }
}


bool DBRenderAdapter::hasPendingUpdates() const {
    QMutexLocker locker(&m_pendingUpdatesMutex);
    return m_cameraUpdatePending || !m_pendingUpdates.isEmpty() ||
           !m_deferredUpdates.empty();
}

void DBRenderAdapter::setSuspended(bool suspended) {
    QMutexLocker locker(&m_pendingUpdatesMutex);
    if (m_suspended == suspended) {
        return;
    }

    m_suspended = suspended;
    if (m_suspended || m_deferredUpdates.empty()) {
        return;
    }

    for (auto it = m_deferredUpdates.cbegin();
         it != m_deferredUpdates.cend(); ++it) {
        const auto& update = it->second;
        if (update.affectedTypes.empty() && update.id == m_rendererContext.cameraId &&
            update.type == ChangeType::PROPERTY_CHANGED) {
            m_cameraUpdatePending = true;
        } else {
            m_pendingUpdates.enqueue(update);
        }
    }
    m_deferredUpdates.clear();
}

bool DBRenderAdapter::processPendingUpdates() {
    // 每帧预算：限制更新处理时长，避免单帧吞完所有更新导致长卡顿。
    constexpr size_t kMaxUpdatesPerFrame = 128;
    constexpr auto kUpdateBudget = std::chrono::milliseconds(4);

    // 首先检查并设置m_processingUpdates标志
    {
        QMutexLocker locker(&m_pendingUpdatesMutex);
        if (m_processingUpdates) {
            return false;
        }
        m_processingUpdates = true;
    }

    // 🚀 批量取出所有待处理的更新
    std::vector<PendingUpdate> allUpdates;
    {
        QMutexLocker locker(&m_pendingUpdatesMutex);
        if (m_cameraUpdatePending) {
            allUpdates.push_back({m_rendererContext.cameraId,
                                  ChangeType::PROPERTY_CHANGED,
                                  "CameraState"});
            m_cameraUpdatePending = false;
        }
        while (!m_pendingUpdates.isEmpty()) {
            allUpdates.push_back(m_pendingUpdates.dequeue());
        }
    }

    if (allUpdates.empty()) {
        // 重置处理标志
        {
            QMutexLocker locker(&m_pendingUpdatesMutex);
            m_processingUpdates = false;
        }
        return false;
    }

    // 🎯 优化和去重处理
    auto optimizedUpdates = optimizeAndDeduplicateUpdates(allUpdates);

    // 🔄 在预算范围内处理优化后的更新
    bool applied = false;
    size_t processedCount = 0;
    size_t remainingStart = optimizedUpdates.size();
    auto budgetStart = std::chrono::steady_clock::now();

    for (size_t i = 0; i < optimizedUpdates.size(); ++i) {
        const auto& update = optimizedUpdates[i];
        applied |= processSingleUpdate(update);
        processedCount++;

        bool hitCountLimit = processedCount >= kMaxUpdatesPerFrame;
        bool hitTimeLimit = std::chrono::steady_clock::now() - budgetStart >= kUpdateBudget;
        if ((hitCountLimit || hitTimeLimit) && (i + 1) < optimizedUpdates.size()) {
            remainingStart = i + 1;
            LOG_DEBUG("DBRenderAdapter::processPendingUpdates - budget reached (processed={}, elapsed={}ms), deferring {} updates",
                      processedCount,
                      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - budgetStart).count(),
                      optimizedUpdates.size() - remainingStart);
            break;
        }
    }

    // 将剩余更新放回队列头部，下一帧优先处理
    if (remainingStart < optimizedUpdates.size()) {
        QMutexLocker locker(&m_pendingUpdatesMutex);
        for (size_t idx = optimizedUpdates.size(); idx > remainingStart; --idx) {
            m_pendingUpdates.prepend(optimizedUpdates[idx - 1]);
        }
    }

    // 如果本帧实际处理了更新，标记场景已变化
    if (processedCount > 0) {
        if (m_renderThread) {
            m_renderThread->markSceneChanged();
            LOG_DEBUG("DBRenderAdapter: Marked scene changed after processing {} optimized updates", processedCount);
        }
        emit sceneChanged();
    }

    // 重置处理标志
    {
        QMutexLocker locker(&m_pendingUpdatesMutex);
        m_processingUpdates = false;
    }
    return applied;
}

void DBRenderAdapter::executeVTKCommand(std::function<void(vtkGenericOpenGLRenderWindow*, vtkObject*)> command) {
    if (m_renderThread) {
        m_renderThread->dispatchCommand(command);
    }
}

bool DBRenderAdapter::acceptsDBInstance(
    trans::TypeID typeId,
    const std::shared_ptr<const AutoRegisterDB>& dbInstance) const {
    return dbInstance && dbInstance->needsVTKSync() &&
        VtkDBSyncFactory::getInstance().acceptsDBInstance(
            typeId, m_rendererContext, dbInstance) &&
        (!m_viewPolicy.includes ||
         m_viewPolicy.includes(m_rendererContext, *m_document, *dbInstance));
}

bool DBRenderAdapter::removeDBSync(const DBInstanceID& id) {
    const auto existing = m_dbSyncs.find(id);
    if (existing == m_dbSyncs.end()) {
        return false;
    }

    if (existing.value()) {
        existing.value()->cleanup(id);
    }
    m_dbSyncs.erase(existing);
    emit dbSyncDeleted(id);
    return true;
}

size_t DBRenderAdapter::getActorCount() const {
    return m_dbSyncs.size();
}

void DBRenderAdapter::refreshAllActors() {
    for (auto it = m_dbSyncs.begin(); it != m_dbSyncs.end(); ++it) {
        scheduleUpdate({.id = it.key(), .changeType = ChangeType::PROPERTY_CHANGED,
                        .ownerId = DBInstanceID{}});
    }
}

void DBRenderAdapter::synchronizeViewBeforeRender() {
    for (const auto& sync : m_dbSyncs) {
        if (sync) sync->synchronizeView();
    }
}

void DBRenderAdapter::applyRenderingContextBeforeRender() {
    if (!m_renderingContext) {
        LOG_WARN("🚫 applyRenderingContextBeforeRender: No rendering context available!");
        return;
    }

    // 🚀 性能优化：只有在上下文或DBSync集合变化时才重新应用
    // 使用实例成员变量替代静态变量，解决多窗口渲染问题
    size_t currentDbSyncCount = m_dbSyncs.size();
    bool needsReapply = (!m_contextApplied || currentDbSyncCount != m_lastDbSyncCount);

    if (!needsReapply) {
        // 没有变化，跳过重复应用
        return;
    }

    LOG_DEBUG("🔄 DBRenderAdapter::applyRenderingContextBeforeRender - Applying context to {} DBSync objects (reason: {})",
              currentDbSyncCount, (!m_contextApplied ? "first time" : "count changed"));

    int appliedCount = 0;

    // 在每次渲染前，确保所有ContextualDBSync都应用了当前的渲染上下文
    for (auto it = m_dbSyncs.begin(); it != m_dbSyncs.end(); ++it) {
        auto dbSync = it.value();
        if (dbSync) {
            // 重新应用渲染上下文以确保正确的渲染模式
            dbSync->applyRenderingContext();
            appliedCount++;
        }
    }

    // 更新状态
    m_lastDbSyncCount = currentDbSyncCount;
    m_contextApplied = true;

    LOG_DEBUG("✅ Applied rendering context to {} DBSync objects", appliedCount);
}

void DBRenderAdapter::setRenderingContext(const RenderingContext& context) {
    // LOG_INFO("🌈 DBRenderAdapter::setRenderingContext - CALLED");
    LOG_INFO("  🔹 Mode: {}, Wireframe: {}, Color: R:{} G:{} B:{}, Opacity: {}",
             static_cast<int>(context.getMode()),
             context.getMaterialOverride().wireframe ? "YES" : "NO",
             context.getMaterialOverride().color.red(),
             context.getMaterialOverride().color.green(),
             context.getMaterialOverride().color.blue(),
             context.getMaterialOverride().opacity);

    // 更新渲染上下文
    m_renderingContext = std::make_unique<RenderingContext>(context);

    // 更新所有现有的ContextualDBSync的上下文
    int contextualCount = 0;
    int regularCount = 0;
    for (auto it = m_dbSyncs.begin(); it != m_dbSyncs.end(); ++it) {
        auto dbSync = it.value();
        if (dbSync) {
            contextualCount++;
            LOG_INFO("  🔄 Updating DBSync for ID: {}", it.key().toString());
            dbSync->setRenderingContext(context);
        } else {
            regularCount++;
        }
    }

    // LOG_DEBUG("DBRenderAdapter: Updated {} DBSync, {} regular DBSync",
    //          contextualCount, regularCount);

    // 触发场景更新
    if (m_renderThread) {
        m_renderThread->markSceneChanged();
    }

    // LOG_INFO("🌈 DBRenderAdapter::setRenderingContext - COMPLETED");
}

// === Pick相关方法实现 ===

void DBRenderAdapter::initializePickExecutor(vtkSmartPointer<vtkRenderer> renderer) {
    m_renderer = renderer;
    m_pickExecutor = std::make_unique<PickExecutor>();

    // 设置渲染窗口（硬件选择器需要）
    if (m_renderThread) {
        auto vtkWindow = m_renderThread->getVtkWindow();
        if (vtkWindow) {
            m_pickExecutor->setRenderWindow(vtkWindow);
        }
    }

    // LOG_DEBUG("DBRenderAdapter::initializePickExecutor - PickExecutor created, renderer={}, actors count={}",
    //          renderer ? "valid" : "null",
    //          renderer ? renderer->GetActors()->GetNumberOfItems() : -1);
}

VtkPickResult DBRenderAdapter::executePick(
    const QPoint& mousePos,
    const QSize& viewportSize,
    GeoPlatform::Rendering::PickDetail detail) {
    LOG_DEBUG("🔍 DBRenderAdapter::executePick called: mousePos=({}, {}), viewport=({}, {})",
              mousePos.x(), mousePos.y(), viewportSize.width(), viewportSize.height());

    // 先处理待执行的命令（如高亮操作）
    processCommands();

    // 更新位置并执行Pick
    if (m_pickExecutor && m_renderer && m_renderThread) {
        synchronizeViewBeforeRender();
        // 统一策略：优先在 UI_WIDGET（屏幕UI控件）/OVERLAY（世界交互控件）层拾取，未命中再回退到 GEOMETRY。
        std::vector<PickExecutor::RendererPickContext> contexts;

        // Layer 3: UI_WIDGET（交互控件层）
        auto uiRenderer = m_renderThread->getRendererForLayer(RenderLayer::UI_WIDGET);
        if (uiRenderer) {
            PickExecutor::RendererPickContext uiCtx;
            uiCtx.renderer = uiRenderer;
            uiCtx.layer = 3;
            uiCtx.isOverlay = true;
            uiCtx.priority = 13.0;
            contexts.push_back(uiCtx);
        }

        // Layer 2: OVERLAY（世界交互控件层，始终覆盖几何）
        auto overlayRenderer = m_renderThread->getRendererForLayer(RenderLayer::OVERLAY);
        if (overlayRenderer) {
            PickExecutor::RendererPickContext overlayCtx;
            overlayCtx.renderer = overlayRenderer;
            overlayCtx.layer = 2;
            overlayCtx.isOverlay = true;
            overlayCtx.priority = 12.0;
            contexts.push_back(overlayCtx);
        }

        // Layer 1: GEOMETRY（主场景）
        auto geometryRenderer = m_renderThread->getRendererForLayer(RenderLayer::GEOMETRY);
        PickExecutor::RendererPickContext ctx;
        ctx.renderer = geometryRenderer ? geometryRenderer : m_renderer;
        ctx.layer = 1;
        ctx.isOverlay = false;
        ctx.priority = 1.0;
        contexts.push_back(ctx);

        LOG_DEBUG("🎯 DBRenderAdapter: Pick on {} layers (UI_WIDGET + OVERLAY + GEOMETRY)", contexts.size());

        // 🎯 使用统一的Pick接口
        return m_pickExecutor->execute(
            contexts, viewportSize, mousePos, detail, this);
    }

    VtkPickResult result;
    result.valid = false;
    return result;
}

DBInstanceID DBRenderAdapter::getDBIdForProp(vtkSmartPointer<vtkProp> prop) const {
    QMutexLocker locker(&m_dbSyncsMutex);

    LOG_DEBUG("🔍 getDBIdForProp: Looking for prop 0x{:x} in {} DBSync entries",
               reinterpret_cast<uintptr_t>(prop.Get()), m_dbSyncs.size());

    // 先输出所有现有的DBSync和prop
    LOG_DEBUG("📊 Current DBSync entries:");
    for (auto it = m_dbSyncs.begin(); it != m_dbSyncs.end(); ++it) {
        if (it.value()) {
            auto vtkProp = it.value()->getVTKProp();
            LOG_DEBUG("  - DBInstanceID {}: prop=0x{:x}, isWidget={}",
                      it.key().getValue(),
                      reinterpret_cast<uintptr_t>(vtkProp.Get()),
                      it.value()->isWidget());
        } else {
            LOG_DEBUG("  - DBInstanceID {}: DBSync is NULL", it.key().getValue());
        }
    }

    for (auto it = m_dbSyncs.begin(); it != m_dbSyncs.end(); ++it) {
        if (it.value()) {
            bool owns = it.value()->ownsProp(prop);
            LOG_DEBUG("🔮 Checking DBInstanceID {}: ownsProp(0x{:x}) = {}",
                      it.key().getValue(), reinterpret_cast<uintptr_t>(prop.Get()), owns);
            if (owns) {
                LOG_DEBUG("✅ getDBIdForProp: Found match! Prop 0x{:x} belongs to DBInstanceID {}",
                          reinterpret_cast<uintptr_t>(prop.Get()), it.key().getValue());
                return it.key();
            }
        }
    }

    LOG_WARN("❌ getDBIdForProp: No DBSync owns prop 0x{:x} - THIS IS THE PROBLEM!",
             reinterpret_cast<uintptr_t>(prop.Get()));
    return DBInstanceID();
}

std::shared_ptr<IDBSync> DBRenderAdapter::getDBSync(const DBInstanceID& id) const {
    QMutexLocker locker(&m_dbSyncsMutex);
    auto it = m_dbSyncs.find(id);
    if (it != m_dbSyncs.end()) {
        return it.value();
    }
    return nullptr;
}

void DBRenderAdapter::dispatchCommand(std::function<void(vtkRenderer*, vtkRenderWindow*)> command) {
    // 实现示例（选项3）：将命令加入队列，在executePick时执行
    QMutexLocker locker(&m_commandQueueMutex);
    if (!m_initialized) {
        return;
    }
    m_commandQueue.push_back(command);
}

void DBRenderAdapter::processCommands() {
    QMutexLocker locker(&m_commandQueueMutex);
    for (auto& cmd : m_commandQueue) {
        cmd(m_renderer.Get(), nullptr); // 执行命令
    }
    m_commandQueue.clear();
}

// === 🚀 批量处理和去重优化实现 ===

std::vector<DBRenderAdapter::PendingUpdate> DBRenderAdapter::optimizeAndDeduplicateUpdates(
    const std::vector<PendingUpdate>& allUpdates) {

    // Creation reads the current DB snapshot, while deletion retires the
    // previous sync. An undo can create the same ID before the next frame,
    // so use the last lifecycle notification rather than enum order.
    std::set<DBInstanceID> lifecycleIds;
    for (const auto& update : allUpdates) {
        if (update.type != ChangeType::PROPERTY_CHANGED) lifecycleIds.insert(update.id);
    }

    std::map<std::pair<DBInstanceID, std::string>, PendingUpdate> grouped;
    for (const auto& update : allUpdates) {
        if (update.type == ChangeType::PROPERTY_CHANGED && update.affectedTypes.empty() &&
            lifecycleIds.contains(update.id)) {
            continue;
        }
        auto key = std::make_pair(update.id, update.propertyName);
        grouped.insert_or_assign(std::move(key), update);
    }

    std::vector<PendingUpdate> optimized;
    optimized.reserve(grouped.size());
    auto camera = grouped.find({m_rendererContext.cameraId, "CameraState"});
    if (camera != grouped.end()) {
        camera->second.propertyName.clear();
        optimized.push_back(std::move(camera->second));
        grouped.erase(camera);
    }
    for (auto& [key, update] : grouped) {
        optimized.push_back(std::move(update));
    }
    return optimized;
}

bool DBRenderAdapter::processSingleUpdate(const PendingUpdate& update) {
    if (!update.affectedTypes.empty()) {
        if (!m_document) return false;
        bool applied = false;
        for (const auto type : update.affectedTypes) {
            for (const auto& object : m_document->getDBs(type)) {
                const auto id = object->getDBInstanceID();
                const bool included = acceptsDBInstance(type, object);
                if (!included) {
                    applied |= removeDBSync(id);
                } else if (!m_dbSyncs.contains(id)) {
                    applied |= processSingleUpdate({id, ChangeType::OBJECT_CREATED, {}});
                }
            }
        }
        return applied;
    }
    if (update.type == ChangeType::OBJECT_DELETED) {
        return removeDBSync(update.id);
    }

    if (!m_document) {
        LOG_ERROR("Document read view is null in processSingleUpdate");
        return false;
    }

    auto dbInstance = m_document->getDB(update.id);
    if (!dbInstance) {
        LOG_WARN("DB instance not found for ID: {}", update.id.toString());
        return false;
    }

    // 执行更新
    switch (update.type) {
        case ChangeType::OBJECT_CREATED: {
            // 检查是否需要同步到 VTK
            if (!dbInstance->needsVTKSync()) {
                LOG_DEBUG("Skipping VTK sync for TypeID: {} (ID: {}) - needsVTKSync() returned false",
                          dbInstance->getTypeID().getValue(), update.id.toString());
                break;
            }

            // 统一架构：使用VtkDBSyncFactory创建ContextualDBSync
            const auto dbType = dbInstance->getTypeID();
            LOG_DEBUG("PROCESSING CREATED - ID: {}, TypeID: {}",
                      update.id.toString(), dbType.getValue());

            auto& factory = VtkDBSyncFactory::getInstance();
            if (!acceptsDBInstance(dbType, dbInstance)) {
                const bool removed = removeDBSync(update.id);
                LOG_DEBUG("Skipping TypeID {} for renderer role {}",
                          dbType.getValue(),
                          static_cast<std::uint32_t>(m_rendererContext.role));
                return removed;
            }

            auto contextualSync = factory.createDBSync(
                dbType, m_rendererContext.role, dbInstance);

            if (contextualSync) {
                contextualSync->setDocumentReadView(m_document);
                LOG_DEBUG("VtkDBSyncFactory created ContextualDBSync successfully for TypeID: {}", dbType.getValue());

                if (m_renderingContext) {
                    LOG_DEBUG("✅ Setting rendering context - Mode: {}",
                             static_cast<int>(m_renderingContext->getMode()));
                    contextualSync->setRenderingContext(*m_renderingContext);
                } else {
                    LOG_WARN("No rendering context available for ContextualDBSync");
                }

                removeDBSync(update.id);

                const RenderLayer layer = contextualSync->getDefaultRenderLayer();
                const auto layerRenderer = m_renderThread->getRendererForLayer(layer);
                contextualSync->initialize(update.id, layerRenderer, m_renderThread);
                m_dbSyncs[update.id] = contextualSync;
                emit dbSyncCreated(update.id);
                return true;
            } else {
                LOG_ERROR("No DBSync implementation found for TypeID: {} (ID: {}). All DB types must have DBSync implementation!",
                          dbType.getValue(), update.id.toString());
            }
            break;
        }

        case ChangeType::PROPERTY_CHANGED: {
            // 检查是否需要同步到 VTK
            if (!dbInstance->needsVTKSync()) {
                LOG_DEBUG("Skipping VTK sync for TypeID: {} (ID: {}) - needsVTKSync() returned false",
                          dbInstance->getTypeID().getValue(), update.id.toString());
                break;
            }

            const auto dbType = dbInstance->getTypeID();

            // A filtered instance can enter or leave this renderer after its
            // association property changes. Reconcile both directions.
            if (!acceptsDBInstance(dbType, dbInstance)) {
                return removeDBSync(update.id);
            }

            // 检查是否有对应的DBSync对象
            if (m_dbSyncs.contains(update.id)) {
                auto dbSync = m_dbSyncs[update.id];

                if (dbSync) {
                    dbSync->update(update.id, update.type, update.propertyName);
                    return true;
                } else {
                    LOG_ERROR("DBSync object is null for ID: {}", update.id.toString());
                }
            } else {
                // 对象还没有创建，先创建它
                LOG_INFO("DBSync not found for update, creating it. TypeID: {} (ID: {})",
                         dbType.getValue(), update.id.toString());

                auto& factory = VtkDBSyncFactory::getInstance();
                auto contextualSync = factory.createDBSync(
                    dbType, m_rendererContext.role, dbInstance);

                if (contextualSync) {
                    contextualSync->setDocumentReadView(m_document);
                    if (m_renderingContext) {
                        contextualSync->setRenderingContext(*m_renderingContext);
                    }
                    const RenderLayer layer = contextualSync->getDefaultRenderLayer();
                    const auto layerRenderer =
                        m_renderThread->getRendererForLayer(layer);
                    contextualSync->initialize(
                        update.id, layerRenderer, m_renderThread);
                    m_dbSyncs[update.id] = contextualSync;
                    emit dbSyncCreated(update.id);

                    // 处理原始更新
                    contextualSync->update(update.id, update.type, update.propertyName);
                    return true;
                }
            }
            break;
        }

        default:
            LOG_WARN("Unknown change type: {}", static_cast<int>(update.type));
            break;
    }
    return false;
}
