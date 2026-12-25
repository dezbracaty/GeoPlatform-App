#include "renderThread.hpp"
#include "DBRenderAdapter.hpp"
#include "PickExecutor.hpp"
#include "RenderConstants.hpp"
#include "FPSMonitor.hpp"
#include "VtkAntialiasingSettings.hpp"
#include "RenderingContext.hpp"
#include "IDBSync.hpp" // RenderLayer 枚举定义
#include "Foundation/Log.h"
#include <QGuiApplication>
#include <QScopeGuard>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>
#include <QtCore/QMetaObject>
#include <QtCore/QTimer>
#include <iostream>
#include <memory>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <unordered_map>
#include <mutex>
#include <string>

// VTK includes
#include "vtkCommand.h"
#include "vtkOpenGLFramebufferObject.h"
#include "vtkOpenGLState.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkTextureObject.h"

// VTK高级场景对象
#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkConeSource.h"
#include "vtkCubeSource.h"
#include "vtkCylinderSource.h"
#include "vtkPolyDataAlgorithm.h"
#include "vtkFloatArray.h"
#include "vtkLookupTable.h"
#include "vtkMath.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkSphereSource.h"
#include "vtkTextActor.h"
#include "vtkTextProperty.h"
#include <vtkTimerLog.h>
#include "vtkTransform.h"

namespace {
using GeoPlatform::Rendering::RendererRole;
using AntialiasingFallback = VtkAntialiasingSettings::AntialiasingFallback;

bool supportsAntialiasingSettings(RendererRole role) {
    return role == RendererRole::Prepare || role == RendererRole::Preview;
}

struct FramebufferSamples {
    GLint geometrySamples = 0;
    GLint geometrySampleBuffers = 0;
    int vtkSamples = 0;
    GLint displaySamples = 0;
    GLenum geometryStatus = 0;
    GLenum displayStatus = 0;
    GLenum error = GL_NO_ERROR;

    bool complete() const {
        return geometryStatus == GL_FRAMEBUFFER_COMPLETE
            && displayStatus == GL_FRAMEBUFFER_COMPLETE
            && error == GL_NO_ERROR;
    }
};

FramebufferSamples inspectFramebuffers(vtkGenericOpenGLRenderWindow& window,
                                       QOpenGLExtraFunctions& gl, int samples) {
    FramebufferSamples result;
    // Start uses VTK's normal allocation and binds the geometry framebuffer.
    // Its color and depth attachments are rebuilt together when samples change.
    window.SetMultiSamples(samples);
    window.Start();
    result.geometryStatus = gl.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    gl.glGetIntegerv(GL_SAMPLES, &result.geometrySamples);
    gl.glGetIntegerv(GL_SAMPLE_BUFFERS, &result.geometrySampleBuffers);
    result.vtkSamples = window.GetRenderFramebuffer()->GetMultiSamples();

    auto* state = window.GetState();
    state->PushDrawFramebufferBinding();
    window.GetDisplayFramebuffer()->Bind(GL_DRAW_FRAMEBUFFER);
    result.displayStatus = gl.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    gl.glGetIntegerv(GL_SAMPLES, &result.displaySamples);
    state->PopDrawFramebufferBinding();
    window.End();

    result.error = gl.glGetError();
    if (samples > 0 && result.complete() && result.geometrySamples == samples
        && result.vtkSamples == samples && result.displaySamples == 0) {
        // Exercise VTK's own resolve before drawing. Its destination is the
        // VTK display framebuffer, never one of the Qt frame exchange textures.
        window.Frame();
        result.error = gl.glGetError();
    }
    return result;
}

bool envFlagEnabled(const char* name) {
    const char* value = std::getenv(name);
    if (!value) {
        return false;
    }

    const std::string text(value);
    return text != "0" && text != "false" && text != "FALSE" &&
           text != "off" && text != "OFF";
}
}

namespace {
// Capacity includes both active and retiring workers. Failed GPU work keeps its
// permit; never destroy a live QThread during static application teardown.
struct RenderLifetimes {
    std::mutex mutex;
    std::unordered_map<RenderThread*, std::shared_ptr<RenderThread>> workers;
    std::size_t reserved = 0;
    static constexpr std::size_t capacity = 32;
};
RenderLifetimes& renderLifetimes() { static auto* value = new RenderLifetimes; return *value; }
void collectFinishedRenderer(RenderThread* ptr) {
    // finished() is emitted just before the native thread fully exits.
    if (ptr->isRunning()) {
        QTimer::singleShot(1, qGuiApp, [ptr] { collectFinishedRenderer(ptr); });
        return;
    }
    std::shared_ptr<RenderThread> retired;
    auto& registry = renderLifetimes();
    {
        std::lock_guard lock(registry.mutex);
        auto it = registry.workers.find(ptr);
        if (it != registry.workers.end()) { retired = std::move(it->second); registry.workers.erase(it); }
    }
}
}
std::shared_ptr<RenderThread> RenderThread::create(
    const QSize& size, FPSMonitor* fpsMonitor,
    GeoPlatform::Rendering::RendererInstanceContext rendererContext,
    std::shared_ptr<IDocumentReadView> document) {
    std::shared_ptr<VtkAntialiasingSettings::WorkerAccess> antialiasing;
    if (supportsAntialiasingSettings(rendererContext.role)) {
        antialiasing = VtkAntialiasingSettings::workerAccess();
        if (!antialiasing) {
            LOG_ERROR("VTK Prepare/Preview requires GUI antialiasing preferences before starting the renderer");
            return {};
        }
    }
    auto& registry = renderLifetimes();
    std::unique_lock lock(registry.mutex);
    if (registry.workers.size() + registry.reserved >= RenderLifetimes::capacity) {
        LOG_ERROR("VTK renderer capacity exhausted; pending GPU resources are protected");
        return {};
    }
    auto thread = std::make_shared<RenderThread>(size, fpsMonitor, rendererContext, std::move(document));
    thread->m_antialiasing = std::move(antialiasing);
    ++registry.reserved;
    thread->m_capacityReserved = true;
    return thread;
}

bool RenderThread::adoptGraphics(QOpenGLContext* context, QOffscreenSurface* surface,
                                 std::shared_ptr<void> owner) {
    if (m_context || m_started.load() || m_cancelledBeforeStart || !context || !context->isValid() ||
        context->thread() != QThread::currentThread() || thread() != QThread::currentThread() ||
        !surface || !surface->isValid() || !owner) return false;
    m_context = context;
    m_surface = surface;
    m_surfaceOwner = std::move(owner);
    m_graphicsValid.store(true, std::memory_order_release);
    return true;
}

bool RenderThread::startRenderer() {
    if (!m_capacityReserved || !m_context || !m_surface || !m_surface->isValid() ||
        m_started.load() || m_cancelledBeforeStart || thread() != QThread::currentThread()) return false;
    auto& registry = renderLifetimes();
    {
        std::lock_guard lock(registry.mutex);
        registry.workers.emplace(this, shared_from_this());
        if (!m_context->moveToThread(this)) {
            registry.workers.erase(this);
            return false;
        }
        --registry.reserved;
        m_capacityReserved = false;
        m_started.store(true, std::memory_order_release);
    }
    QObject::connect(this, &QThread::finished, qGuiApp, [this] {
        collectFinishedRenderer(this);
    }, Qt::QueuedConnection);
    QObject::connect(qGuiApp, &QCoreApplication::aboutToQuit, this, &RenderThread::shutDown,
                     Qt::QueuedConnection);
    if (!moveToThread(this)) {
        m_graphicsValid.store(false, std::memory_order_release);
        LOG_ERROR("VTK could not transfer worker affinity; keeping the transferred context alive");
        return false;
    }
    QTimer::singleShot(2000, qGuiApp, [weak = weak_from_this()] {
        if (const auto worker = weak.lock(); worker && !worker->m_nativeStarted.load()) {
            worker->m_graphicsValid.store(false, std::memory_order_release);
            emit worker->renderingFailed(QStringLiteral("VTK native worker did not start"));
            worker->requestShutdown();
        }
    });
#ifdef GEOPLATFORM_VTK_FRAME_TESTS
    if (qEnvironmentVariableIsSet("GEOPLATFORM_TEST_DEFER_RENDER_WORKER_START")) return true;
#endif
    start();
    return true;
}

void RenderThread::requestShutdown() {
    m_frameExchange->stop();
    if (m_started.load(std::memory_order_acquire)) {
        if (!isFinished()) QMetaObject::invokeMethod(this, [this] {
            if (QThread::currentThread() == this) shutDown();
        }, Qt::QueuedConnection);
        return;
    }
    if (m_cancelledBeforeStart) return;
    Q_ASSERT(thread() == QThread::currentThread());
    m_cancelledBeforeStart = true;
    m_acceptRenderRequests.store(false, std::memory_order_release);
    m_graphicsValid.store(false, std::memory_order_release);
    delete std::exchange(m_context, nullptr);
    m_surface = nullptr;
    m_surfaceOwner.reset();
    m_document.reset();
    if (std::exchange(m_capacityReserved, false)) {
        auto& registry = renderLifetimes();
        std::lock_guard lock(registry.mutex);
        --registry.reserved;
    }
    if (qGuiApp && thread() != qGuiApp->thread()) moveToThread(qGuiApp->thread());
}

