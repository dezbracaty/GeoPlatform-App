#ifndef RENDERTHREAD_H
#define RENDERTHREAD_H

#include "VtkAntialiasingSettings.hpp"

#include <QOffscreenSurface>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFramebufferObject>
#include <QtCore/QMutex>
#include <QtCore/QObject>
#include <QtCore/QPoint>
#include <QtCore/QQueue>
#include <QtCore/QSet>
#include <QtCore/QSize>
#include <QtCore/QTimer>
#include <QtCore/QWaitCondition>
#include <QtCore/qlist.h>
#include <QtCore/qthread.h>
#include <memory>
#include <functional>
#include <IDocumentReadView.hpp>

// BaseDB includes

// Render includes
#include "RenderingContext.hpp"
#include "RendererInstanceContext.hpp"
#include "RenderPickTypes.hpp"
#include "VtkFrameExchange.hpp"
#include <FrameScheduler.hpp>

// VTK includes
#include "vtkCommand.h"
#include "vtkGenericOpenGLRenderWindow.h"
#include "vtkObject.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkActor.h"
#include <QHash>
#include <array>
#include <atomic>
#include <cstdint>

// 渲染层级枚举（前向声明）
enum class RenderLayer;

// Forward declarations
class DBRenderAdapter;
class FPSMonitor;

class RenderThread : public QThread, public std::enable_shared_from_this<RenderThread> {
    Q_OBJECT
public:
    static std::shared_ptr<RenderThread> create(
        const QSize& size,
        FPSMonitor* fpsMonitor = nullptr,
        GeoPlatform::Rendering::RendererInstanceContext rendererContext = {},
        std::shared_ptr<IDocumentReadView> document = {});
    friend std::shared_ptr<RenderThread>;
    RenderThread(
        const QSize& size,
        FPSMonitor* fpsMonitor = nullptr,
        GeoPlatform::Rendering::RendererInstanceContext rendererContext = {},
        std::shared_ptr<IDocumentReadView> document = {});
    ~RenderThread(); // 添加析构函数
    bool adoptGraphics(QOpenGLContext* context, QOffscreenSurface* surface, std::shared_ptr<void> owner);
    bool startRenderer();
    void requestShutdown();
    bool waitForShutdown(unsigned long waitMs);
    bool hasValidContext() const noexcept { return m_graphicsValid.load(std::memory_order_acquire); }
#ifdef GEOPLATFORM_VTK_FRAME_TESTS
    enum class TestFault { None, InitialOutput, BeforeSubmission };
    void setTestFault(TestFault fault) { m_testFault = fault; }
#endif
    QOffscreenSurface* getsurface() const { return m_surface; }
    void handleEvent();

    // 命令执行接口（参考 QQuickVTKItem::dispatch_async）
    using CommandFunction = std::function<void(vtkGenericOpenGLRenderWindow*, vtkObject*)>;
    void dispatchCommand(CommandFunction command);
    void dispatchCommandSync(CommandFunction command); // 同步版本

    // Backend-neutral explicit Pick queue. Requests are consumed only on this
    // render thread while its VTK context and scene are current.
    void requestPick(const GeoPlatform::Rendering::RenderPickRequest& request);
    void cancelPick(std::uint64_t requestId);
    void cancelAllPicks();

    // 渲染控制
    void setFramePolicy(GeoPlatform::Rendering::FramePolicy policy);

    void markSceneChanged(); // 标记场景需要更新

    // DBRenderAdapter 已经处理 Document Read View 集成

    // === 渲染上下文管理 ===
    /**
     * @brief 设置渲染上下文
     * @param context 渲染上下文
     */
    void setRenderingContext(const RenderingContext& context);

    /**
     * @brief 获取当前渲染上下文
     * @return 当前的渲染上下文
     */
    const RenderingContext& getRenderingContext() const {
        return m_renderingContext;
    }

    /**
     * @brief 获取当前RenderThread的标识符
     */
    GeoPlatform::Rendering::RendererRole rendererRole() const { return m_rendererContext.role; }
    DBInstanceID windowId() const { return m_rendererContext.windowId; }

    const QString& getRenderThreadId() const {
        return m_threadId;
    }

    /**
     * @brief 设置RenderThread的标识符
     * @param id 线程标识符（如"MainView", "TopView", "SideView"）
     */
    void setRenderThreadId(const QString& id) {
        m_threadId = id;
    }

    /**
     * @brief 获取DBRenderAdapter（用于设置渲染上下文）
     */
    std::shared_ptr<class DBRenderAdapter> getDBRenderAdapter() const {
        return m_dbRenderAdapter;
    }

