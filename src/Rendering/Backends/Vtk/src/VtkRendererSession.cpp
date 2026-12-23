#include "VtkRendererSession.hpp"

#include "FPSMonitor.hpp"
#include "RenderingContext.hpp"
#include "renderThread.hpp"
#include "VtkBackendRegistration.hpp"

#include "Foundation/Log.h"

#include <QMetaObject>
#include <QGuiApplication>
#include <QMutex>
#include <QMutexLocker>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QThread>

#include <atomic>
#include <utility>
#include <vector>

namespace GPlatform::Rendering {

namespace {

template<class T>
std::shared_ptr<T> guiOwned(T* object) {
    // Factories run on the SG thread, but its event loop may disappear before
    // the last in-flight worker callback releases its receiver lease.
    object->moveToThread(qGuiApp->thread());
    return std::shared_ptr<T>(object, [](T* value) {
        if (QThread::currentThread() == value->thread()) delete value;
        else value->deleteLater();
    });
}

class VtkPickCapability final : public IRenderPickCapability {
public:
    explicit VtkPickCapability(std::shared_ptr<RenderThread> renderThread)
        : m_renderThread(std::move(renderThread)) {}

    static std::shared_ptr<VtkPickCapability> create(const std::shared_ptr<RenderThread>& thread) {
        auto capability = guiOwned(new VtkPickCapability(thread));
        if (thread) {
            capability->m_forwarding = connect(thread.get(), &RenderThread::pickCompleted,
                    thread.get(),
                    [weak = std::weak_ptr<VtkPickCapability>(capability)](const RenderPickResult& result) {
                        if (auto lease = weak.lock()) emit lease->pickCompleted(result);
                    },
                    Qt::DirectConnection);
        }
        return capability;
    }

    ~VtkPickCapability() override { disconnect(m_forwarding); }

    PickFeatures capabilities() const noexcept override {
        return pickFeature(PickFeature::Object) |
               pickFeature(PickFeature::Surface) |
               pickFeature(PickFeature::Primitive) |
               pickFeature(PickFeature::SubTarget);
    }

    void requestPick(const RenderPickRequest& request) override {
        if (auto thread = m_renderThread.lock()) {
            thread->requestPick(request);
        }
    }

