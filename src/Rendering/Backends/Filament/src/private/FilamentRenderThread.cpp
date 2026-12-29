#include "FilamentRenderThread.hpp"
#include "FilamentSceneAdapter.hpp"

#include "Foundation/Log.h"
#include <IDocumentReadView.hpp>

#include <QMetaObject>
#include <QGuiApplication>
#include <QMutexLocker>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QScopeGuard>
#include <QTimer>
#include <QtGui/qopenglcontext_platform.h>

#include <backend/CallbackHandler.h>
#include <backend/DriverEnums.h>
#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/Fence.h>
#include <filament/RenderTarget.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/Texture.h>
#include <filament/View.h>
#include <filament/Viewport.h>
#include <utils/EntityManager.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace GeoPlatform::Rendering {
namespace {

struct RunningFilamentWorkers {
    std::mutex mutex;
    std::unordered_map<FilamentRenderThread*, std::shared_ptr<FilamentRenderThread>> workers;
};

RunningFilamentWorkers& runningWorkers() {
    static auto* workers = new RunningFilamentWorkers;
    return *workers;
}

qint64 steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void* nativeSharedContext(QOpenGLContext* context) {
    if (!context) {
        return nullptr;
    }
#if defined(Q_OS_MACOS)
    auto* native = context->nativeInterface<QNativeInterface::QCocoaGLContext>();
    return native ? static_cast<void*>(native->nativeContext()) : nullptr;
#elif defined(Q_OS_WIN)
    auto* native = context->nativeInterface<QNativeInterface::QWGLContext>();
    return native ? reinterpret_cast<void*>(native->nativeContext()) : nullptr;
#elif QT_CONFIG(xcb_glx_plugin)
    if (auto* native = context->nativeInterface<QNativeInterface::QGLXContext>()) {
        return reinterpret_cast<void*>(native->nativeContext());
    }
#if QT_CONFIG(egl)
    if (auto* native = context->nativeInterface<QNativeInterface::QEGLContext>()) {
        return native->nativeContext();
    }
#endif
    return nullptr;
#elif QT_CONFIG(egl)
    auto* native = context->nativeInterface<QNativeInterface::QEGLContext>();
    return native ? native->nativeContext() : nullptr;
#else
    return nullptr;
#endif
}

QSize normalizedSize(const QSize& requested) {
    return QSize(
        std::max(1, requested.width()),
        std::max(1, requested.height()));
}

class QtRenderThreadCallbackHandler final
    : public filament::backend::CallbackHandler {
public:
    QtRenderThreadCallbackHandler(QObject* target, std::function<void()> afterCallback)
        : m_target(target), m_afterCallback(std::move(afterCallback)) {}

    void post(void* user, Callback callback) override {
        if (!m_target || !callback) {
            return;
        }
        QMetaObject::invokeMethod(
            m_target,
            [user, callback, finished = m_afterCallback] {
                callback(user);
                finished();
            },
            Qt::QueuedConnection);
    }

private:
    QObject* m_target{nullptr};
    std::function<void()> m_afterCallback;
};

struct FilamentPickContext {
    FilamentRenderThread* owner{nullptr};
    RenderPickRequest request;
    QSize viewport;
    std::uint64_t viewportGeneration{0};
    std::shared_ptr<const FilamentSceneAdapter::PickIdentitySnapshot>
        identitySnapshot;
    std::shared_ptr<IDocumentReadView> document;
    std::shared_ptr<const AppPickEligibility> eligibility;
    filament::math::mat4 projection;
    filament::math::mat4 cameraModel;

    RenderPickResult makeResult(
        const filament::View::PickingQueryResult& native) const {
        RenderPickResult result;
        result.requestId = request.requestId;
        if (!identitySnapshot) {
            result.status = PickStatus::Stale;
            return result;
        }
        if (!native.renderable) {
            result.status = PickStatus::Miss;
            return result;
        }
        const auto identity = identitySnapshot->identities.find(
            native.renderable.getId());
        if (identity == identitySnapshot->identities.end()) {
            result.status = PickStatus::Miss;
            return result;
        }
        const auto scope = identitySnapshot->validity.find(native.renderable.getId());
        const auto object = document ? document->getDB(identity->second.objectId) : nullptr;
        if (scope == identitySnapshot->validity.end() || !scope->second(object)) {
            result.status = PickStatus::Stale;
            return result;
        }
        const bool eligible = !eligibility || (*eligibility)(*object);
        if (!scope->second(document->getDB(identity->second.objectId))) {
            result.status = PickStatus::Stale;
            return result;
        }
        if (!eligible) {
            result.status = PickStatus::Miss;
            return result;
        }

        result.status = PickStatus::Hit;
        result.payload.objectId = identity->second.objectId;
        if (identity->second.partId.isValid()) {
            result.payload.partId = identity->second.partId;
        }
        if (request.detail == PickDetail::Surface &&
            viewport.width() > 0 && viewport.height() > 0) {
            using namespace filament::math;
            const double x =
                static_cast<double>(native.fragCoords.x) / viewport.width();
            const double y =
                static_cast<double>(native.fragCoords.y) / viewport.height();
            const double z = static_cast<double>(native.fragCoords.z);
            const double4 clip{x * 2.0 - 1.0,
                               y * 2.0 - 1.0,
                               z * 2.0 - 1.0,
                               1.0};
            double4 viewPosition = inverse(projection) * clip;
            if (std::abs(viewPosition.w) > 1.0e-12) {
                viewPosition /= viewPosition.w;
                const double4 filamentWorld = cameraModel * viewPosition;
                // Filament (x, y, z) -> AppDB Z-up (x, -z, y).
                result.payload.worldPosition = Vector3(
                    static_cast<float>(filamentWorld.x),
                    static_cast<float>(-filamentWorld.z),
                    static_cast<float>(filamentWorld.y));
            }
        }
        return result;
    }
};

} // namespace