    // === 渲染层级管理 ===

    /**
     * @brief 获取指定层级的渲染器
     * @param layer 渲染层级
     * @return 对应层级的渲染器
     *
     * DBRenderAdapter 使用此接口为 DBSync 获取正确层级的渲染器
     */
    vtkSmartPointer<vtkRenderer> getRendererForLayer(RenderLayer layer) const;

    /**
     * @brief 获取主渲染器（GEOMETRY层）
     */
    vtkSmartPointer<vtkRenderer> getMainRenderer() const {
        return m_renderer;
    }

public slots:
    // Thread-safe render entry point. Repeated requests are coalesced while a
    // render task is queued or running so the render-thread event queue cannot
    // accumulate stale frames.
    void requestRender();
    // Scene-graph acknowledgement for the texture produced by renderNext().
    // Acknowledgement alone does not make the scene dirty; it only advances
    // the VSync-paced activity burst while rendering work is still active.
    void onFrameAcquired();
    void wakeFrameProgress();
    std::shared_ptr<GeoPlatform::Rendering::VtkFrameExchange> frameExchange() const { return m_frameExchange; }
    void processPickTask();
    void shutDown();
    void resizeFBO(const QSize& newSize);
    void processPendingResizes(); // 新增：批量处理尺寸变化
    void processCommands();       // 处理命令队列
    void setRenderingSuspended(bool suspended);

public:
    void stopRendering();    // 停止渲染循环
    void cleanupDBAdapter(); // 清理DB适配器

    // 获取真实的Qt线程ID，用于Pick系统
    int getRealThreadId() const;

    // 获取VTK渲染窗口（硬件选择器需要）
    vtkGenericOpenGLRenderWindow* getVtkWindow() const {
        return m_vtkWindow;
    }

    // 获取当前视口尺寸
    QSize getViewportSize() const {
        return m_size;
    }

    // === 帧准备状态 ===
    /**
     * @brief 检查当前帧数据是否有效
     * @return true 表示帧数据有效可用，false 表示正在准备中
     *
     * 当 VTK 正在执行耗时渲染（如加载大型模型）时，此标志为 false
     * QML 层应在此期间继续使用上一帧的有效纹理，避免显示空白
     */
    bool isFrameReady() const { return m_frameReady.load(); }

    /**
     * @brief 获取上一帧有效的纹理 ID
     * @return 上一帧完成渲染的纹理 ID，在帧准备期间可安全使用
     */
    GLuint getLastValidTextureId() const { return m_lastValidTextureId.load(); }

    /**
     * @brief 检查是否有待处理的命令
     * @return true 表示命令队列非空
     */
    bool hasPendingCommands() const;

    /**
     * @brief 获取待处理命令数量
     * @return 命令队列中的命令数量
     */
    int getPendingCommandCount() const;

public:
signals:
    void textureReady();
    void renderingFailed(const QString& reason);
    void vtkInitialized(vtkRenderWindow* renderWindow);

    // 帧准备状态信号
    void framePreparationStarted();   // VTK 开始准备新帧（可能耗时）
    void framePreparationFinished();  // VTK 新帧准备完成
    void pickCompleted(const GeoPlatform::Rendering::RenderPickResult& result);

protected:
    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

private:
    void pollFrameProgress();
    void armFramePoll(int delayMs = 1);
    void failFrameExchange(const QString& reason);
    bool ensureBufferGeneration(const QSize& size);
    void collectRetiredGenerations();
    void beginDrain();
    GeoPlatform::Rendering::FrameAttempt renderNext();
    void schedulePickTask();
    void processPickRequests();
    void initializeVTK();
    bool renderWithAntialiasing();
    void renderVTK();
    void renderVTKAndGetTexture(); // 新方法：直接获取VTK纹理
    void createErrorTexture();
    void applySizeChange(const QSize& newSize); // 新增：安全地应用尺寸变化
    void updateAnimation();                     // 动画更新方法

    // VTK事件处理 (参考QVTKRenderWindowAdapter)
    void renderWindowEventHandler(vtkObject*, unsigned long eventid, void* callData);

    // Qt OpenGL objects (不再需要Qt FBO)
    QOffscreenSurface* m_surface;
    QOpenGLContext* m_context;
    bool m_capacityReserved{};
    std::atomic_bool m_started{false};
    std::atomic_bool m_nativeStarted{false};
    std::atomic_bool m_graphicsValid{false};
    bool m_cancelledBeforeStart{};