    void cancelPick(std::uint64_t requestId) override {
        if (auto thread = m_renderThread.lock()) {
            thread->cancelPick(requestId);
        }
    }

private:
    std::weak_ptr<RenderThread> m_renderThread;
    QMetaObject::Connection m_forwarding;
};

} // namespace

struct VtkRendererSession::Impl {
    std::shared_ptr<RenderThread> renderThread;
    std::shared_ptr<IRenderPickCapability> pickCapability;
    GraphicsRuntimeProfile graphicsRuntime;
    std::shared_ptr<VtkFrameExchange> exchange;
    std::atomic<bool> suspended{false};
    std::vector<QMetaObject::Connection> forwarding;

};

std::shared_ptr<VtkRendererSession> VtkRendererSession::create(
    const RendererSessionCreateInfo& createInfo) {
    registerVtkBackendModule();

    const auto& contextHandle = createInfo.graphicsContext;
    auto* surface = reinterpret_cast<QOffscreenSurface*>(createInfo.nativeRenderSurface);
    // Reject before acquiring a worker lifetime permit or transferring context
    // ownership. A worker that never starts cannot emit finished() to retire.
    if (!surface || !surface->isValid() || !createInfo.renderSurfaceOwner) {
        LOG_ERROR("VtkRendererSession: creation requires an owned GUI-created offscreen surface");
        return {};
    }
    if (!createInfo.document ||
        !createInfo.graphicsRuntime.hasDevice() ||
        createInfo.graphicsRuntime.api != GraphicsApi::OpenGL ||
        !contextHandle.isValid() ||
        contextHandle.api != GraphicsApi::OpenGL ||
        contextHandle.deviceIdentity != createInfo.graphicsRuntime.deviceIdentity ||
        contextHandle.ownership != NativeHandleOwnership::Transferred ||
        !GraphicsRuntime::instance().matches(
            contextHandle.api, contextHandle.deviceIdentity)) {
        LOG_ERROR(
            "VtkRendererSession: creation requires a transferred Qt OpenGL "
            "context matching the bound GraphicsRuntime device");
        return {};
    }

    auto impl = std::make_unique<Impl>();
    impl->graphicsRuntime = createInfo.graphicsRuntime;
    impl->renderThread = RenderThread::create(
        createInfo.physicalSize,
        createInfo.fpsMonitor,
        createInfo.rendererContext,
        createInfo.document);
    if (!impl->renderThread) {
        return {};
    }
    impl->exchange = impl->renderThread->frameExchange();
    impl->renderThread->setsurface(surface);
    impl->renderThread->setSurfaceOwner(createInfo.renderSurfaceOwner);
    impl->renderThread->setFramePolicy(createInfo.framePolicy);
    impl->pickCapability =
        VtkPickCapability::create(impl->renderThread);

    auto* context = reinterpret_cast<QOpenGLContext*>(contextHandle.nativeHandle);
    impl->renderThread->setcontext(context);
    context->moveToThread(impl->renderThread.get());

    auto session = guiOwned(
        new VtkRendererSession(std::move(impl)));
    const auto weak = std::weak_ptr<VtkRendererSession>(session);
    auto* worker = session->m_impl->renderThread.get();
    // The worker is the connection context. Lock a lease before touching the
    // receiver; disconnect alone does not wait for an in-flight direct callback.
    auto& connections = session->m_impl->forwarding;
    connections.push_back(connect(worker, &RenderThread::textureReady, worker, [weak] {
        if (auto lease = weak.lock()) emit lease->frameReady();
    }, Qt::DirectConnection));
    connections.push_back(connect(worker, &RenderThread::renderingFailed, worker, [weak](const QString& reason) {
        if (auto lease = weak.lock()) {
            LOG_ERROR("VTK presentation stopped: {}", reason.toStdString());
            emit lease->renderingFailed(reason);
        }
    }, Qt::DirectConnection));
    connections.push_back(connect(worker, &RenderThread::framePreparationStarted, worker, [weak] {
        if (auto lease = weak.lock()) emit lease->framePreparationStarted();
    }, Qt::DirectConnection));
    connections.push_back(connect(worker, &RenderThread::framePreparationFinished, worker, [weak] {
        if (auto lease = weak.lock()) emit lease->framePreparationFinished();
    }, Qt::DirectConnection));
    return session;
}

VtkRendererSession::VtkRendererSession(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl)) {}

VtkRendererSession::~VtkRendererSession() {
    if (m_impl && m_impl->renderThread) {
        setSuspended(true);
        for (const auto& connection : m_impl->forwarding) disconnect(connection);
        requestShutdown();
    }
}

GraphicsApi VtkRendererSession::graphicsApi() const noexcept {
    return GraphicsApi::OpenGL;
}

bool VtkRendererSession::isGraphicsContextValid() const noexcept {
    auto* context = m_impl && m_impl->renderThread
        ? m_impl->renderThread->getcontext()
        : nullptr;
    return context && context->isValid();
}

bool VtkRendererSession::createRenderSurface() {
    if (!isGraphicsContextValid()) {
        LOG_ERROR("VtkRendererSession: shared OpenGL context is unavailable");
        return false;
    }

    if (auto* existingSurface = m_impl->renderThread->getsurface()) {
        return existingSurface->isValid();
    }

    LOG_ERROR("VtkRendererSession: a GUI-created offscreen surface is required");
    return false;
}

void VtkRendererSession::start() {
    if (!m_impl || !m_impl->renderThread || m_impl->renderThread->isRunning()) {
        return;
    }

    m_impl->renderThread->moveToThread(m_impl->renderThread.get());
    m_impl->renderThread->start();
}

bool VtkRendererSession::isRunning() const noexcept {
    return m_impl && m_impl->renderThread && m_impl->renderThread->isRunning();
}