struct FilamentRenderThread::Impl {
    enum class BufferState : std::uint8_t {
        Free,
        Rendering,
        Published,
        Acquired,
        Retired,
        Reclaiming
    };

    struct Buffer {
        unsigned int nativeTexture{0};
        filament::Texture* color{nullptr};
        filament::Texture* depth{nullptr};
        filament::RenderTarget* target{nullptr};
        BufferState state{BufferState::Free};
        FrameCompletion consumerCompletion;
        qint64 emittedAtNs{0};
    };

    struct BufferSet {
        QSize size;
        filament::SwapChain* swapChain{nullptr};
        std::array<Buffer, 3> buffers;
        std::size_t nextBuffer{0};
    };

    QOpenGLContext* context{nullptr};
    QOffscreenSurface* surface{nullptr};
    std::shared_ptr<void> surfaceOwner;
    QSize pendingSize;
    QString debugName{QStringLiteral("Filament")};
    mutable QMutex stateMutex;
    mutable QMutex bufferMutex;
    mutable QMutex pickMutex;

    filament::Engine* engine{nullptr};
    filament::Renderer* renderer{nullptr};
    filament::View* view{nullptr};
    filament::Scene* scene{nullptr};
    filament::Camera* camera{nullptr};
    utils::Entity cameraEntity;
    RendererInstanceContext rendererContext;
    std::shared_ptr<IDocumentReadView> document;
    std::shared_ptr<const AppPickEligibility> pickEligibility;
    std::unique_ptr<FilamentSceneAdapter> sceneAdapter;
    std::unique_ptr<QtRenderThreadCallbackHandler> pickCallbackHandler;
    QQueue<RenderPickRequest> pickRequests;
    QSet<std::uint64_t> cancelledPickRequests;
    QSet<std::uint64_t> inFlightPickRequests;
    std::vector<std::unique_ptr<BufferSet>> bufferSets;
    BufferSet* activeBuffers{nullptr};

    std::atomic<bool> initialized{false};
    std::atomic<bool> acceptRequests{true};
    std::atomic<bool> suspended{false};
    std::atomic<qint64> acquireLatencyTotalNs{0};
    std::atomic<std::uint64_t> acquireLatencySamples{0};
    std::atomic<int> threadId{0};
    std::atomic<std::uint64_t> viewportGeneration{1};
    std::atomic<std::uint32_t> pendingPickCallbacks{0};
    std::atomic<bool> shutdownRequested{false};
    std::atomic_bool started{false};
    std::atomic_bool nativeStarted{false};
    std::atomic_bool graphicsValid{false};
    bool cancelledBeforeStart{};
    bool drainFailed{};
    bool drainCheckQueued{};
    bool drainTimedOut{};
    qint64 drainDeadlineNs{};
#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
    bool skipFirstFrame{};
#endif

    bool logFrameTiming{false};
    std::uint64_t timingFrameCount{0};
    qint64 synchronizeTotalNs{0};
    qint64 renderSubmitTotalNs{0};
    qint64 publishTotalNs{0};
    qint64 consumerWaitTotalNs{0};
    std::uint64_t consumerWaitSamples{0};
};

FilamentRenderThread::FilamentRenderThread(
    QSize initialSize,
    RendererInstanceContext rendererContext,
    std::shared_ptr<IDocumentReadView> document,
    AppPickEligibility pickEligibility,
    QObject* parent)
    : QThread(parent), m_impl(std::make_unique<Impl>()),
      m_frameScheduler(this, [this] { return renderNext(); }) {
    m_impl->pendingSize = normalizedSize(initialSize);
    m_impl->rendererContext = rendererContext;
    m_impl->document = std::move(document);
    if (pickEligibility) {
        m_impl->pickEligibility =
            std::make_shared<const AppPickEligibility>(std::move(pickEligibility));
    }
    m_impl->threadId.store(
        static_cast<int>(reinterpret_cast<quintptr>(this) & 0x7fffffff),
        std::memory_order_release);
}

FilamentRenderThread::~FilamentRenderThread() {
    m_frameScheduler.stop();
    Q_ASSERT(!isRunning());
    if (!m_impl->started.load() && !m_impl->cancelledBeforeStart) requestShutdown();
}

bool FilamentRenderThread::hasValidContext() const noexcept {
    return m_impl && m_impl->graphicsValid.load(std::memory_order_acquire);
}

bool FilamentRenderThread::hasSurface() const noexcept {
    return m_impl && m_impl->surface && m_impl->surface->isValid();
}

bool FilamentRenderThread::adoptGraphics(QOpenGLContext* context, QOffscreenSurface* surface,
                                         std::shared_ptr<void> surfaceOwner) {
    if (m_impl->context || m_impl->started.load() || m_impl->cancelledBeforeStart ||
        !context || !context->isValid() || context->thread() != QThread::currentThread() ||
        thread() != QThread::currentThread() || !surface || !surface->isValid() || !surfaceOwner)
        return false;
    m_impl->context = context;
    m_impl->surface = surface;
    m_impl->surfaceOwner = std::move(surfaceOwner);
    m_impl->graphicsValid.store(true, std::memory_order_release);
    return true;
}