bool RenderThread::waitForShutdown(unsigned long waitMs) {
    if (!m_started.load(std::memory_order_acquire)) return m_cancelledBeforeStart;
    // wait() also returns true for a QThread that never started.
    return wait(waitMs) && m_nativeStarted.load(std::memory_order_acquire) && isFinished();
}

RenderThread::RenderThread(
    const QSize& size,
    FPSMonitor* fpsMonitor,
    GeoPlatform::Rendering::RendererInstanceContext rendererContext,
    std::shared_ptr<IDocumentReadView> document)
    : m_surface(nullptr),
      m_context(nullptr),
      m_size(size),
      m_vtkInitialized(false),
      m_isRendering(false),
      m_shutdownRequested(false),
      m_resizeTimer(nullptr),
      m_frameScheduler(this, [this] { return renderNext(); }),
      m_rendererContext(rendererContext),
      m_document(std::move(document)) { // 初始化FPS监控器指针
      m_renderingContext = m_renderingContext.withRendererRole(
        m_rendererContext.role);

    // 禁用VTK TimerLog以防止多线程崩溃
    vtkTimerLog::LoggingOff();

    // 初始化防抖定时器
    m_resizeTimer = new QTimer(this);
    m_resizeTimer->setSingleShot(true);
    connect(m_resizeTimer, &QTimer::timeout, this, &RenderThread::processPendingResizes);

    connect(this, &QThread::started, this, [this] {
        m_nativeStarted.store(true, std::memory_order_release);
        m_frameScheduler.start();
    }, Qt::DirectConnection);
};

RenderThread::~RenderThread() {
    if (!m_started.load() && !m_cancelledBeforeStart) requestShutdown();
    m_frameScheduler.stop();
    m_acceptRenderRequests.store(false, std::memory_order_release);

    // 确保线程已经停止
    // The lifetime registry releases its permit only after native thread exit.
    // A live worker may still own GPU leases and must never be terminated here.
    Q_ASSERT(!isRunning());

    if (m_resizeTimer) {
        m_resizeTimer->stop();
        delete m_resizeTimer;
        m_resizeTimer = nullptr;
    }

    // 清理FPS监控器（仅当拥有所有权时）


    // 清理VTK资源
    if (m_vtkWindow) {
        m_vtkWindow = nullptr;
    }
}

void RenderThread::handleEvent() {
    // Event handling removed - event adapter is no longer available
    // Events can be handled through other means if needed
}

void RenderThread::setFramePolicy(GeoPlatform::Rendering::FramePolicy policy) {
    m_frameScheduler.setPolicy(policy);
}

void RenderThread::setRenderingContext(const RenderingContext& context) {
    const RenderingContext effectiveContext =
        context.withRendererRole(m_rendererContext.role);
    LOG_DEBUG("RenderThread::setRenderingContext - CALLED on thread: {}", m_threadId.toStdString());
    LOG_INFO("  🔹 Mode: {}, LOD: {}, Wireframe: {}, Opacity: {}",
             static_cast<int>(effectiveContext.getMode()),
             effectiveContext.getLevelOfDetail().tessellationScale,
             effectiveContext.getMaterialOverride().wireframe ? "YES" : "NO",
             effectiveContext.getMaterialOverride().opacity);

    // 视觉模式与页面角色在渲染会话内合成，不修改共享 DB。
    m_renderingContext = effectiveContext;

    // 如果DBRenderAdapter已存在，更新它的上下文
    if (m_dbRenderAdapter) {
        // LOG_INFO("  🔄 Updating DBRenderAdapter context");
        m_dbRenderAdapter->setRenderingContext(m_renderingContext);
    } else {
        LOG_WARN("  DBRenderAdapter not yet initialized");
    }

    // 标记场景已变化，触发重新渲染
    markSceneChanged();
    LOG_DEBUG("RenderThread::setRenderingContext - COMPLETED for thread: {}", m_threadId.toStdString());
}

int RenderThread::getRealThreadId() const {
    // 返回真实的Qt线程ID
    // 注意：只有在线程运行时调用才有意义
    if (QThread::currentThread() == this) {
        // 在渲染线程内调用
        return static_cast<int>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    } else {
        // 在其他线程调用，返回这个线程对象的地址作为唯一标识
        // 这确保了稳定的标识符，即使线程还未启动
        return static_cast<int>(reinterpret_cast<quintptr>(this));
    }
}

void RenderThread::markSceneChanged() {
    requestRender();
}

void RenderThread::dispatchCommand(CommandFunction command) {
    if (!command ||
        !m_acceptRenderRequests.load(std::memory_order_acquire)) {
        return;
    }

    // 线程安全地添加命令到队列
    {
        QMutexLocker locker(&m_commandMutex);
        if (!m_acceptRenderRequests.load(std::memory_order_relaxed)) {
            return;
        }
        m_commandQueue.enqueue(command);
    }

    // Idle renderers have no frame handshake in flight. Wake one coalesced
    // frame so the command is consumed even when the viewport was stationary.
    requestRender();
}

void RenderThread::dispatchCommandSync(CommandFunction command) {
    if (!command || !m_vtkInitialized) {
        return;
    }

    // 确保在渲染线程上执行
    if (QThread::currentThread() != this) {
        LOG_WARN("dispatchCommandSync called from wrong thread!");
        return;
    }

    // 直接执行命令
    if (m_context && m_surface &&
        (!m_context->makeCurrent(m_surface) ||
         QOpenGLContext::currentContext() != m_context)) {
        LOG_ERROR("dispatchCommandSync: failed to make OpenGL context current");
        return;
    }

    command(m_vtkWindow, m_vtkUserData);
}

void RenderThread::requestPick(
    const GeoPlatform::Rendering::RenderPickRequest& request) {
    if (request.requestId == 0 ||
        !m_acceptRenderRequests.load(std::memory_order_acquire)) {
        return;
    }
    {
        QMutexLocker locker(&m_pickRequestMutex);
        m_pickRequests.enqueue(request);
    }
    // Pick must not depend on Qt Quick acquiring the previously published
    // frame. A blocking GUI caller cannot advance that presentation handshake.
    schedulePickTask();
}

void RenderThread::schedulePickTask() {
    if (!m_acceptRenderRequests.load(std::memory_order_acquire) ||
        m_renderingSuspended.load(std::memory_order_acquire)) {
        return;
    }
    bool expected = false;
    if (!m_pickTaskScheduled.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
        return;
    }
    if (!QMetaObject::invokeMethod(this, "processPickTask",
                                   Qt::QueuedConnection)) {
        m_pickTaskScheduled.store(false, std::memory_order_release);
    }
}

void RenderThread::processPickTask() {
    m_pickTaskScheduled.store(false, std::memory_order_release);
    if (!m_acceptRenderRequests.load(std::memory_order_acquire) ||
        m_renderingSuspended.load(std::memory_order_acquire) ||
        m_shutdownRequested || !m_vtkInitialized || !m_dbRenderAdapter ||
        !m_context || !m_surface || !m_context->isValid() ||
        !m_context->makeCurrent(m_surface) ||
        QOpenGLContext::currentContext() != m_context) {
        return;
    }

    // The render thread serializes this task with renderNext(). Apply queued
    // scene changes first so the synchronous result observes current DB state.
    m_dbRefreshPending |= m_dbRenderAdapter->processPendingUpdates();
    processCommands();
    processPickRequests();
}

void RenderThread::cancelPick(std::uint64_t requestId) {
    if (requestId == 0) {
        return;
    }
    QMutexLocker locker(&m_pickRequestMutex);
    bool removedQueuedRequest = false;
    for (auto it = m_pickRequests.begin(); it != m_pickRequests.end();) {
        if (it->requestId == requestId) {
            it = m_pickRequests.erase(it);
            removedQueuedRequest = true;
        } else {
            ++it;
        }
    }
    if (!removedQueuedRequest && m_inFlightPickRequest == requestId) {
        m_cancelledPickRequests.insert(requestId);
    }
}

void RenderThread::cancelAllPicks() {
    {
        QMutexLocker locker(&m_pickRequestMutex);
        m_pickRequests.clear();
        m_cancelledPickRequests.clear();
        if (m_inFlightPickRequest != 0) {
            m_cancelledPickRequests.insert(m_inFlightPickRequest);
        }
    }
}