bool VtkRendererSession::shutdownBlocking(
    unsigned long waitMs,
    unsigned long terminateWaitMs) {
    if (!m_impl || !m_impl->renderThread) {
        return true;
    }

    requestShutdown();
    // A caller must never terminate the worker while Qt/GPU still owns leases.
    Q_UNUSED(terminateWaitMs);
    return m_impl->renderThread->wait(waitMs);
}

void VtkRendererSession::requestShutdown() {
    if (!m_impl || !m_impl->renderThread) {
        return;
    }
    m_impl->exchange->stop();
    QMetaObject::invokeMethod(
        m_impl->renderThread.get(), "shutDown", Qt::QueuedConnection);
}

void VtkRendererSession::requestResize(const QSize& physicalSize) {
    if (!m_impl || !m_impl->renderThread) {
        return;
    }
    QMetaObject::invokeMethod(
        m_impl->renderThread.get(), "resizeFBO", Qt::QueuedConnection,
        Q_ARG(QSize, physicalSize));
}

void VtkRendererSession::requestRender() {
    if (m_impl && m_impl->renderThread) {
        m_impl->renderThread->requestRender();
    }
}

void VtkRendererSession::setFramePolicy(FramePolicy policy) {
    if (m_impl && m_impl->renderThread)
        m_impl->renderThread->setFramePolicy(policy);
}

std::optional<PresentableFrame>
VtkRendererSession::tryAcquireReadyFrame() {
    return m_impl ? m_impl->exchange->acquire() : std::nullopt;
}

void VtkRendererSession::acknowledgeFrameAcquired(FrameId frameId) {
    if (m_impl && m_impl->exchange->installed(frameId))
        m_impl->renderThread->onFrameAcquired();
}

bool VtkRendererSession::acknowledgeFramePresented(FrameId frameId) {
    return m_impl && m_impl->exchange->ackPresented(frameId);
}

void VtkRendererSession::discardFrame(FrameId frameId) {
    if (m_impl && m_impl->exchange->discard(frameId))
        m_impl->renderThread->wakeFrameProgress();
}

void VtkRendererSession::releaseFrame(const FrameRelease& release) {
    if (m_impl && m_impl->exchange->release(release))
        m_impl->renderThread->wakeFrameProgress();
}

bool VtkRendererSession::requiresConsumerCompletion() const noexcept { return true; }

void VtkRendererSession::setSuspended(bool suspended) {
    if (!m_impl) return;
    m_impl->suspended.store(suspended, std::memory_order_release);
    m_impl->exchange->suspend(suspended);
    auto thread = m_impl->renderThread;
    if (!thread->isRunning()) { thread->setRenderingSuspended(suspended); return; }
    QMetaObject::invokeMethod(thread.get(), [thread, suspended] {
        thread->setRenderingSuspended(suspended);
        thread->wakeFrameProgress();
    }, Qt::QueuedConnection);
}

bool VtkRendererSession::isFrameReady() const noexcept {
    return m_impl && m_impl->renderThread && m_impl->renderThread->isFrameReady();
}

void VtkRendererSession::setVisualMode(RenderVisualMode mode) {
    if (!m_impl || !m_impl->renderThread) {
        return;
    }

    RenderingContext context;
    switch (mode) {
    case RenderVisualMode::Standard:
        context = RenderingContext::createStandardContext();
        break;
    case RenderVisualMode::Wireframe:
        context = RenderingContext::createWireframeContext();
        break;
    case RenderVisualMode::Simplified:
        context = RenderingContext::createSimplifiedContext();
        break;
    case RenderVisualMode::Highlight:
        context = RenderingContext::createHighlightContext();
        break;
    }
    m_impl->renderThread->setRenderingContext(context);
}

void VtkRendererSession::setDebugName(const QString& name) {
    if (m_impl && m_impl->renderThread) {
        m_impl->renderThread->setRenderThreadId(name);
    }
}

int VtkRendererSession::runtimeId() const noexcept {
    return m_impl && m_impl->renderThread
        ? m_impl->renderThread->getRealThreadId()
        : 0;
}

std::shared_ptr<IRenderPickCapability>
VtkRendererSession::pickCapability() const noexcept {
    return m_impl ? m_impl->pickCapability : nullptr;
}

} // namespace GPlatform::Rendering