bool FilamentRenderThread::startRenderer() {
    if (!hasValidContext() || !hasSurface() || m_impl->started.load() ||
        m_impl->cancelledBeforeStart || thread() != QThread::currentThread()) return false;
    auto& registry = runningWorkers();
    {
        std::lock_guard lock(registry.mutex);
        registry.workers.emplace(this, shared_from_this());
        if (!m_impl->context->moveToThread(this)) {
            registry.workers.erase(this);
            return false;
        }
        m_impl->started.store(true, std::memory_order_release);
    }
    connect(this, &QThread::finished, qGuiApp, [this] {
        wait();
        auto& registry = runningWorkers();
        std::shared_ptr<FilamentRenderThread> retired;
        {
            std::lock_guard lock(registry.mutex);
            auto entry = registry.workers.extract(this);
            if (entry) retired = std::move(entry.mapped());
        }
    }, Qt::QueuedConnection);
    if (!moveToThread(this)) {
        m_impl->graphicsValid.store(false, std::memory_order_release);
        LOG_ERROR("Filament could not transfer worker affinity; keeping the transferred context alive");
        return false;
    }
    QTimer::singleShot(2000, qGuiApp, [weak = weak_from_this()] {
        if (const auto worker = weak.lock(); worker && !worker->m_impl->nativeStarted.load()) {
            worker->m_impl->graphicsValid.store(false, std::memory_order_release);
            LOG_ERROR("Filament native worker did not start");
            emit worker->initializationFailed(QStringLiteral("Filament native worker did not start"));
            worker->requestShutdown();
        }
    });
#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
    if (qEnvironmentVariableIsSet("GEOPLATFORM_TEST_DEFER_RENDER_WORKER_START")) return true;
#endif
    start();
    return true;
}

void FilamentRenderThread::requestShutdown() {
    auto& state = *m_impl;
    if (state.started.load(std::memory_order_acquire)) {
        if (!isFinished()) QMetaObject::invokeMethod(this, [this] {
            if (QThread::currentThread() == this) shutDown();
        }, Qt::QueuedConnection);
        return;
    }
    if (state.cancelledBeforeStart) return;
    Q_ASSERT(thread() == QThread::currentThread());
    state.cancelledBeforeStart = true;
    state.acceptRequests.store(false, std::memory_order_release);
    state.graphicsValid.store(false, std::memory_order_release);
    delete std::exchange(state.context, nullptr);
    state.surface = nullptr;
    state.surfaceOwner.reset();
    state.document.reset();
    if (qGuiApp && thread() != qGuiApp->thread()) moveToThread(qGuiApp->thread());
}

bool FilamentRenderThread::waitForShutdown(unsigned long waitMs) {
    if (!m_impl->started.load(std::memory_order_acquire)) return m_impl->cancelledBeforeStart;
    // wait() also returns true for a QThread that never started.
    return wait(waitMs) && m_impl->nativeStarted.load(std::memory_order_acquire) && isFinished();
}

#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
void FilamentRenderThread::skipFirstFrameForTest() {
    m_impl->skipFirstFrame = true;
}
#endif

void FilamentRenderThread::setFramePolicy(FramePolicy policy) {
    m_frameScheduler.setPolicy(policy);
}

void FilamentRenderThread::requestFrame() {
    if (m_impl && m_impl->acceptRequests.load(std::memory_order_acquire))
        m_frameScheduler.requestFrame();
}

void FilamentRenderThread::requestPick(const RenderPickRequest& request) {
    if (!m_impl || request.requestId == 0 ||
        !m_impl->acceptRequests.load(std::memory_order_acquire)) {
        return;
    }
    {
        QMutexLocker locker(&m_impl->pickMutex);
        m_impl->pickRequests.enqueue(request);
    }
    requestFrame();
}

void FilamentRenderThread::cancelPick(std::uint64_t requestId) {
    if (!m_impl || requestId == 0) {
        return;
    }
    QMutexLocker locker(&m_impl->pickMutex);
    const bool queued = std::any_of(
        m_impl->pickRequests.cbegin(), m_impl->pickRequests.cend(),
        [requestId](const auto& request) {
            return request.requestId == requestId;
        });
    if (queued || m_impl->inFlightPickRequests.contains(requestId)) {
        m_impl->cancelledPickRequests.insert(requestId);
    }
}

void FilamentRenderThread::cancelAllPicks() {
    if (!m_impl) {
        return;
    }
    QQueue<RenderPickRequest> queued;
    {
        QMutexLocker locker(&m_impl->pickMutex);
        queued.swap(m_impl->pickRequests);
        for (const auto& request : queued) {
            m_impl->cancelledPickRequests.remove(request.requestId);
        }
        for (const auto requestId : m_impl->inFlightPickRequests) {
            m_impl->cancelledPickRequests.insert(requestId);
        }
    }
}