void RenderThread::processCommands() {
    // 处理所有待执行的命令
    QMutexLocker locker(&m_commandMutex);

    while (!m_commandQueue.isEmpty() && !m_shutdownRequested) {
        auto command = m_commandQueue.dequeue();
        locker.unlock();

        // 检查关闭标志
        if (m_shutdownRequested) {
            return;
        }

        // 执行命令
        if (command && m_vtkWindow) {
            command(m_vtkWindow, m_vtkUserData);
        }

        locker.relock();
    }
}

bool RenderThread::hasPendingCommands() const {
    QMutexLocker locker(const_cast<QMutex*>(&m_commandMutex));
    return !m_commandQueue.isEmpty();
}

int RenderThread::getPendingCommandCount() const {
    QMutexLocker locker(const_cast<QMutex*>(&m_commandMutex));
    return m_commandQueue.size();
}

void RenderThread::requestRender() {
    if (m_acceptRenderRequests.load(std::memory_order_acquire))
        m_frameScheduler.requestFrame();
}

void RenderThread::onFrameAcquired() {
    wakeFrameProgress();
}
void RenderThread::wakeFrameProgress() {
    if (m_progressScheduled.exchange(true)) return;
    QMetaObject::invokeMethod(this, [this] {
        m_progressScheduled.store(false);
        pollFrameProgress();
    }, Qt::QueuedConnection);
}

GeoPlatform::Rendering::FrameAttempt RenderThread::renderNext() {
    using GeoPlatform::Rendering::FrameAttempt;
    if (m_exchangeFaulted || !m_acceptRenderRequests.load()) return FrameAttempt::Failed;
    if (m_renderingSuspended.load() || !m_frameExchange->canRender()) return FrameAttempt::Blocked;
    if (!m_context || !m_surface || !m_context->isValid() || !m_context->makeCurrent(m_surface)) {
        failFrameExchange(QStringLiteral("producer context unavailable"));
        if (!m_vtkInitialized && m_frameExchange->drained()) beginDrain();
        return FrameAttempt::Failed;
    }
    if (!ensureBufferGeneration(m_size)) {
        return m_exchangeFaulted ? FrameAttempt::Failed : FrameAttempt::Blocked;
    }
    auto reserved = m_frameExchange->reserveForRender();
    if (!reserved) return FrameAttempt::Blocked;
    m_renderOutput = nullptr;
    m_outputWritten = false;
    // An unused slot can be cancelled on every early return. Once a GPU write
    // has begun, only producer completion can make it safe to reclaim.
    const auto endOutput = qScopeGuard([this, frame = reserved->frame.frameId] {
        if (!m_outputWritten) m_frameExchange->cancelUnsubmitted(frame);
        m_renderOutput = nullptr;
        if (m_exchangeFaulted && !m_drainStarted) beginDrain();
    });
    for (auto& buffer : m_outputBuffers) if (buffer.id == reserved->bufferId) m_renderOutput = &buffer;
    if (!m_renderOutput) {
        failFrameExchange(QStringLiteral("reserved output buffer is missing"));
        return FrameAttempt::Failed;
    }
    m_renderOutput->frameId = reserved->frame.frameId;
    m_renderOutput->sceneSyncStartedNs = 0;
#ifdef GEOPLATFORM_VTK_FRAME_TESTS
    if (m_testFault == TestFault::BeforeSubmission) {
        failFrameExchange(QStringLiteral("test: producer context unavailable after reservation"));
        return FrameAttempt::Failed;
    }
#endif
    if (envFlagEnabled("GEOPLATFORM_TRACE_FRAME_HANDOFF") && m_renderOutput->frameId <= 40)
        LOG_INFO("FrameTrace produce-begin role={} id={}", static_cast<int>(m_rendererContext.role), m_renderOutput->frameId);

    QMutexLocker renderLocker(&m_renderMutex);

    if (m_shutdownRequested) {
        LOG_DEBUG("Shutdown requested, skipping renderNext");
        failFrameExchange(QStringLiteral("VTK shutdown interrupted a reserved frame"));
        return FrameAttempt::Failed;
    }

    m_isRendering = true;
    renderLocker.unlock();

    // 确保OpenGL上下文
    if (m_context && m_surface) {
        // 检查上下文是否有效
        if (!m_context->isValid()) {
            LOG_WARN("OpenGL context is invalid in renderNext, skipping render");
            renderLocker.relock();
            m_isRendering = false;
            m_renderCondition.wakeAll();
            failFrameExchange(QStringLiteral("producer context unavailable"));
            return FrameAttempt::Failed;
        }

        if (!m_context->makeCurrent(m_surface) ||
            QOpenGLContext::currentContext() != m_context) {
            const auto format = m_context->format();
            LOG_ERROR("RenderThread: failed to make OpenGL context current (surfaceValid={}, contextValid={}, version={}.{}, profile={})",
                      m_surface->isValid(), m_context->isValid(),
                      format.majorVersion(), format.minorVersion(),
                      static_cast<int>(format.profile()));
            renderLocker.relock();
            m_isRendering = false;
            m_renderCondition.wakeAll();
            failFrameExchange(QStringLiteral("producer context unavailable"));
            return FrameAttempt::Failed;
        }
    } else {
        LOG_DEBUG("No context or surface available, skipping render");
        renderLocker.relock();
        m_isRendering = false;
        m_renderCondition.wakeAll();
        failFrameExchange(QStringLiteral("producer context unavailable"));
        return FrameAttempt::Failed;
    }

    // ★★★ 帧准备状态：检查是否有待处理的耗时操作 ★★★
    // 只有在有待处理更新或命令时才设置 Loading 状态
    bool hasPendingWork = false;
    bool hasPendingUpdates = false;
    bool hasPendingCmds = false;

    if (m_dbRenderAdapter) {
        hasPendingUpdates = m_dbRenderAdapter->hasPendingUpdates();
    }
    hasPendingCmds = hasPendingCommands();
    hasPendingWork = hasPendingUpdates || hasPendingCmds;

    // 只在有待处理工作时才通知 QML 层显示 Loading
    if (hasPendingWork) {
        m_frameReady.store(false);
        emit framePreparationStarted();
        // LOG_DEBUG("🔄 Frame preparation started - pendingUpdates: {}, pendingCommands: {}",
        //          hasPendingUpdates, hasPendingCmds);
    }

    auto frameStartTime = std::chrono::high_resolution_clock::now();
    const auto sceneSyncStartedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    // 处理DBRenderAdapter的待更新队列（与渲染循环同步）
    // 这里可能包含耗时的模型几何同步（大模型加载时需要数秒）。
    if (m_dbRenderAdapter) {
        m_dbRefreshPending |= m_dbRenderAdapter->processPendingUpdates();
    }

    // 处理命令队列（在渲染前执行）
    // ⚠️ 这里可能包含耗时的 VTK 操作
    processCommands();
    if (m_dbRenderAdapter && !m_dbRenderAdapter->hasPendingUpdates())
        m_renderOutput->sceneSyncStartedNs = sceneSyncStartedNs;

    // ★★★ 检测帧准备耗时（包含 processPendingUpdates + processCommands）★★★
    auto afterCommandsTime = std::chrono::high_resolution_clock::now();
    auto commandsDuration = std::chrono::duration_cast<std::chrono::milliseconds>(afterCommandsTime - frameStartTime).count();
    if (commandsDuration > 100) {
        LOG_WARN("🐢 SLOW FRAME DETECTED: Commands/Updates took {}ms", commandsDuration);
    }

    // 如果之前设置了 Loading 状态，现在恢复
    if (hasPendingWork) {
        m_frameReady.store(true);
        emit framePreparationFinished();
        // LOG_DEBUG("✅ Frame preparation finished - took {}ms", commandsDuration);
    }

    // 1. 初始化VTK (不需要Qt FBO)
    if (!m_vtkInitialized) {
        initializeVTK();
        // Initialization queues camera binding and scene setup. Apply them
        // before the first frame can be published with VTK's default camera.
        if (m_vtkInitialized) {
            processCommands();
        }
    }

    // 2. VTK未初始化 - 发送错误纹理ID，但保持循环
    if (!m_vtkInitialized) {
        failFrameExchange(QStringLiteral("VTK initialization failed"));
        renderLocker.relock();
        m_isRendering = false;
        m_renderCondition.wakeAll();
        return FrameAttempt::Failed;
    }

    renderVTKAndGetTexture();

    if (m_exchangeFaulted) {
        renderLocker.relock();
        m_isRendering = false;
        m_renderCondition.wakeAll();
        return FrameAttempt::Failed;
    }
    processCommands();

    // Session-owned capability path. Requests are explicit and scoped to this
    // View; the render thread has no dependency on global interaction state.
    processPickRequests();

    // 4. 渲染完成，更新状态
    renderLocker.relock();
    m_isRendering = false;
    m_renderCondition.wakeAll();
    return m_exchangeFaulted ? FrameAttempt::Failed : FrameAttempt::Submitted;
}

