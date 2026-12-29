#pragma once

#include <QObject>
#include <QHash>
#include <QQueue>
#include <QTimer>
#include <QPoint>
#include <QSize>
#include <QMutex>
#include <memory>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "VtkDBSyncFactory.hpp"

// VTK前向声明
class vtkGenericOpenGLRenderWindow;
class vtkRenderer;
class vtkObject;
class vtkCamera;
class vtkProp;
class vtkRenderWindow;

// VTK smart pointer
#include <vtkSmartPointer.h>

// DB类前向声明
class RenderThread;
class RenderingContext;

// DBSync类前向声明
class IDBSync;

// Pick类前向声明
class PickExecutor;
struct VtkPickResult;
namespace GeoPlatform::Rendering { enum class PickDetail : std::uint8_t; }

// 系统类型
#include <BaseID.hpp>
#include <SystemTypes.hpp>
#include <IDocumentReadView.hpp>
#include "RendererInstanceContext.hpp"

// UpdateType 已移除，直接使用 ChangeType

/**
 * @brief DBRenderAdapter - DB到VTK的渲染适配器
 *
 * 负责监听DB变化，管理VTK Actor的创建、更新和删除，包含PickExecutor
 */
class DBRenderAdapter : public QObject,
                        public std::enable_shared_from_this<DBRenderAdapter> {
    Q_OBJECT
    Q_DISABLE_COPY(DBRenderAdapter)

public:
    /**
     * @brief 构造函数
     * @param renderThread 渲染线程指针
     */
    explicit DBRenderAdapter(
        std::shared_ptr<RenderThread> renderThread,
        GeoPlatform::Rendering::RendererInstanceContext rendererContext,
        std::shared_ptr<IDocumentReadView> document,
        QObject* parent = nullptr);

    /**
     * @brief 设置渲染上下文
     * @param context 渲染上下文
     */
    void setRenderingContext(const RenderingContext& context);

    /**
     * @brief 析构函数
     */
    virtual ~DBRenderAdapter();

    /**
     * @brief 初始化，连接到只读 Document View
     */
    void initialize();

    /**
     * @brief 关闭适配器
     */
    // Always disconnects the Document listener. Native VTK cleanup is optional
    // so a lost/invalid graphics context can still tear down lifecycle edges
    // without invoking renderer cleanup that requires a current context.
    void shutdown(bool cleanupNativeScene = true);
    void stopAcceptingUpdates();

    /**
     * @brief 设置VTK渲染器
     */
    void setRenderer(vtkSmartPointer<vtkRenderer> renderer);

    /**
     * @brief 获取当前管理的Actor数量
     */
    size_t getActorCount() const;

    /**
     * @brief 强制刷新所有Actor
     */
    void refreshAllActors();
    
    /**
     * @brief 在渲染前应用渲染上下文
     * 确保所有ContextualDBSync使用正确的渲染模式
     */
    void applyRenderingContextBeforeRender();
    void synchronizeViewBeforeRender();

    // === Pick相关接口 ===

    /**
     * @brief 初始化Pick执行器
     * @param renderer VTK渲染器
     */
    void initializePickExecutor(vtkSmartPointer<vtkRenderer> renderer);

    /**
     * @brief 执行Pick操作
     * @param mousePos 鼠标位置
     * @param viewportSize 视口大小
     * @return Pick结果
     */
    VtkPickResult executePick(
        const QPoint& mousePos,
        const QSize& viewportSize,
        GeoPlatform::Rendering::PickDetail detail);

    /**
     * @brief 处理批量更新（由renderNext调用）
     */
    bool processPendingUpdates();

    /**
     * @brief 检查是否有待处理的更新
     * @return true 表示有待处理的更新
     */
    bool hasPendingUpdates() const;

    // While a dock tab is hidden, retain one effective update per DB property
    // instead of allowing the normal per-frame queue to grow indefinitely.
    // Object lifecycle updates still dominate all property updates.
    void setSuspended(bool suspended);

    /**
     * @brief 查询哪个DBSync拥有这个Prop
     * @param prop VTK Prop
     * @return DBInstanceID
     */
    DBInstanceID getDBIdForProp(vtkSmartPointer<vtkProp> prop) const;

    /**
     * @brief 获取特定DBSync
     * @param id DB实例ID
     * @return DBSync指针
     */
    std::shared_ptr<IDBSync> getDBSync(const DBInstanceID& id) const;

    /**
     * @brief 用于DBSync的命令调度
     * @param command 要在渲染线程中执行的命令
     */
    void dispatchCommand(std::function<void(vtkRenderer*, vtkRenderWindow*)> command);

signals:
    /**
     * @brief 场景变化信号
     */
    void sceneChanged();

    /**
     * @brief DBSync创建信号
     */
    void dbSyncCreated(const DBInstanceID& id);

    /**
     * @brief DBSync删除信号
     */
    void dbSyncDeleted(const DBInstanceID& id);

private:
    // === 批量更新优化 ===

    /**
     * @brief 安排更新
     */
    void scheduleUpdate(const DocumentChange& change);

    /**
     * @brief 执行VTK命令
     */
    void executeVTKCommand(std::function<void(vtkGenericOpenGLRenderWindow*, vtkObject*)> command);

    bool acceptsDBInstance(
        trans::TypeID typeId,
        const std::shared_ptr<const AutoRegisterDB>& dbInstance) const;
    bool removeDBSync(const DBInstanceID& id);

    // === Widget处理已移至DBSync架构 ===
    // Widget-specific behavior is supplied through IDBSync.

private:
    // === 成员变量 ===

    // 渲染线程引用
    std::shared_ptr<RenderThread> m_renderThread;
    std::shared_ptr<IDocumentReadView> m_document;

    // Stable for the lifetime of this adapter. It determines which registered
    // DBSync types may be instantiated in this renderer.
    const GeoPlatform::Rendering::RendererInstanceContext m_rendererContext;
    const VtkDBSyncFactory::ViewPolicy m_viewPolicy;
    
    // 渲染上下文
    std::unique_ptr<RenderingContext> m_renderingContext;

    // VTK渲染器
    vtkSmartPointer<vtkRenderer> m_renderer;


    // DBSync映射 (统一管理Actor和Widget)
    mutable QHash<DBInstanceID, std::shared_ptr<IDBSync>> m_dbSyncs;

    // Read-only Document subscription owned by this adapter.
    IDocumentReadView::SubscriptionId m_listenerId{0};

    // 批量更新队列
    struct PendingUpdate {
        DBInstanceID id;
        ChangeType type;
        std::string propertyName;
        std::vector<trans::TypeID> affectedTypes;
    };
    QQueue<PendingUpdate> m_pendingUpdates;
    // Property identity is part of the key: Transform and WorldBounds are
    // separate state changes and must never overwrite each other while this
    // renderer is suspended.
    std::map<std::pair<DBInstanceID, std::string>, PendingUpdate>
        m_deferredUpdates;
    // Camera interaction is state synchronization, not an ordered event
    // stream. One dirty latch is enough because CameraDB owns the latest
    // coherent camera snapshot.
    bool m_cameraUpdatePending = false;
    bool m_suspended = false;

    // === 🚀 批量处理和去重优化方法 ===

    /**
     * @brief 优化和去重待处理的更新
     * @param allUpdates 所有待处理的更新
     * @return 优化后的更新列表
     */
    std::vector<PendingUpdate> optimizeAndDeduplicateUpdates(const std::vector<PendingUpdate>& allUpdates);

    /**
     * @brief 处理单个优化后的更新
     * @param update 优化后的更新项
     */
    bool processSingleUpdate(const PendingUpdate& update);

    // 状态标志
    bool m_initialized = false;
    bool m_acceptUpdates = true; // protected by m_pendingUpdatesMutex
    bool m_processingUpdates = false;
    
    // 渲染上下文应用优化（替换静态变量解决多窗口问题）
    size_t m_lastDbSyncCount = 0;
    bool m_contextApplied = false;

    // === Pick相关成员 ===

    // Pick执行器
    std::unique_ptr<PickExecutor> m_pickExecutor;

    // DBSync映射的互斥锁（线程安全）
    mutable QMutex m_dbSyncsMutex;

    // 命令队列和互斥锁（用于跨线程命令调度）
    mutable QMutex m_commandQueueMutex;
    std::vector<std::function<void(vtkRenderer*, vtkRenderWindow*)>> m_commandQueue;

    // 批量更新队列的互斥锁（线程安全）
    mutable QMutex m_pendingUpdatesMutex;

    /**
     * @brief 处理命令队列
     */
    void processCommands();
};