void FilamentRenderThread::acknowledgeFrame(unsigned int textureId) {
    if (!m_impl) {
        return;
    }
    if (QThread::currentThread() != this) {
        QMetaObject::invokeMethod(
            this,
            [this, textureId] { acknowledgeFrame(textureId); },
            Qt::QueuedConnection);
        return;
    }
    bool acquired = false;
    qint64 emittedAt = 0;
    {
        QMutexLocker locker(&m_impl->bufferMutex);
        for (const auto& set : m_impl->bufferSets) {
            for (auto& buffer : set->buffers) {
                if (buffer.nativeTexture == textureId &&
                    buffer.state == Impl::BufferState::Published) {
                    buffer.state = Impl::BufferState::Acquired;
                    emittedAt = std::exchange(buffer.emittedAtNs, 0);
                    acquired = true;
                    break;
                }
            }
        }
    }
    if (!acquired) {
        return;
    }
    if (emittedAt > 0) {
        m_impl->acquireLatencyTotalNs.fetch_add(
            steadyNowNs() - emittedAt, std::memory_order_relaxed);
        m_impl->acquireLatencySamples.fetch_add(1, std::memory_order_relaxed);
    }
}

void FilamentRenderThread::discardFrame(unsigned int textureId) {
    if (!m_impl || textureId == 0) {
        return;
    }
    if (QThread::currentThread() != this) {
        QMetaObject::invokeMethod(
            this,
            [this, textureId] { discardFrame(textureId); },
            Qt::QueuedConnection);
        return;
    }
    bool discarded = false;
    {
        QMutexLocker locker(&m_impl->bufferMutex);
        for (const auto& set : m_impl->bufferSets) {
            for (auto& buffer : set->buffers) {
                if (buffer.nativeTexture != textureId ||
                    buffer.state != Impl::BufferState::Published) {
                    continue;
                }
                // Qt never sampled a discarded Published buffer. Filament's
                // own command stream preserves write ordering, so no consumer
                // completion is needed before this slot becomes reusable.
                buffer.consumerCompletion.reset();
                buffer.emittedAtNs = 0;
                buffer.state = Impl::BufferState::Free;
                discarded = true;
                break;
            }
            if (discarded) {
                break;
            }
        }
    }
    if (!discarded) {
        return;
    }
    if (m_impl->shutdownRequested.load()) advanceDrain();
    else m_frameScheduler.notifyRenderOpportunity();
}

void FilamentRenderThread::releaseFrame(
    unsigned int textureId,
    FrameCompletion consumerCompletion) {
    if (!m_impl || textureId == 0 || !consumerCompletion) {
        return;
    }
    if (QThread::currentThread() != this) {
        QMetaObject::invokeMethod(
            this,
            [this, textureId,
             consumerCompletion = std::move(consumerCompletion)]() mutable {
                releaseFrame(textureId, std::move(consumerCompletion));
            },
            Qt::QueuedConnection);
        return;
    }
    bool released = false;
    {
        QMutexLocker locker(&m_impl->bufferMutex);
        for (const auto& set : m_impl->bufferSets) {
            for (auto& buffer : set->buffers) {
                if (buffer.nativeTexture != textureId ||
                    buffer.state != Impl::BufferState::Acquired) {
                    continue;
                }
                buffer.consumerCompletion = std::move(consumerCompletion);
                buffer.state = Impl::BufferState::Retired;
                released = true;
                break;
            }
            if (released) {
                break;
            }
        }
    }
    if (released) {
        if (m_impl->shutdownRequested.load()) advanceDrain();
        else m_frameScheduler.notifyRenderOpportunity();
    }
}

void FilamentRenderThread::requestResize(const QSize& physicalSize) {
    if (!m_impl || physicalSize.isEmpty()) {
        return;
    }
    bool changed = false;
    {
        QMutexLocker locker(&m_impl->stateMutex);
        const QSize size = normalizedSize(physicalSize);
        changed = size != m_impl->pendingSize;
        m_impl->pendingSize = size;
    }
    if (changed) {
        m_impl->viewportGeneration.fetch_add(1, std::memory_order_acq_rel);
        m_frameScheduler.notifyRenderOpportunity();
    }
    requestFrame();
}

void FilamentRenderThread::setSuspended(bool suspended) {
    if (!m_impl) {
        return;
    }
    const bool previous = m_impl->suspended.exchange(
        suspended, std::memory_order_acq_rel);
    if (suspended && !previous) {
        cancelAllPicks();
    }
    m_frameScheduler.setSuspended(suspended);
}

bool FilamentRenderThread::isFrameReady() const noexcept {
    return m_impl && m_impl->initialized.load(std::memory_order_acquire);
}

int FilamentRenderThread::runtimeId() const noexcept {
    return m_impl ? m_impl->threadId.load(std::memory_order_acquire) : 0;
}

void FilamentRenderThread::setDebugName(const QString& name) {
    if (!m_impl) {
        return;
    }
    QMutexLocker locker(&m_impl->stateMutex);
    m_impl->debugName = name;
}