void RenderThread::processPickRequests() {
    if (!m_dbRenderAdapter) {
        return;
    }

    GeoPlatform::Rendering::RenderPickRequest request;
    bool hasRequest = false;
    bool hasMoreRequests = false;
    {
        QMutexLocker locker(&m_pickRequestMutex);
        while (!m_pickRequests.isEmpty()) {
            request = m_pickRequests.dequeue();
            if (m_cancelledPickRequests.remove(request.requestId)) {
                continue;
            }
            hasRequest = true;
            m_inFlightPickRequest = request.requestId;
            break;
        }
        hasMoreRequests = !m_pickRequests.isEmpty();
    }

    if (!hasRequest) {
        return;
    }

    const int width = std::max(1, m_size.width());
    const int height = std::max(1, m_size.height());
    const QPoint mousePos{
        std::clamp(static_cast<int>(request.normalizedPosition.x() * width),
                   0, width - 1),
        std::clamp(static_cast<int>(request.normalizedPosition.y() * height),
                   0, height - 1)};
    const auto pickStart = std::chrono::steady_clock::now();
    const VtkPickResult legacy =
        m_dbRenderAdapter->executePick(mousePos, m_size, request.detail);
    const auto pickMicros = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - pickStart).count();
    if (pickMicros > 50000) {
        LOG_WARN("VTK Pick took {}us at ({}, {})", pickMicros,
                 mousePos.x(), mousePos.y());
    } else if (pickMicros > 2000) {
        LOG_DEBUG("VTK Pick took {}us at ({}, {})", pickMicros,
                  mousePos.x(), mousePos.y());
    }

    GeoPlatform::Rendering::RenderPickResult result;
    result.requestId = request.requestId;
    result.windowId = m_rendererContext.windowId;
    result.status = legacy.valid
        ? GeoPlatform::Rendering::PickStatus::Hit
        : GeoPlatform::Rendering::PickStatus::Miss;
    if (legacy.valid) {
        result.payload.objectId = legacy.dbId;
        if (legacy.partId.isValid()) {
            result.payload.partId = legacy.partId;
        }
        if (legacy.isWidget && legacy.widgetPartId >= 0) {
            result.payload.subTarget =
                static_cast<std::uint32_t>(legacy.widgetPartId);
        }
        if (request.detail != GeoPlatform::Rendering::PickDetail::Object) {
            result.payload.worldPosition = legacy.worldPosition;
        }
        if (request.detail == GeoPlatform::Rendering::PickDetail::Primitive) {
            if (legacy.cellId >= 0) {
                result.payload.primitiveIndex =
                    static_cast<std::uint64_t>(legacy.cellId);
            }
            if (legacy.pointId >= 0) {
                result.payload.vertexIndex =
                    static_cast<std::uint64_t>(legacy.pointId);
            }
            if (legacy.hasCellTriangle) {
                result.payload.primitiveTriangle =
                    GeoPlatform::Rendering::PickTriangle{
                        legacy.cellV0, legacy.cellV1, legacy.cellV2};
            }
        }
    }

    bool cancelled = false;
    {
        QMutexLocker locker(&m_pickRequestMutex);
        cancelled = m_cancelledPickRequests.remove(request.requestId);
        if (m_inFlightPickRequest == request.requestId) {
            m_inFlightPickRequest = 0;
        }
    }
    if (!cancelled) {
        emit pickCompleted(result);
    }

    if (hasMoreRequests) {
        schedulePickTask();
    }
}

void RenderThread::setRenderingSuspended(bool suspended) {
    if (suspended) {
        cancelAllPicks();
    }
    const bool previous = m_renderingSuspended.exchange(
        suspended, std::memory_order_acq_rel);
    if (previous == suspended) {
        return;
    }

    if (m_dbRenderAdapter) {
        m_dbRenderAdapter->setSuspended(suspended);
    }

    m_frameScheduler.setSuspended(suspended);
}

void RenderThread::initializeVTK() {
    LOG_RENDER("Initializing VTK render thread");
    SCOPED_TIMER("VTK Initialization");

    if (!m_context || !m_surface || !m_context->isValid() || !m_surface->isValid() ||
        QOpenGLContext::currentContext() != m_context) {
        LOG_ERROR("Cannot initialize VTK: OpenGL context is not current and valid");
        m_vtkInitialized = false;
        return;
    }

    const auto contextFormat = m_context->format();
    if (contextFormat.majorVersion() < 3 ||
        (contextFormat.majorVersion() == 3 && contextFormat.minorVersion() < 2)) {
        LOG_ERROR("Cannot initialize VTK: OpenGL {}.{} is below the required 3.2",
                  contextFormat.majorVersion(), contextFormat.minorVersion());
        m_vtkInitialized = false;
        return;
    }
    LOG_INFO("Initializing VTK with current OpenGL context version={}.{} profile={}",
             contextFormat.majorVersion(), contextFormat.minorVersion(),
             static_cast<int>(contextFormat.profile()));

    try {
        // 0. 禁用VTK TimerLog以防止多线程崩溃
        vtkTimerLog::LoggingOff();
        LOG_DEBUG("VTK TimerLog disabled");

        // 1. 创建VTK渲染窗口
        m_vtkWindow = vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New();
        // Start single-sampled until the render thread validates the preference.
        m_vtkWindow->SetMultiSamples(0);
        // 🔧 Depth Peeling 配置：启用 Alpha Bit Planes（透明渲染必需）
        m_vtkWindow->SetAlphaBitPlanes(1);
        // 🔧 CRITICAL FIX: Enable off-screen buffers for headless rendering
        // This fixes the contradiction between SetUseOffScreenBuffers(false) and SetShowWindow(false)
        m_vtkWindow->SetUseOffScreenBuffers(true); // Enable for headless rendering

        m_vtkWindow->SetForceMaximumHardwareLineWidth(1);
        m_vtkWindow->SetReadyForRendering(true); // 官方设为true
        m_vtkWindow->SetFrameBlitModeToNoBlit();

        // 🔧 设置多层渲染支持 - 支持 DEBUG层(4) + 1 = 5层
        m_vtkWindow->SetNumberOfLayers(5);
        LOG_DEBUG("VTK RenderWindow configured for multi-layer rendering (5 layers)");

        // Cocoa-backed VTK resolves OpenGL symbols through its native dlsym
        // path when no loader is supplied. Keep the Qt resolver for platforms
        // where the window system requires an explicit getProcAddress hook.
#ifndef Q_OS_MACOS
        auto loadFunc = [](void*, const char* name) -> vtkOpenGLRenderWindow::VTKOpenGLAPIProc {
            if (auto context = QOpenGLContext::currentContext()) {
                if (auto* symbol = context->getProcAddress(name)) {
                    return symbol;
                }
            }
            return nullptr;
        };
        m_vtkWindow->SetOpenGLSymbolLoader(loadFunc, nullptr);
#endif

        // 3. 关键设置
        m_vtkWindow->SetOwnContext(false); // 使用Qt的上下文
        m_vtkWindow->SetSize(m_size.width(), m_size.height());

        // 4. 添加VTK事件观察者 (使用成员函数模板)
        m_vtkObserverIds.push_back(m_vtkWindow->AddObserver(vtkCommand::WindowMakeCurrentEvent, this, &RenderThread::renderWindowEventHandler));
        m_vtkObserverIds.push_back(m_vtkWindow->AddObserver(vtkCommand::WindowIsCurrentEvent, this, &RenderThread::renderWindowEventHandler));
        m_vtkObserverIds.push_back(m_vtkWindow->AddObserver(vtkCommand::WindowFrameEvent, this, &RenderThread::renderWindowEventHandler));

        // 5. 初始化OpenGL (参考官方实现)
        m_vtkWindow->OpenGLInitContext();

        // 5. 设置OpenGL状态 (参考官方实现)
        auto ostate = m_vtkWindow->GetState();
        ostate->Reset();
        // ⚠️ 测试：注释掉 GL_LEQUAL 设置，使用 VTK 默认值
        // ostate->vtkglDepthFunc(GL_LEQUAL);  // Qt默认GL_LESS, VTK需要GL_LEQUAL
        ostate->vtkglEnable(GL_DEPTH_TEST); // 启用深度测试

        // 6. 创建基本渲染器
        m_renderer = vtkSmartPointer<vtkRenderer>::New();
        if (!m_renderer) {
            LOG_ERROR("Failed to create VTK renderer - 3D rendering will be disabled");
            m_vtkInitialized = false;
            return; // 优雅退出，不崩溃程序
        }

        if (m_antialiasing) {
            m_antialiasing->subscribe(this, [this] {
                m_antialiasingDirty = true;
                requestRender();
            });
        }
        // m_renderer->SetUseSSAO(true);          // 启用屏幕空间环境光遮蔽（暂不开启）

        // Depth peeling adds extra passes and is unnecessary for the normal
        // opaque editing path. Transparent-heavy views can opt in explicitly.
        const bool useDepthPeeling = envFlagEnabled("GEOPLATFORM_ENABLE_DEPTH_PEELING");
        m_renderer->SetUseDepthPeeling(useDepthPeeling);
        m_renderer->SetMaximumNumberOfPeels(4);
        m_renderer->SetOcclusionRatio(0.0);
        LOG_INFO("RenderThread: depth peeling {}", useDepthPeeling ? "enabled" : "disabled");

        // 背景设置已移至 Layer 0 渲染器（VTK 只显示 Layer 0 的背景）
        // 此渲染器现在是 Layer 1，设置透明背景
        m_renderer->SetBackground(0, 0, 0);
        m_renderer->SetBackgroundAlpha(0);

        // 设置默认相机（Z-up坐标系）
        auto camera = m_renderer->GetActiveCamera();
        camera->SetPosition(10, 10, 10); // 从右后上方看向原点（与CameraDB保持一致）
        camera->SetFocalPoint(0, 0, 0);
        camera->SetViewUp(0, 0, 1); // Z轴向上
        m_renderer->ResetCamera();

        // 禁用 VTK 自动灯光创建，场景中没有任何灯光
        m_renderer->AutomaticLightCreationOff();
        m_renderer->RemoveAllLights();

        // 初始化所有层级渲染器（包括将主渲染器添加到窗口）
        initializeLayerRenderers();

        // 初始化DB渲染适配器
        m_dbRenderAdapter = std::make_shared<DBRenderAdapter>(
            shared_from_this(), m_rendererContext, m_document);
        m_dbRenderAdapter->setRenderer(m_renderer);
        m_dbRenderAdapter->setSuspended(
            m_renderingSuspended.load(std::memory_order_acquire));

        // 每个渲染会话都必须安装自己的页面角色样式；threadId 只是调试名。
        m_dbRenderAdapter->setRenderingContext(m_renderingContext);

        m_dbRenderAdapter->initialize();

        m_vtkInitialized = true;
        // LOG_INFO("VTK initialized successfully - Renderer ready");
        LOG_RENDER("VTK window size: {}x{}", m_size.width(), m_size.height());

        LOG_DEBUG("VTK initialization completed successfully");

        emit vtkInitialized(m_vtkWindow);
    } catch (const std::exception& e) {
        QString errorMsg = QString("VTK initialization failed - %1. 3D rendering is disabled.").arg(e.what());
        LOG_ERROR("{}", errorMsg.toStdString());
        m_vtkInitialized = false;

        // 优雅降级：禁用3D渲染但不崩溃程序
        // VTK初始化失败，程序将以有限功能模式运行
    }
}