    // VTK objects
    vtkSmartPointer<vtkGenericOpenGLRenderWindow> m_vtkWindow;
    vtkSmartPointer<vtkObject> m_vtkUserData;
    std::vector<unsigned long> m_vtkObserverIds; // VTK事件观察者ID

    // VTK 渲染器
    vtkSmartPointer<vtkRenderer> m_renderer;
    int m_geometrySamples = 0;
    QSize m_antialiasingSize;
    bool m_antialiasingDirty = true;

    // 层级渲染器数组（5个层级：BACKGROUND, GEOMETRY, RESERVED, UI_WIDGET, DEBUG）
    std::array<vtkSmartPointer<vtkRenderer>, 5> m_layerRenderers;

    // 初始化层级渲染器
    void initializeLayerRenderers();

    // 线程安全的状态管理
    QMutex m_renderMutex;
    QWaitCondition m_renderCondition;
    bool m_isRendering;
    bool m_shutdownRequested;

    // Render request coalescing. requestRender() may be called from the Qt
    // scene-graph thread, while renderNext() runs on this QThread.
    std::atomic<bool> m_acceptRenderRequests{true};
    std::atomic<bool> m_pickTaskScheduled{false};
    std::atomic<bool> m_progressScheduled{false};
    std::atomic<bool> m_renderingSuspended{false};

    GeoPlatform::Rendering::FrameScheduler m_frameScheduler;
    const GeoPlatform::Rendering::RendererInstanceContext m_rendererContext;
    std::shared_ptr<VtkAntialiasingSettings::WorkerAccess> m_antialiasing;
    std::shared_ptr<IDocumentReadView> m_document;

    GLuint m_lastTextureId{0}; // 上一帧的纹理ID，用于帧率控制时重用

    QQueue<GeoPlatform::Rendering::RenderPickRequest> m_pickRequests;
    QSet<std::uint64_t> m_cancelledPickRequests;
    std::uint64_t m_inFlightPickRequest{0};
    QMutex m_pickRequestMutex;

    // 批量更新机制
    QQueue<QSize> m_pendingResizes;
    QMutex m_resizeMutex;
    QTimer* m_resizeTimer;

    // 命令队列机制
    QQueue<CommandFunction> m_commandQueue;
    QMutex m_commandMutex;

    QSize m_size;
    bool m_vtkInitialized;

    // FPS监控器 - 可以是外部提供的，也可以是自己创建的
    RenderingContext m_renderingContext;
    QString m_threadId; // 线程标识符

    // DB渲染适配器
    std::shared_ptr<DBRenderAdapter> m_dbRenderAdapter;
    bool m_dbRefreshPending = false;

    // 帧准备状态
    std::atomic<bool> m_frameReady{true};           // 当前帧数据是否有效
    std::atomic<GLuint> m_lastValidTextureId{0};    // 上一帧有效的纹理 ID

    // ═══════════════════════════════════════════════════════════════════════
    // 🔧 双缓冲机制：消除 VTK 渲染和 QML 读取之间的 GPU 竞争
    // ═══════════════════════════════════════════════════════════════════════
    // 原理：
    // Output textures have explicit leases and per-buffer GPU completions.
    // Four active buffers overlap production, presentation and retirement;
    // at most one older generation is retained while a resize drains.
    struct OutputBuffer {
        std::uint64_t id{};
        std::uint64_t generation{};
        std::unique_ptr<QOpenGLFramebufferObject> fbo;
        GLsync producerFence{};
        GeoPlatform::Rendering::FrameId frameId{};
        qint64 sceneSyncStartedNs{};
        unsigned tracePollCount{};
        std::chrono::steady_clock::time_point submittedAt;
    };
    std::vector<OutputBuffer> m_outputBuffers;
    std::shared_ptr<GeoPlatform::Rendering::VtkFrameExchange> m_frameExchange{
        std::make_shared<GeoPlatform::Rendering::VtkFrameExchange>()};
    std::shared_ptr<void> m_surfaceOwner;
    std::uint64_t m_activeGeneration{};
    std::uint64_t m_nextBufferId{1};
    OutputBuffer* m_renderOutput{};
    bool m_outputWritten{};
#ifdef GEOPLATFORM_VTK_FRAME_TESTS
    TestFault m_testFault{TestFault::None};
#endif
    QSize m_requestedSize;
    QSize m_failedResizeSize;
    bool m_drainStarted{};
    bool m_exchangeFaulted{};
    QTimer* m_framePollTimer{};
    void cleanupDoubleBuffers();
    bool blitVTKToBackBuffer();

};


#endif