void FilamentRenderThread::run() {
    auto& state = *m_impl;
    state.nativeStarted.store(true, std::memory_order_release);
    const auto restoreAffinity = qScopeGuard([this] {
        if (qGuiApp) moveToThread(qGuiApp->thread());
    });
    state.logFrameTiming =
        qEnvironmentVariableIntValue("GEOPLATFORM_FILAMENT_FRAME_TIMING") != 0;
    const auto releaseQtResources = [&state]() {
        state.graphicsValid.store(false, std::memory_order_release);
        if (state.context) {
            state.context->doneCurrent();
        }
        state.surface = nullptr;
        delete state.context;
        state.context = nullptr;
        state.document.reset();
        state.pickEligibility.reset();
        if (qGuiApp) QMetaObject::invokeMethod(qGuiApp,
            [owner = std::move(state.surfaceOwner)] {}, Qt::QueuedConnection);
    };
    if (!state.context || !state.surface ||
        !state.context->makeCurrent(state.surface) ||
        QOpenGLContext::currentContext() != state.context) {
        LOG_ERROR("FilamentRenderThread: failed to make the transferred Qt context current");
        emit initializationFailed();
        releaseQtResources();
        return;
    }

    void* sharedContext = nativeSharedContext(state.context);
    if (!sharedContext) {
        LOG_ERROR("FilamentRenderThread: Qt did not expose a native OpenGL context");
        emit initializationFailed();
        releaseQtResources();
        return;
    }

#if defined(Q_OS_WIN)
    // Filament creates its WGL context on the driver thread. Keep the Qt
    // share context alive, but unbind it during synchronous engine creation.
    state.context->doneCurrent();
#endif

    state.engine = filament::Engine::Builder()
        .backend(filament::Engine::Backend::OPENGL)
        .sharedContext(sharedContext)
        .build();
    if (!state.engine) {
        LOG_ERROR("FilamentRenderThread: Filament Engine creation failed");
        emit initializationFailed();
        releaseQtResources();
        return;
    }

#if defined(Q_OS_WIN)
    if (!state.context->makeCurrent(state.surface) ||
        QOpenGLContext::currentContext() != state.context) {
        LOG_ERROR("FilamentRenderThread: failed to restore the Qt context after Engine creation");
        filament::Engine::destroy(&state.engine);
        state.engine = nullptr;
        emit initializationFailed();
        releaseQtResources();
        return;
    }
#endif

    state.renderer = state.engine->createRenderer();
    state.pickCallbackHandler =
        std::make_unique<QtRenderThreadCallbackHandler>(this, [this] { advanceDrain(); });
    // Qt Quick owns presentation pacing. This is a headless producer
    // SwapChain, so Filament must not apply its default 60 Hz display model.
    filament::Renderer::DisplayInfo displayInfo;
    displayInfo.refreshRate = 0.0f;
    state.renderer->setDisplayInfo(displayInfo);
    state.view = state.engine->createView();
    state.scene = state.engine->createScene();
    state.cameraEntity = utils::EntityManager::get().create();
    state.camera = state.engine->createCamera(state.cameraEntity);

    state.camera->setProjection(
        45.0, 1.0, 0.1, 100.0, filament::Camera::Fov::VERTICAL);
    state.camera->lookAt({0.0, 0.15, 4.2}, {0.0, 0.05, 0.0});
    state.camera->setExposure(11.0f, 1.0f / 125.0f, 100.0f);
    state.view->setScene(state.scene);
    state.view->setCamera(state.camera);

    state.view->setPostProcessingEnabled(true);
    state.view->setAntiAliasing(filament::View::AntiAliasing::FXAA);
    state.view->setDithering(filament::View::Dithering::NONE);
    // Screen-space AO is intentionally omitted from the continuously rendered
    // editor viewport. At Retina resolution it adds a full-screen GPU pass and
    // makes camera cadence model-dependent; PBR lighting remains enabled.
    state.sceneAdapter = std::make_unique<FilamentSceneAdapter>(
        *state.engine, *state.scene, *state.camera,
        state.rendererContext, state.document,
        [this] { requestFrame(); });

    filament::Renderer::ClearOptions clearOptions;
    clearOptions.clearColor = {0.035f, 0.045f, 0.060f, 1.0f};
    clearOptions.clear = true;
    clearOptions.discard = true;
    state.renderer->setClearOptions(clearOptions);

    state.initialized.store(true, std::memory_order_release);
    m_frameScheduler.start();
    LOG_INFO("FilamentRenderThread: Engine initialized with Qt shared OpenGL context");
    exec();

    m_frameScheduler.stop();
    state.acceptRequests.store(false, std::memory_order_release);
    state.initialized.store(false, std::memory_order_release);
    if (state.engine) {
        for (auto& set : state.bufferSets) {
            for (auto& buffer : set->buffers) {
                if (buffer.target) {
                    state.engine->destroy(buffer.target);
                }
                if (buffer.depth) {
                    state.engine->destroy(buffer.depth);
                }
                if (buffer.color) {
                    state.engine->destroy(buffer.color);
                }
            }
            if (set->swapChain) {
                state.engine->destroy(set->swapChain);
            }
        }
        state.sceneAdapter.reset();
        if (state.view) {
            state.engine->destroy(state.view);
        }
        if (state.scene) {
            state.engine->destroy(state.scene);
        }
        if (state.camera) {
            state.engine->destroyCameraComponent(state.cameraEntity);
            utils::EntityManager::get().destroy(state.cameraEntity);
        }
        if (state.renderer) {
            state.engine->destroy(state.renderer);
        }
        filament::Engine::destroy(&state.engine);
    }

    releaseQtResources();
}