bool RenderThread::renderWithAntialiasing() {
    const auto render = [this] {
        if (m_geometrySamples > 0) {
            m_vtkWindow->GetState()->vtkglEnable(GL_MULTISAMPLE);
        }
        m_vtkWindow->SetReadyForRendering(true);
        m_vtkWindow->Render();
        m_vtkWindow->SetReadyForRendering(false);
    };
    const bool preferenceChanged = m_antialiasingDirty;
    const bool sizeChanged = m_antialiasingSize != m_size;
    // The hardware selector temporarily renders without MSAA and restores
    // the window setting. Recheck its re-created storage before publishing.
    if (!m_antialiasing
        || (!preferenceChanged && !sizeChanged
            && m_vtkWindow->GetRenderFramebuffer()->GetMultiSamples() == m_geometrySamples)) {
        render();
        return true;
    }

    auto& gl = *m_context->extraFunctions();
    auto* state = m_vtkWindow->GetState();
    const auto preference = m_antialiasing->preference();
    const int requested = preference.enabled && preference.type == VtkAntialiasingSettings::Msaa
        ? preference.samples : 0;
    VtkAntialiasingSettings::AntialiasingResult effective;
    effective.fxaa = preference.enabled;
    GLint maxSamples = 0;
    GLint maxColorSamples = 0;
    GLint maxDepthSamples = 0;
    FramebufferSamples buffers;
    const char* role = rendererRole() == RendererRole::Prepare ? "Prepare" : "Preview";

    if (requested > 0) {
        gl.glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
        gl.glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &maxColorSamples);
        gl.glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &maxDepthSamples);
        if (m_renderer->GetUseDepthPeeling()) {
            effective.fallback = AntialiasingFallback::DepthPeeling;
        } else if (requested > std::min({maxSamples, maxColorSamples, maxDepthSamples})) {
            effective.fallback = AntialiasingFallback::SampleCount;
        } else {
            state->vtkglEnable(GL_MULTISAMPLE);
            buffers = inspectFramebuffers(*m_vtkWindow, gl, requested);
            if (buffers.complete() && buffers.geometrySamples == requested
                && buffers.geometrySampleBuffers > 0 && buffers.vtkSamples == requested
                && buffers.displaySamples == 0) {
                effective.fxaa = false;
                effective.samples = buffers.geometrySamples;
            } else {
                effective.fallback = buffers.complete() && buffers.geometrySamples > 0
                    && buffers.geometrySamples != requested
                    ? AntialiasingFallback::SampleCount : AntialiasingFallback::Framebuffer;
                LOG_WARN("VTK {} MSAA probe requested={} glSamples={} sampleBuffers={} vtkSamples={} "
                         "displaySamples={} geometryStatus={:#x} displayStatus={:#x} glError={:#x}",
                         role, requested, buffers.geometrySamples, buffers.geometrySampleBuffers,
                         buffers.vtkSamples, buffers.displaySamples, buffers.geometryStatus,
                         buffers.displayStatus, buffers.error);
            }
        }
    }
    if (effective.samples == 0) {
        buffers = inspectFramebuffers(*m_vtkWindow, gl, 0);
        if (!buffers.complete() || buffers.geometrySamples != 0 || buffers.displaySamples != 0) {
            LOG_ERROR("VTK {} single-sample framebuffer geometryStatus={:#x} displayStatus={:#x} "
                      "geometrySamples={} displaySamples={} glError={:#x}",
                      role, buffers.geometryStatus, buffers.displayStatus, buffers.geometrySamples,
                      buffers.displaySamples, buffers.error);
            failFrameExchange(QStringLiteral("VTK single-sample framebuffer unavailable"));
            return false;
        }
    }
    m_renderer->SetUseFXAA(effective.fxaa);
    const bool samplesChanged = m_geometrySamples != effective.samples;
    m_geometrySamples = effective.samples;
    m_antialiasingSize = m_size;
    m_antialiasingDirty = false;
    render();
    if (preferenceChanged || sizeChanged || samplesChanged) {
        LOG_INFO("VTK {} AA mode={} requestedMSAA={} glSamples={} sampleBuffers={} vtkSamples={} "
                 "displaySamples={} maxSamples={} maxColorSamples={} maxDepthSamples={} "
                 "size={}x{} fallback={}",
                 role, m_renderer->GetUseFXAA() ? "FXAA" : effective.samples > 0 ? "MSAA" : "Off",
                 requested, buffers.geometrySamples, buffers.geometrySampleBuffers, buffers.vtkSamples,
                 buffers.displaySamples, maxSamples, maxColorSamples, maxDepthSamples,
                 m_size.width(), m_size.height(),
                 effective.fallback == AntialiasingFallback::None ? "none" :
                 effective.fallback == AntialiasingFallback::DepthPeeling ? "depth-peeling" :
                 effective.fallback == AntialiasingFallback::SampleCount ? "sample-count" :
                 "framebuffer-or-resolve");
        m_antialiasing->report(rendererRole(), preference.revision, effective);
    }
    return true;
}

void RenderThread::renderVTK() {
    if (!m_vtkWindow || !m_vtkInitialized) {
        return;
    }

    try {
        if (m_dbRenderAdapter) {
            m_dbRenderAdapter->applyRenderingContextBeforeRender();
            m_dbRenderAdapter->synchronizeViewBeforeRender();
        }
        // VTK渲染到当前绑定的FBO (m_renderFbo)
        m_vtkWindow->SetReadyForRendering(true);
        m_vtkWindow->Render();
        m_vtkWindow->SetReadyForRendering(false);
    } catch (const std::exception& e) {
        std::cerr << "VTK render error: " << e.what() << std::endl;
    }
}

void RenderThread::renderVTKAndGetTexture() {
    if (!m_vtkWindow || !m_vtkInitialized) {
        LOG_WARN_THROTTLED(RenderConstants::LOG_THROTTLE_MS, "VTK not initialized, skipping render");
        failFrameExchange(QStringLiteral("VTK frame failed"));
        return;
    }

    // 动画已移除

    // 🔧 确保双缓冲已初始化
    if (!m_renderOutput) return;

    auto ostate = m_vtkWindow->GetState();
    ostate->Reset();
    ostate->Push();
    // ⚠️ 测试：注释掉 GL_LEQUAL 设置，使用 VTK 默认值
    // ostate->vtkglDepthFunc(GL_LEQUAL); // Qt默认GL_LESS, VTK需要GL_LEQUAL

    // 2.5 在渲染前应用渲染上下文
    // 确保所有ContextualDBSync使用正确的渲染模式
    if (m_dbRenderAdapter) {
        m_dbRenderAdapter->applyRenderingContextBeforeRender();
        m_dbRenderAdapter->synchronizeViewBeforeRender();
    }

    try {
        // 3. VTK渲染到自己的FBO (完全参考QQuickVTKItem方法)
        if (!renderWithAntialiasing()) {
            ostate->Pop();
            return;
        }

        // ★★★ 关键修复：强制刷新OpenGL命令队列 ★★★
        // 这解决了VTK和QML之间的渲染同步问题
        if (!m_context->makeCurrent(m_surface)) {
            failFrameExchange(QStringLiteral("VTK lost producer context")); return;
        }
        if (!blitVTKToBackBuffer()) { ostate->Pop(); return; }
        auto* gl = m_context->extraFunctions();
        m_renderOutput->producerFence = gl->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!m_renderOutput->producerFence) {
            failFrameExchange(QStringLiteral("producer fence creation failed")); return;
        }
        gl->glFlush();
        if (envFlagEnabled("GEOPLATFORM_TRACE_FRAME_HANDOFF") && m_renderOutput->frameId <= 40)
            LOG_INFO("FrameTrace produce-submitted role={} id={}", static_cast<int>(m_rendererContext.role), m_renderOutput->frameId);
        m_renderOutput->submittedAt = std::chrono::steady_clock::now();
        m_renderOutput->tracePollCount = 0;
        if (m_frameExchange->markSubmitted(m_renderOutput->frameId, m_dbRefreshPending,
                                           m_renderOutput->sceneSyncStartedNs))
            m_dbRefreshPending = false;
        m_lastTextureId = m_renderOutput->fbo->texture();
        m_lastValidTextureId.store(m_lastTextureId);
        armFramePoll(0);
    } catch (const std::exception& e) {
        m_lastTextureId = 0;
        LOG_ERROR("VTK render error: {}", e.what());
        failFrameExchange(QStringLiteral("VTK frame failed"));
    }

    // 6. 恢复OpenGL状态
    ostate->Pop();
}

void RenderThread::createErrorTexture() {
    // TODO: 实现错误纹理创建 (用于VTK初始化失败时的红色纹理)
    // 当前使用清屏红色背景作为错误指示
}

// VTK事件处理器
// (参考QVTKRenderWindowAdapter::QVTKInternals::renderWindowEventHandler)

void RenderThread::renderWindowEventHandler(vtkObject*, unsigned long eventid, void* callData) {
    switch (eventid) {
        case vtkCommand::WindowMakeCurrentEvent:
            // VTK请求设置当前上下文
            if (m_context && m_surface) {
                m_context->makeCurrent(m_surface);
            }
            break;

        case vtkCommand::WindowIsCurrentEvent:
            // VTK查询当前上下文状态
            if (callData) {
                bool& cstatus = *reinterpret_cast<bool*>(callData);
                if (m_context && m_surface) {
                    auto currentContext = QOpenGLContext::currentContext();
                    cstatus = (currentContext == m_context && currentContext->surface() == m_surface);
                } else {
                    cstatus = false;
                }
            }
            break;

        case vtkCommand::WindowFrameEvent:
            // 帧事件 - 可以用于同步或清理
            break;

        default:
            break;
    }
}

void RenderThread::stopRendering() {
    m_frameScheduler.stop();
    m_acceptRenderRequests.store(false, std::memory_order_release);

    // 设置停止渲染标记（不要强行改写 m_isRendering，交由渲染线程自然收尾）
    {
        QMutexLocker locker(&m_renderMutex);
        m_shutdownRequested = true;
        m_renderCondition.wakeAll();
    }

    // 清理命令队列
    {
        QMutexLocker cmdLocker(&m_commandMutex);
        m_commandQueue.clear();
    }

    // 等待当前渲染完成（带超时，防止析构阶段死锁）
    QMutexLocker locker(&m_renderMutex);
    int waitCount = 0;
    while (m_isRendering && waitCount < RenderConstants::MAX_SHUTDOWN_WAIT_COUNT) {
        m_renderCondition.wait(&m_renderMutex, RenderConstants::RENDER_WAIT_TIMEOUT_MS);
        waitCount++;
    }
    if (m_isRendering) {
        LOG_WARN("Timeout waiting for render to complete in stopRendering");
    }
}

void RenderThread::cleanupDBAdapter() {
    // 检查是否已经在关闭过程中
    if (m_shutdownRequested) {
        LOG_INFO("Shutdown already requested, skipping cleanupDBAdapter");
        return;
    }

    // 确保在正确的线程和OpenGL上下文中清理
    if (m_context && m_surface) {
        // 检查上下文是否仍然有效
        if (m_context->isValid()) {
            m_context->makeCurrent(m_surface);
        } else {
            LOG_WARN("OpenGL context is invalid, skipping makeCurrent in cleanupDBAdapter");
        }
    }

    // 清理DB渲染适配器
    if (m_dbRenderAdapter) {
        m_dbRenderAdapter->shutdown();
        m_dbRenderAdapter.reset();
    }

    // 如果上下文有效，释放当前上下文
    if (m_context && m_context->isValid()) {
        m_context->doneCurrent();
    }
}

void RenderThread::shutDown() {
    if (!m_drainStarted) { beginDrain(); return; }
    if (!m_frameExchange->drained()) { armFramePoll(); return; }

    m_frameScheduler.stop();
    m_acceptRenderRequests.store(false, std::memory_order_release);
    cancelAllPicks();

    bool shutdownAlreadyRequested = false;
    {
        QMutexLocker renderLocker(&m_renderMutex);
        shutdownAlreadyRequested = m_shutdownRequested;
        m_shutdownRequested = true;
        m_renderCondition.wakeAll(); // 唤醒可能等待的线程
    }

    // Always discard queued closures, including the path where stopRendering()
    // set the shutdown flag before this complete teardown entry point runs.
    {
        QMutexLocker commandLocker(&m_commandMutex);
        m_commandQueue.clear();
    }

    if (shutdownAlreadyRequested) {
        LOG_INFO("Shutdown already in progress; command queue cleared");
        return;
    }

    LOG_INFO("RenderThread shutDown initiated");

    // 等待当前渲染完成（添加超时避免死锁）
    {
        QMutexLocker renderLocker(&m_renderMutex);
        int waitCount = 0;
        while (m_isRendering && waitCount < RenderConstants::MAX_RENDER_WAIT_COUNT) // 最多等待5秒
        {
            m_renderCondition.wait(&m_renderMutex, RenderConstants::RENDER_WAIT_TIMEOUT_MS); // 每次等待100ms
            waitCount++;
        }
        if (m_isRendering) {
            LOG_WARN("Timeout waiting for render to complete in shutDown");
        }
    }

    // 停止防抖定时器
    if (m_resizeTimer) {
        m_resizeTimer->stop();
        delete m_resizeTimer;
        m_resizeTimer = nullptr;
    }

    // 清理尺寸变化队列
    {
        QMutexLocker resizeLocker(&m_resizeMutex);
        m_pendingResizes.clear();
    }

    const bool onRenderThread = QThread::currentThread() == this;
    bool graphicsCleanupAvailable = false;
    if (onRenderThread && m_context && m_surface && m_context->isValid()) {
        graphicsCleanupAvailable =
            m_context->makeCurrent(m_surface) &&
            QOpenGLContext::currentContext() == m_context;
    }

    if (graphicsCleanupAvailable) {
        cleanupDoubleBuffers();
    } else {
        LOG_WARN("OpenGL context is unavailable in shutDown, skipping native graphics cleanup");
    }

    // These lifecycle edges must always be removed, including context-loss and
    // off-thread shutdown paths. Only DBSync native cleanup depends on GL.
    if (m_dbRenderAdapter) {
        m_dbRenderAdapter->shutdown(graphicsCleanupAvailable);
        m_dbRenderAdapter.reset();
    }

    // Cleanup VTK objects
    if (m_vtkWindow) {
        // 只有在渲染线程中且上下文有效时才清理VTK资源
        if (graphicsCleanupAvailable) {
            // 移除VTK事件观察者
            for (unsigned long observerId : m_vtkObserverIds) {
                m_vtkWindow->RemoveObserver(observerId);
            }
            m_vtkObserverIds.clear();

            m_vtkWindow->GetRenderers()->InitTraversal();
            while (auto renderer = m_vtkWindow->GetRenderers()->GetNextItem()) {
                renderer->ReleaseGraphicsResources(m_vtkWindow);
            }
            m_vtkWindow->ReleaseGraphicsResources(m_vtkWindow);
        } else {
            LOG_INFO("Not in render thread or context invalid, skipping VTK graphics resource cleanup");
            // 仍然清理观察者
            for (unsigned long observerId : m_vtkObserverIds) {
                m_vtkWindow->RemoveObserver(observerId);
            }
            m_vtkObserverIds.clear();
        }

        m_vtkWindow = nullptr;
    }
    m_vtkUserData = nullptr;

    // Cleanup Qt objects - 只在渲染线程中进行
    if (onRenderThread) {
        if (m_context) {
            if (m_context->isValid()) {
                m_context->doneCurrent();
            }
            delete m_context;
            m_context = nullptr;
        }

        // schedule this to be deleted only after we're done cleaning up
        if (m_surface) {
            // Surface destruction belongs to its GUI-thread shared owner.
            m_surface = nullptr;
        }
    } else {
        LOG_INFO("Not in render thread, skipping Qt object cleanup");
        // 只是将指针置空，避免在错误的线程删除对象
        m_context = nullptr;
        m_surface = nullptr;
    }

    // 标记VTK未初始化
    m_surfaceOwner.reset();
    if (m_framePollTimer) { m_framePollTimer->stop(); delete m_framePollTimer; m_framePollTimer = nullptr; }
    m_vtkInitialized = false;

    // Stop event processing
    // 注意：不再调用 exit() 或 moveToThread()
    // 这些操作会在析构函数中安全地处理

    // 请求线程退出（但不强制）
    if (QThread::currentThread() == this) {
        quit();
    }

    LOG_INFO("RenderThread shutDown completed");
}