void FilamentRenderThread::submitPickRequests(const QSize& viewportSize) {
    auto& state = *m_impl;
    if (!state.view || !state.camera || !state.sceneAdapter) {
        return;
    }

    QQueue<RenderPickRequest> requests;
    {
        QMutexLocker locker(&state.pickMutex);
        requests.swap(state.pickRequests);
        for (const auto& request : requests) {
            state.inFlightPickRequests.insert(request.requestId);
        }
    }

    while (!requests.isEmpty()) {
        const RenderPickRequest request = requests.dequeue();
        bool cancelled = false;
        {
            QMutexLocker locker(&state.pickMutex);
            cancelled = state.cancelledPickRequests.remove(request.requestId);
            if (cancelled || request.detail == PickDetail::Primitive) {
                state.inFlightPickRequests.remove(request.requestId);
            }
        }
        if (cancelled) {
            continue;
        }
        if (request.detail == PickDetail::Primitive) {
            RenderPickResult result;
            result.requestId = request.requestId;
            result.windowId = state.rendererContext.windowId;
            result.status = PickStatus::Unsupported;
            emit pickCompleted(result);
            continue;
        }

        auto* context = new FilamentPickContext;
        context->owner = this;
        context->request = request;
        context->viewport = viewportSize;
        context->viewportGeneration =
            state.viewportGeneration.load(std::memory_order_acquire);
        context->identitySnapshot =
            state.sceneAdapter->pickIdentitySnapshot();
        context->document = state.document;
        context->eligibility = state.pickEligibility;
        context->projection = state.camera->getProjectionMatrix();
        context->cameraModel = state.camera->getModelMatrix();

        state.pendingPickCallbacks.fetch_add(1, std::memory_order_acq_rel);

        const auto width = static_cast<std::uint32_t>(
            std::max(1, viewportSize.width()));
        const auto height = static_cast<std::uint32_t>(
            std::max(1, viewportSize.height()));
        const auto x = static_cast<std::uint32_t>(std::clamp(
            static_cast<int>(request.normalizedPosition.x() * width),
            0, static_cast<int>(width) - 1));
        const auto yTop = static_cast<std::uint32_t>(std::clamp(
            static_cast<int>(request.normalizedPosition.y() * height),
            0, static_cast<int>(height) - 1));
        const auto y = height - 1u - yTop;
        state.view->pick(
            x, y,
            [context](const filament::View::PickingQueryResult& native) {
                RenderPickResult result = context->makeResult(native);
                const std::uint64_t sceneGeneration =
                    context->identitySnapshot
                    ? context->identitySnapshot->sceneGeneration
                    : 0;
                context->owner->finishPick(
                    std::move(result), context->viewportGeneration,
                    sceneGeneration);
                delete context;
            },
            state.pickCallbackHandler.get());
    }
}

void FilamentRenderThread::finishPick(
    RenderPickResult result,
    std::uint64_t viewportGeneration,
    std::uint64_t sceneGeneration) {
    auto& state = *m_impl;
    bool cancelled = false;
    {
        QMutexLocker locker(&state.pickMutex);
        state.inFlightPickRequests.remove(result.requestId);
        cancelled = state.cancelledPickRequests.remove(result.requestId);
    }

    result.windowId = state.rendererContext.windowId;
    if (!cancelled && (viewportGeneration !=
                   state.viewportGeneration.load(std::memory_order_acquire) ||
               !state.sceneAdapter ||
               sceneGeneration != state.sceneAdapter->sceneGeneration())) {
        result.status = PickStatus::Stale;
        result.payload = {};
    }
    if (!cancelled) {
        emit pickCompleted(result);
    }

    const auto remaining =
        state.pendingPickCallbacks.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!state.shutdownRequested.load(std::memory_order_acquire) && remaining > 0) {
        requestFrame();
    }
}