void RenderThread::resizeFBO(const QSize& newSize) {
    // Always replace older requests, including a drag back to active size.
    m_requestedSize = newSize;
    if (newSize != m_failedResizeSize) m_failedResizeSize = {};
    QMutexLocker resizeLocker(&m_resizeMutex);

    // 清空之前的尺寸请求，只保留最新的
    m_pendingResizes.clear();
    m_pendingResizes.enqueue(newSize);

    // 重新启动防抖定时器 (100ms延迟)
    if (m_resizeTimer) {
        m_resizeTimer->stop();
        m_resizeTimer->start(RenderConstants::RESIZE_TIMER_DELAY_MS);
    }
}

void RenderThread::processPendingResizes() {
    QSize latestSize;
    {
        QMutexLocker resizeLocker(&m_resizeMutex);
        if (m_pendingResizes.isEmpty()) {
            return;
        }

        // 获取最新的尺寸请求并释放锁，避免后续 OpenGL 操作阻塞事件入队。
        latestSize = m_pendingResizes.last();
        m_pendingResizes.clear();
    }

    applySizeChange(latestSize);
}

void RenderThread::applySizeChange(const QSize& newSize) {
    QMutexLocker renderLocker(&m_renderMutex);

    // 关闭过程中直接忽略 resize。
    if (m_shutdownRequested || m_exchangeFaulted) {
        return;
    }

    // 运行期避免主动等待：若与当前渲染冲突，回退为下一帧重试。
    if (m_isRendering) {
        renderLocker.unlock();
        {
            QMutexLocker resizeLocker(&m_resizeMutex);
            m_pendingResizes.clear();
            m_pendingResizes.enqueue(newSize);
        }
        if (m_resizeTimer) {
            m_resizeTimer->stop();
            m_resizeTimer->start(RenderConstants::RESIZE_RETRY_DELAY_MS);
        }
        return;
    }

    // 确保OpenGL上下文
    m_requestedSize = newSize;
    if (!newSize.isEmpty() && m_context && m_surface && m_context->makeCurrent(m_surface)) {
        collectRetiredGenerations();
        ensureBufferGeneration(newSize);
    }

    renderLocker.unlock();
    requestRender();
    m_frameScheduler.notifyRenderOpportunity();
}

void RenderThread::updateAnimation() {
    // 动画功能已移除
}




// 辅助函数：从DB数据点创建VTK Actor

// 更新现有actor的属性

// Document Read View 连接已由 DBRenderAdapter 处理

// 这些方法已由DBRenderAdapter处理



// createActorFromGeometry已由DBRenderAdapter处理

// === 渲染层级管理实现 ===

void RenderThread::initializeLayerRenderers() {
    if (!m_vtkWindow || !m_renderer) {
        LOG_ERROR("Cannot initialize layer renderers: VTK window or main renderer not created");
        return;
    }

    // 获取主相机（用于相机共享）
    auto mainCamera = m_renderer->GetActiveCamera();

    // Layer 0: BACKGROUND - 背景层（VTK 只显示 Layer 0 的背景）
    {
        auto bgRenderer = vtkSmartPointer<vtkRenderer>::New();
        bgRenderer->SetLayer(0);
        bgRenderer->SetActiveCamera(mainCamera); // 共享主相机
        bgRenderer->SetInteractive(0);
        // FlashForge/Orca light plate view uses a plain light gray canvas.
        // Keep the background flat; the build plate itself carries the dark material/texture.
        bgRenderer->SetBackground(0.902, 0.902, 0.902);
        bgRenderer->SetGradientBackground(false);
        m_layerRenderers[0] = bgRenderer;
        m_vtkWindow->AddRenderer(bgRenderer);
    }

    // Layer 1: GEOMETRY - 主几何层（使用已创建的 m_renderer）
    {
        m_renderer->SetLayer(1);
        m_layerRenderers[1] = m_renderer;
        m_vtkWindow->AddRenderer(m_renderer);
    }

    // Layer 2: RESERVED - 兼容保留层（当前业务不使用）
    {
        auto overlayRenderer = vtkSmartPointer<vtkRenderer>::New();
        overlayRenderer->SetLayer(2);
        overlayRenderer->SetActiveCamera(mainCamera); // 共享主相机
        overlayRenderer->SetInteractive(0);
        overlayRenderer->PreserveDepthBufferOff(); // 关键：始终在模型之上
        overlayRenderer->SetBackground(0, 0, 0);
        overlayRenderer->SetBackgroundAlpha(0);
        m_layerRenderers[2] = overlayRenderer;
        m_vtkWindow->AddRenderer(overlayRenderer);
    }

    // Layer 3: UI_WIDGET - UI组件层（屏幕固定位置，独立相机）
    {
        auto uiRenderer = vtkSmartPointer<vtkRenderer>::New();
        uiRenderer->SetLayer(3);
        // 不共享相机，使用独立相机（用于屏幕空间 UI）
        uiRenderer->SetInteractive(0);
        uiRenderer->PreserveDepthBufferOff();
        uiRenderer->SetBackground(0, 0, 0);
        uiRenderer->SetBackgroundAlpha(0);
        m_layerRenderers[3] = uiRenderer;
        m_vtkWindow->AddRenderer(uiRenderer);
    }

    // Layer 4: DEBUG - 调试信息层
    {
        auto debugRenderer = vtkSmartPointer<vtkRenderer>::New();
        debugRenderer->SetLayer(4);
        debugRenderer->SetActiveCamera(mainCamera); // 共享主相机
        debugRenderer->SetInteractive(0);
        debugRenderer->PreserveDepthBufferOff();
        debugRenderer->SetBackground(0, 0, 0);
        debugRenderer->SetBackgroundAlpha(0);
        m_layerRenderers[4] = debugRenderer;
        m_vtkWindow->AddRenderer(debugRenderer);
    }

    LOG_INFO("Initialized 5 render layer renderers (BACKGROUND, GEOMETRY, RESERVED, UI_WIDGET, DEBUG)");
}

vtkSmartPointer<vtkRenderer> RenderThread::getRendererForLayer(RenderLayer layer) const {
    int index = static_cast<int>(layer);
    if (index >= 0 && index < static_cast<int>(m_layerRenderers.size())) {
        auto renderer = m_layerRenderers[index];
        if (renderer) {
            return renderer;
        }
    }
    // Fallback 到主渲染器
    LOG_WARN("Invalid render layer {}, falling back to main renderer", index);
    return m_renderer;
}

// ═══════════════════════════════════════════════════════════════════════════════
// 🔧 双缓冲机制实现
// ═══════════════════════════════════════════════════════════════════════════════