FrameAttempt FilamentRenderThread::renderNext() {
    auto& state = *m_impl;
    if (!state.initialized.load(std::memory_order_acquire) ||
        !state.acceptRequests.load(std::memory_order_acquire)) return FrameAttempt::Failed;
    if (state.suspended.load(std::memory_order_acquire)) return FrameAttempt::Blocked;

    QSize requestedSize;
    {
        QMutexLocker locker(&state.stateMutex);
        requestedSize = state.pendingSize;
    }

    const qint64 frameStartNs = steadyNowNs();
    if (state.sceneAdapter) {
        state.sceneAdapter->synchronize(requestedSize);
    }
    const qint64 synchronizedNs = steadyNowNs();

    if (!state.activeBuffers || state.activeBuffers->size != requestedSize) {
        auto set = std::make_unique<Impl::BufferSet>();
        set->size = requestedSize;
        set->swapChain = state.engine->createSwapChain(
            static_cast<std::uint32_t>(requestedSize.width()),
            static_cast<std::uint32_t>(requestedSize.height()));

        auto* functions = state.context->extraFunctions();
        for (auto& buffer : set->buffers) {
            functions->glGenTextures(1, &buffer.nativeTexture);
            functions->glBindTexture(GL_TEXTURE_2D, buffer.nativeTexture);
            functions->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            functions->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            functions->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            functions->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            functions->glTexImage2D(
                GL_TEXTURE_2D, 0, GL_RGBA8,
                requestedSize.width(), requestedSize.height(), 0,
                GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        functions->glBindTexture(GL_TEXTURE_2D, 0);
        // Imported names cross from Qt's context into Filament's shared
        // context. Finish this one-time allocation before Filament can consume
        // the names; engine->flushAndWait() only covers Filament's context.
        functions->glFinish();

        for (auto& buffer : set->buffers) {
            buffer.color = filament::Texture::Builder()
                .width(static_cast<std::uint32_t>(requestedSize.width()))
                .height(static_cast<std::uint32_t>(requestedSize.height()))
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::RGBA8)
                .usage(static_cast<filament::Texture::Usage>(
                    static_cast<std::uint16_t>(
                        filament::Texture::Usage::COLOR_ATTACHMENT) |
                    static_cast<std::uint16_t>(
                        filament::Texture::Usage::SAMPLEABLE)))
                .import(static_cast<intptr_t>(buffer.nativeTexture))
                .build(*state.engine);
            buffer.depth = filament::Texture::Builder()
                .width(static_cast<std::uint32_t>(requestedSize.width()))
                .height(static_cast<std::uint32_t>(requestedSize.height()))
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::DEPTH24)
                .usage(filament::Texture::Usage::DEPTH_ATTACHMENT)
                .build(*state.engine);
            buffer.target = filament::RenderTarget::Builder()
                .texture(filament::RenderTarget::AttachmentPoint::COLOR,
                         buffer.color)
                .texture(filament::RenderTarget::AttachmentPoint::DEPTH,
                         buffer.depth)
                .build(*state.engine);
        }

        // Complete one-time native resource creation before any asynchronous
        // producer fence is exposed to Qt.
        state.engine->flushAndWait();
        {
            QMutexLocker locker(&state.bufferMutex);
            state.activeBuffers = set.get();
            state.bufferSets.push_back(std::move(set));
        }
    }

    Impl::Buffer* buffer = nullptr;
    FrameCompletion recycleCompletion;
    {
        QMutexLocker locker(&state.bufferMutex);
        auto& buffers = state.activeBuffers->buffers;
        for (std::size_t offset = 0; offset < buffers.size(); ++offset) {
            const std::size_t index =
                (state.activeBuffers->nextBuffer + offset) % buffers.size();
            if (buffers[index].state == Impl::BufferState::Free) {
                buffer = &buffers[index];
                buffer->state = Impl::BufferState::Rendering;
                state.activeBuffers->nextBuffer = (index + 1) % buffers.size();
                break;
            }
        }
        if (!buffer) {
            for (std::size_t offset = 0; offset < buffers.size(); ++offset) {
                const std::size_t index =
                    (state.activeBuffers->nextBuffer + offset) % buffers.size();
                if (buffers[index].state == Impl::BufferState::Retired) {
                    buffer = &buffers[index];
                    buffer->state = Impl::BufferState::Reclaiming;
                    recycleCompletion = buffer->consumerCompletion;
                    state.activeBuffers->nextBuffer =
                        (index + 1) % buffers.size();
                    break;
                }
            }
        }
    }
    if (buffer && recycleCompletion) {
        const qint64 consumerWaitStartNs = state.logFrameTiming
            ? steadyNowNs()
            : 0;
        const bool reusable = recycleCompletion->wait();
        if (state.logFrameTiming) {
            state.consumerWaitTotalNs +=
                steadyNowNs() - consumerWaitStartNs;
            ++state.consumerWaitSamples;
        }
        QMutexLocker locker(&state.bufferMutex);
        if (!reusable) {
            buffer->state = Impl::BufferState::Retired;
            LOG_ERROR(
                "FilamentRenderThread: frame completion failed for texture {}",
                buffer->nativeTexture);
            return FrameAttempt::Blocked;
        }
        buffer->consumerCompletion.reset();
        buffer->state = Impl::BufferState::Rendering;
    } else if (buffer) {
        QMutexLocker locker(&state.bufferMutex);
        buffer->consumerCompletion.reset();
    }
    if (!buffer) {
        return FrameAttempt::Blocked;
    }
    state.view->setRenderTarget(buffer->target);
    state.view->setViewport({
        0, 0,
        static_cast<std::uint32_t>(requestedSize.width()),
        static_cast<std::uint32_t>(requestedSize.height())});
    bool skip = false;
#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
    skip = std::exchange(state.skipFirstFrame, false);
#endif
    if (!skip && state.renderer->beginFrame(state.activeBuffers->swapChain)) {
        submitPickRequests(requestedSize);
        state.renderer->render(state.view);
        state.renderer->endFrame();
        const qint64 renderSubmittedNs = steadyNowNs();
        state.engine->flush();
        // A frame becomes Published only after Filament has finished producing
        // it. Fence::wait(), including timeout=0, pumps the Cocoa event loop on
        // macOS and must therefore never cross into Qt's presentation thread.
        // Waiting here keeps all Filament synchronization on its owning thread
        // and makes tryAcquireReadyFrame() a pure non-blocking queue operation.
        bool producerReady = true;
        if (auto* fence = state.engine->createFence()) {
            producerReady = filament::Fence::waitAndDestroy(
                fence, filament::Fence::Mode::FLUSH) ==
                filament::Fence::FenceStatus::CONDITION_SATISFIED;
        } else {
            state.engine->flushAndWait();
        }
        if (!producerReady) {
            LOG_ERROR(
                "FilamentRenderThread: producer fence failed before publication");
            QMutexLocker locker(&state.bufferMutex);
            buffer->state = Impl::BufferState::Free;
            return FrameAttempt::Retry;
        }
        const qint64 publishedNs = steadyNowNs();
        {
            QMutexLocker locker(&state.bufferMutex);
            buffer->emittedAtNs = steadyNowNs();
            buffer->state = Impl::BufferState::Published;
        }
        if (state.logFrameTiming) {
            ++state.timingFrameCount;
            state.synchronizeTotalNs += synchronizedNs - frameStartNs;
            state.renderSubmitTotalNs += renderSubmittedNs - synchronizedNs;
            state.publishTotalNs += publishedNs - renderSubmittedNs;
            if (state.timingFrameCount == 240) {
                const auto acquireSamples = state.acquireLatencySamples.exchange(
                    0, std::memory_order_acq_rel);
                const qint64 acquireTotalNs = state.acquireLatencyTotalNs.exchange(
                    0, std::memory_order_acq_rel);
                constexpr double kNsPerMs = 1'000'000.0;
                LOG_INFO(
                    "FilamentRenderThread: frame timing avgMs "
                    "synchronize={:.3f} renderSubmit={:.3f} publish={:.3f} "
                    "consumerWait={:.3f} acquire={:.3f} samples={}",
                    state.synchronizeTotalNs /
                        (kNsPerMs * state.timingFrameCount),
                    state.renderSubmitTotalNs /
                        (kNsPerMs * state.timingFrameCount),
                    state.publishTotalNs /
                        (kNsPerMs * state.timingFrameCount),
                    state.consumerWaitSamples > 0
                        ? state.consumerWaitTotalNs /
                            (kNsPerMs * state.consumerWaitSamples)
                        : 0.0,
                    acquireSamples > 0
                        ? acquireTotalNs / (kNsPerMs * acquireSamples)
                        : 0.0,
                    acquireSamples);
                state.timingFrameCount = 0;
                state.synchronizeTotalNs = 0;
                state.renderSubmitTotalNs = 0;
                state.publishTotalNs = 0;
                state.consumerWaitTotalNs = 0;
                state.consumerWaitSamples = 0;
            }
        }
        emit textureReady(buffer->nativeTexture, requestedSize,
                          state.sceneAdapter ? frameStartNs : 0);
        // Picking needs subsequent engine frames until its callbacks settle,
        // including in on-demand mode.
        if (state.pendingPickCallbacks.load(std::memory_order_acquire) > 0)
            requestFrame();
        return FrameAttempt::Submitted;
    }
    {
        QMutexLocker locker(&state.bufferMutex);
        buffer->state = Impl::BufferState::Free;
    }
#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
    if (skip) emit frameSkippedForTest();
#endif
    return FrameAttempt::Retry;
}