bool RenderThread::ensureBufferGeneration(const QSize& size) {
    if (size.isEmpty()) return false;
    if (size == m_failedResizeSize) return m_activeGeneration != 0;
    if (m_activeGeneration && m_size == size) return true;
    if (m_outputBuffers.size() > GeoPlatform::Rendering::VtkFrameExchange::buffersPerGeneration)
        return m_activeGeneration != 0;
    QOpenGLFramebufferObjectFormat format;
    // These output FBOs only receive a color blit and are sampled as textures.
    // VTK's own render targets retain their depth/stencil attachments.
    format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
    format.setInternalTextureFormat(GL_RGBA8);
    format.setSamples(0);
    std::array<std::unique_ptr<QOpenGLFramebufferObject>,
               GeoPlatform::Rendering::VtkFrameExchange::buffersPerGeneration> candidate;
    for (auto& fbo : candidate) {
        fbo = std::make_unique<QOpenGLFramebufferObject>(size, format);
        bool valid = fbo->isValid();
#ifdef GEOPLATFORM_VTK_FRAME_TESTS
        valid = valid && m_testFault != TestFault::InitialOutput;
#endif
        if (!valid) {
            m_failedResizeSize = size;
            if (!m_activeGeneration) {
                failFrameExchange(QStringLiteral("initial output buffer allocation failed"));
                // Resize can hold m_renderMutex. Retire after it returns
                // and the temporary FBOs have been destroyed.
                QMetaObject::invokeMethod(this, [this] {
                    if (!m_drainStarted) beginDrain();
                }, Qt::QueuedConnection);
            }
            LOG_ERROR("VTK output allocation failed for {}x{}; retaining active buffers", size.width(), size.height());
            return m_activeGeneration != 0;
        }
    }
    const auto generation = m_activeGeneration + 1;
    for (auto& fbo : candidate) {
        OutputBuffer buffer;
        buffer.id = m_nextBufferId++;
        buffer.generation = generation;
        buffer.fbo = std::move(fbo);
        GeoPlatform::Rendering::PresentableFrame frame;
        frame.api = GeoPlatform::Rendering::GraphicsApi::OpenGL;
        frame.deviceIdentity = reinterpret_cast<GeoPlatform::Rendering::DeviceIdentity>(m_context->shareGroup());
        frame.nativeTexture = buffer.fbo->texture();
        frame.pixelSize = size;
        const bool added = m_frameExchange->addBuffer(buffer.id, generation, frame);
        Q_ASSERT(added);
        m_outputBuffers.push_back(std::move(buffer));
    }
    m_activeGeneration = generation;
    m_failedResizeSize = {};
    m_size = size;
    m_frameExchange->activate(generation);
    // Activating a new generation can discard the Published frame that was
    // blocking completed old producers. Recheck their ownership before the
    // producer limit can prevent any frame at the new size from starting.
    wakeFrameProgress();
    if (m_vtkInitialized && m_vtkWindow) m_vtkWindow->SetSize(size.width(), size.height());
    LOG_INFO("VTK output generation={} size={}x{} buffers={}", generation, size.width(), size.height(), m_outputBuffers.size());
    return true;
}

void RenderThread::collectRetiredGenerations() {
    std::vector<std::uint64_t> generations;
    for (const auto& b : m_outputBuffers)
        if (b.generation != m_activeGeneration &&
            std::find(generations.begin(), generations.end(), b.generation) == generations.end())
            generations.push_back(b.generation);
    for (auto generation : generations) {
        if (!m_frameExchange->removeFreeGeneration(generation)) continue;
        std::erase_if(m_outputBuffers, [generation](const OutputBuffer& b) { return b.generation == generation; });
    }
}

void RenderThread::cleanupDoubleBuffers() {
    Q_ASSERT(m_frameExchange->drained());
    m_outputBuffers.clear();
    m_activeGeneration = 0;
}

bool RenderThread::blitVTKToBackBuffer() {
    if (!m_renderOutput || !m_vtkWindow) return false;
    auto* fb = m_vtkWindow->GetDisplayFramebuffer();
    if (!fb || !fb->GetNumberOfColorAttachments()) {
        failFrameExchange(QStringLiteral("VTK display framebuffer missing")); return false;
    }
    auto* gl = m_context->extraFunctions();
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, fb->GetFBOIndex());
    gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_renderOutput->fbo->handle());
    m_outputWritten = true;
    gl->glBlitFramebuffer(0, 0, m_size.width(), m_size.height(),
                          0, 0, m_size.width(), m_size.height(), GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

void RenderThread::armFramePoll(int delayMs) {
    if (!m_framePollTimer) {
        m_framePollTimer = new QTimer(this);
        m_framePollTimer->setTimerType(Qt::PreciseTimer);
        m_framePollTimer->setSingleShot(true);
        connect(m_framePollTimer, &QTimer::timeout, this, &RenderThread::pollFrameProgress);
    }
    if (!m_framePollTimer->isActive()) m_framePollTimer->start(delayMs);
}

void RenderThread::failFrameExchange(const QString& reason) {
    if (m_exchangeFaulted) return;
    m_exchangeFaulted = true;
    m_graphicsValid.store(false, std::memory_order_release);
    m_frameScheduler.stop();
    m_frameExchange->fault();
    LOG_ERROR("VTK frame exchange failed: {}", reason.toStdString());
    emit renderingFailed(reason);
}

void RenderThread::pollFrameProgress() {
    using namespace GeoPlatform::Rendering;
    if (m_framePollTimer) m_framePollTimer->stop();
    if (m_drainStarted && m_frameExchange->drained()) { shutDown(); return; }
    if (!m_context || !m_surface || !m_context->isValid() || !m_context->makeCurrent(m_surface)) return;
    auto* gl = m_context->extraFunctions();
    bool pending = false;
    std::vector<OutputBuffer*> producers;
    for (auto& buffer : m_outputBuffers)
        if (buffer.producerFence) producers.push_back(&buffer);
    std::sort(producers.begin(), producers.end(), [](const auto* a, const auto* b) {
        return a->frameId < b->frameId;
    });
    for (auto* producer : producers) {
        auto& buffer = *producer;
        const auto result = gl->glClientWaitSync(buffer.producerFence, 0, 0);
        if (envFlagEnabled("GEOPLATFORM_TRACE_FRAME_HANDOFF") && buffer.frameId <= 40) {
            const auto polls = ++buffer.tracePollCount;
            if (polls <= 3 || result != GL_TIMEOUT_EXPIRED)
                LOG_INFO("FrameTrace producer-poll role={} id={} count={} status={} delayUs={}", static_cast<int>(m_rendererContext.role), buffer.frameId, polls, result,
                         std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - buffer.submittedAt).count());
        }
        if (result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED) {
            if (envFlagEnabled("GEOPLATFORM_TRACE_FRAME_HANDOFF") && buffer.frameId <= 40)
                LOG_INFO("FrameTrace producer-complete role={} id={} delayUs={}", static_cast<int>(m_rendererContext.role), buffer.frameId,
                         std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - buffer.submittedAt).count());
            const auto publication = m_frameExchange->producerCompleted(buffer.frameId);
            if (publication != VtkFrameExchange::PublishResult::Blocked) {
                gl->glDeleteSync(buffer.producerFence);
                buffer.producerFence = nullptr;
            }
            if (publication == VtkFrameExchange::PublishResult::Published) {
                emit textureReady();
            }
        } else if (result == GL_TIMEOUT_EXPIRED) {
            pending = true;
            if (std::chrono::steady_clock::now() - buffer.submittedAt > std::chrono::seconds(30))
                failFrameExchange(QStringLiteral("producer GPU completion timeout"));
        } else failFrameExchange(QStringLiteral("producer fence wait failed"));
    }
    for (const auto& slot : m_frameExchange->snapshot()) {
        if (slot.state != VtkFrameExchange::State::Retired || !slot.consumer) continue;
        switch (slot.consumer->poll()) {
        case CompletionStatus::Complete: m_frameExchange->consumerCompleted(slot.frame.frameId); break;
        case CompletionStatus::Pending: pending = true; break;
        case CompletionStatus::Failed: failFrameExchange(QStringLiteral("consumer GPU completion failed")); break;
        }
    }
    collectRetiredGenerations();
    if (m_drainStarted && m_frameExchange->drained()) { shutDown(); return; }
    if (pending && !m_exchangeFaulted) armFramePoll();
    if (!m_drainStarted && !m_exchangeFaulted && !m_renderingSuspended.load()) {
        // Keep one producer frame ahead of acquisition. Otherwise a fence that
        // completes just after beforeRendering loses an entire VSync per frame.
        if (!m_requestedSize.isEmpty() && m_size != m_requestedSize) {
            const auto previousSize = m_size;
            ensureBufferGeneration(m_requestedSize);
            if (m_size != previousSize) m_frameScheduler.requestFrame();
        }
        if (m_frameExchange->canRender()) m_frameScheduler.notifyRenderOpportunity();
    }
}

void RenderThread::beginDrain() {
    m_graphicsValid.store(false, std::memory_order_release);
    m_drainStarted = true;
    m_frameScheduler.stop();
    m_acceptRenderRequests.store(false);
    m_frameExchange->stop();
    cancelAllPicks();
    { QMutexLocker locker(&m_commandMutex); m_commandQueue.clear(); }
    if (m_resizeTimer) m_resizeTimer->stop();
    if (m_dbRenderAdapter) m_dbRenderAdapter->stopAcceptingUpdates();
    m_document.reset();
    pollFrameProgress();
}