void FilamentRenderThread::shutDown() {
    if (!m_impl) {
        return;
    }
    auto& state = *m_impl;
    if (state.shutdownRequested.exchange(true, std::memory_order_acq_rel)) return;
    m_frameScheduler.stop();
    state.acceptRequests.store(false, std::memory_order_release);
    cancelAllPicks();
    if (state.sceneAdapter) state.sceneAdapter->stopAcceptingUpdates();
    constexpr auto timeout = std::chrono::seconds(2);
    constexpr auto timeoutNs = std::chrono::duration_cast<std::chrono::nanoseconds>(timeout).count();
    if (state.engine && !state.engine->flushAndWait(timeoutNs)) {
        failDrain("Filament driver did not finish the final readback");
        return;
    }
    state.drainDeadlineNs = steadyNowNs() + timeoutNs;
    advanceDrain();
}

void FilamentRenderThread::failDrain(const char* reason) {
    if (std::exchange(m_impl->drainFailed, true)) return;
    m_impl->graphicsValid.store(false, std::memory_order_release);
    LOG_ERROR("Filament drain blocked: {}", reason);
    emit initializationFailed();
}

void FilamentRenderThread::advanceDrain() {
    auto& state = *m_impl;
    if (!state.shutdownRequested.load(std::memory_order_acquire) || state.drainFailed) return;
    if (state.context && QOpenGLContext::currentContext() != state.context &&
        !state.context->makeCurrent(state.surface)) {
        failDrain("consumer completion context is unavailable");
        return;
    }
    bool pending = state.pendingPickCallbacks.load(std::memory_order_acquire) != 0;
    bool pendingFence = false;
    {
        QMutexLocker locker(&state.bufferMutex);
        for (auto& set : state.bufferSets) {
            for (auto& buffer : set->buffers) {
                if (buffer.state == Impl::BufferState::Retired && buffer.consumerCompletion) {
                    const auto completion = buffer.consumerCompletion->poll();
                    if (completion == CompletionStatus::Failed) {
                        locker.unlock();
                        failDrain("consumer GPU completion failed");
                        return;
                    }
                    if (completion == CompletionStatus::Complete) {
                        buffer.consumerCompletion.reset();
                        buffer.state = Impl::BufferState::Free;
                    }
                    pendingFence |= completion == CompletionStatus::Pending;
                }
                pending |= buffer.state != Impl::BufferState::Free;
            }
        }
    }
    if (!pending) { quit(); return; }
    if (steadyNowNs() >= state.drainDeadlineNs &&
        !std::exchange(state.drainTimedOut, true)) {
        LOG_WARN("Filament is still waiting for a native callback or consumer frame");
    }
    // Outstanding callbacks and subsequent releases wake the drain directly.
    // A GL fence has no completion event, so keep checking actual Pending fences.
    if ((!state.drainTimedOut || pendingFence) && !std::exchange(state.drainCheckQueued, true)) {
        QTimer::singleShot(state.drainTimedOut ? 250 : 5, this, [this] {
            m_impl->drainCheckQueued = false;
            advanceDrain();
        });
    }
}

} // namespace GeoPlatform::Rendering
