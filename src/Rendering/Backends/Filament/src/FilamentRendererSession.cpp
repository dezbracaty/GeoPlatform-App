#include "FilamentRendererSession.hpp"

#include "FilamentRenderThread.hpp"

#include "Foundation/Log.h"

#include <QMetaObject>
#include <QHash>
#include <QGuiApplication>
#include <QMutex>
#include <QMutexLocker>
#include <QOffscreenSurface>
#include <QOpenGLContext>

#include <atomic>
#include <deque>
#include <utility>
#include <vector>

namespace GeoPlatform::Rendering {

namespace {

template<class T>
std::shared_ptr<T> guiOwned(T* object) {
    object->moveToThread(qGuiApp->thread());
    return std::shared_ptr<T>(object, [](T* value) {
        if (QThread::currentThread() == value->thread()) delete value;
        else value->deleteLater();
    });
}

class FilamentPickCapability final : public IRenderPickCapability {
public:
    static std::shared_ptr<FilamentPickCapability> create(
        const std::shared_ptr<FilamentRenderThread>& worker) {
        auto capability = guiOwned(new FilamentPickCapability(worker));
        connect(worker.get(), &FilamentRenderThread::pickCompleted, capability.get(),
            [weak = std::weak_ptr(capability)](const RenderPickResult& result) {
                if (auto lease = weak.lock()) emit lease->pickCompleted(result);
            }, Qt::DirectConnection);
        return capability;
    }

    PickFeatures capabilities() const noexcept override {
        return pickFeature(PickFeature::Object) |
               pickFeature(PickFeature::Surface);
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
    explicit FilamentPickCapability(const std::shared_ptr<FilamentRenderThread>& worker)
        : m_renderThread(worker) {}
    std::weak_ptr<FilamentRenderThread> m_renderThread;
};

} // namespace

struct FilamentRendererSession::Impl {
    std::shared_ptr<FilamentRenderThread> renderThread;
    std::shared_ptr<IRenderPickCapability> pickCapability;
    GraphicsRuntimeProfile graphicsRuntime;
    FrameId nextFrameId{1};
    std::atomic<bool> initializationFailed{false};
    std::atomic<bool> suspended{false};
    QMutex lifecycleMutex;
    QMutex frameMutex;
    bool terminal{};
    QHash<FrameId, unsigned int> frameTextures;
    std::deque<PresentableFrame> readyFrames;
    bool logFrameTiming{
        qEnvironmentVariableIntValue("GEOPLATFORM_FRAME_TIMING") != 0 ||
        qEnvironmentVariableIntValue("GEOPLATFORM_FILAMENT_FRAME_TIMING") != 0};
    std::uint64_t acquireProbeCount{0};
    std::uint64_t queueEmptyCount{0};
    std::uint64_t readyDepthTotal{0};
    std::uint64_t staleReadyDiscardCount{0};
    std::uint64_t overflowDiscardCount{0};
};

constexpr std::size_t kReadyQueueCapacity = 3;

std::shared_ptr<FilamentRendererSession> FilamentRendererSession::create(
    const RendererSessionCreateInfo& createInfo, std::shared_ptr<IDocumentReadView> document,
        AppPickEligibility eligibility) {
    const auto& contextHandle = createInfo.graphicsContext;
    if (!document ||
        !createInfo.graphicsRuntime.hasDevice() ||
        createInfo.graphicsRuntime.api != GraphicsApi::OpenGL ||
        !contextHandle.isValid() ||
        contextHandle.api != GraphicsApi::OpenGL ||
        contextHandle.deviceIdentity != createInfo.graphicsRuntime.deviceIdentity ||
        contextHandle.ownership != NativeHandleOwnership::Transferred ||
        !GraphicsRuntime::instance().matches(
            contextHandle.api, contextHandle.deviceIdentity)) {
        LOG_ERROR(
            "FilamentRendererSession: creation requires a transferred Qt "
            "OpenGL context matching the bound GraphicsRuntime device");
        return {};
    }

    auto* context = reinterpret_cast<QOpenGLContext*>(contextHandle.nativeHandle);
    auto* surface = reinterpret_cast<QOffscreenSurface*>(createInfo.nativeRenderSurface);
    if (!context || !context->isValid() || !surface || !surface->isValid() ||
        !createInfo.renderSurfaceOwner) {
        LOG_ERROR("FilamentRendererSession: requires a transferred context and a GUI-owned surface");
        return {};
    }

    auto impl = std::make_unique<Impl>();
    impl->graphicsRuntime = createInfo.graphicsRuntime;
    impl->renderThread = std::make_shared<FilamentRenderThread>(
        createInfo.physicalSize,
        createInfo.rendererContext, std::move(document), std::move(eligibility));
    impl->renderThread->setFramePolicy(createInfo.framePolicy);
    impl->pickCapability = FilamentPickCapability::create(impl->renderThread);
    auto session = guiOwned(new FilamentRendererSession(std::move(impl)));
    session->connectWorker(session);
    if (!session->m_impl->renderThread->adoptGraphics(context, surface, createInfo.renderSurfaceOwner)) {
        session->m_impl->renderThread->requestShutdown();
        return {};
    }
    return session;
}

FilamentRendererSession::FilamentRendererSession(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl)) {}

void FilamentRendererSession::connectWorker(const std::shared_ptr<FilamentRendererSession>& session) {
    const auto weak = std::weak_ptr(session);
    auto* renderThread = m_impl->renderThread.get();
    connect(renderThread, &FilamentRenderThread::textureReady,
            renderThread,
            [weak, renderThread](unsigned int textureId, const QSize& size, qint64 sceneSyncStartedNs) {
                const auto lease = weak.lock();
                if (!lease) {
                    renderThread->discardFrame(textureId);
                    return;
                }
                const auto& m_impl = lease->m_impl;
                QMutexLocker lifecycleLocker(&m_impl->lifecycleMutex);
                if (textureId == 0) {
                    return;
                }
                if (m_impl->terminal || m_impl->suspended.load(std::memory_order_acquire)) {
                    m_impl->renderThread->discardFrame(textureId);
                    return;
                }
                PresentableFrame frame;
                frame.api = GraphicsApi::OpenGL;
                frame.deviceIdentity = m_impl->graphicsRuntime.deviceIdentity;
                frame.nativeTexture = static_cast<quintptr>(textureId);
                frame.pixelSize = size;
                frame.frameId = m_impl->nextFrameId++;
                frame.sceneSyncStartedNs = sceneSyncStartedNs;
                FrameId overflowFrameId = 0;
                bool notifyPresenter = false;
                {
                    QMutexLocker locker(&m_impl->frameMutex);
                    m_impl->frameTextures.insert(frame.frameId, textureId);
                    notifyPresenter = m_impl->readyFrames.empty();
                    m_impl->readyFrames.push_back(frame);
                    if (m_impl->readyFrames.size() > kReadyQueueCapacity) {
                        overflowFrameId =
                            m_impl->readyFrames.front().frameId;
                        m_impl->readyFrames.pop_front();
                        if (m_impl->logFrameTiming) {
                            ++m_impl->overflowDiscardCount;
                        }
                    }
                }
                if (overflowFrameId != 0) {
                    lease->discardFrame(overflowFrameId);
                }
                lifecycleLocker.unlock();
                if (notifyPresenter) {
                    emit lease->frameReady();
                }
            },
            Qt::DirectConnection);
    connect(renderThread, &FilamentRenderThread::initializationFailed,
            renderThread,
            [weak](const QString& reason) {
                const auto lease = weak.lock();
                if (!lease) return;
                lease->m_impl->initializationFailed.store(
                    true, std::memory_order_release);
                emit lease->renderingFailed(reason);
            },
            Qt::DirectConnection);
}

FilamentRendererSession::~FilamentRendererSession() {
    if (m_impl && m_impl->renderThread) {
        requestShutdown();
    }
}

GraphicsApi FilamentRendererSession::graphicsApi() const noexcept {
    return GraphicsApi::OpenGL;
}

bool FilamentRendererSession::isGraphicsContextValid() const noexcept {
    return m_impl && m_impl->renderThread &&
           !m_impl->initializationFailed.load(std::memory_order_acquire) &&
           m_impl->renderThread->hasValidContext();
}

bool FilamentRendererSession::createRenderSurface() {
    if (!isGraphicsContextValid()) {
        LOG_ERROR("FilamentRendererSession: shared OpenGL context is unavailable");
        return false;
    }
    return m_impl->renderThread->hasSurface();
}

void FilamentRendererSession::start() {
    if (!m_impl || !m_impl->renderThread || m_impl->renderThread->isRunning()) {
        return;
    }
    if (!m_impl->renderThread->startRenderer()) {
        requestShutdown();
        emit renderingFailed(QStringLiteral("Filament worker could not start"));
    }
}

bool FilamentRendererSession::isRunning() const noexcept {
    return m_impl && m_impl->renderThread && m_impl->renderThread->isRunning();
}

bool FilamentRendererSession::shutdownBlocking(
    unsigned long waitMs,
    unsigned long terminateWaitMs) {
    Q_UNUSED(terminateWaitMs);
    requestShutdown();
    return !m_impl || !m_impl->renderThread || m_impl->renderThread->waitForShutdown(waitMs);
}

void FilamentRendererSession::requestShutdown() {
    if (m_impl && m_impl->renderThread) {
        std::deque<PresentableFrame> unused;
        {
            QMutexLocker lifecycleLocker(&m_impl->lifecycleMutex);
            QMutexLocker frameLocker(&m_impl->frameMutex);
            if (std::exchange(m_impl->terminal, true)) return;
            unused.swap(m_impl->readyFrames);
        }
        for (const auto& frame : unused) discardFrame(frame.frameId);
        m_impl->renderThread->requestShutdown();
    }
}

void FilamentRendererSession::requestResize(const QSize& physicalSize) {
    if (m_impl && m_impl->renderThread) {
        m_impl->renderThread->requestResize(physicalSize);
    }
}

void FilamentRendererSession::requestRender() {
    if (m_impl && m_impl->renderThread) {
        m_impl->renderThread->requestFrame();
    }
}

void FilamentRendererSession::setFramePolicy(FramePolicy policy) {
    if (m_impl && m_impl->renderThread)
        m_impl->renderThread->setFramePolicy(policy);
}

std::optional<PresentableFrame>
FilamentRendererSession::tryAcquireReadyFrame() {
    if (!m_impl) {
        return std::nullopt;
    }

    std::optional<PresentableFrame> acquired;
    bool report = false;
    std::uint64_t acquiredCount = 0;
    std::uint64_t emptyCount = 0;
    std::uint64_t staleDiscardCount = 0;
    std::uint64_t overflowDiscardCount = 0;
    double averageReadyDepth = 0.0;
    std::vector<FrameId> staleFrameIds;
    {
        QMutexLocker locker(&m_impl->frameMutex);
        if (m_impl->terminal) return std::nullopt;
        const auto readyDepth = m_impl->readyFrames.size();
        if (m_impl->readyFrames.empty()) {
            if (m_impl->logFrameTiming) {
                ++m_impl->queueEmptyCount;
            }
        } else {
            acquired = std::move(m_impl->readyFrames.back());
            m_impl->readyFrames.pop_back();
            staleFrameIds.reserve(m_impl->readyFrames.size());
            for (const auto& stale : m_impl->readyFrames) {
                staleFrameIds.push_back(stale.frameId);
            }
            if (m_impl->logFrameTiming) {
                m_impl->staleReadyDiscardCount += staleFrameIds.size();
            }
            m_impl->readyFrames.clear();
        }

        if (m_impl->logFrameTiming) {
            m_impl->readyDepthTotal += readyDepth;
        }
        if (m_impl->logFrameTiming && ++m_impl->acquireProbeCount == 240) {
            report = true;
            emptyCount = std::exchange(m_impl->queueEmptyCount, 0);
            acquiredCount = 240 - emptyCount;
            staleDiscardCount =
                std::exchange(m_impl->staleReadyDiscardCount, 0);
            overflowDiscardCount =
                std::exchange(m_impl->overflowDiscardCount, 0);
            averageReadyDepth =
                std::exchange(m_impl->readyDepthTotal, 0) / 240.0;
            m_impl->acquireProbeCount = 0;
        }
    }
    for (const auto staleFrameId : staleFrameIds) {
        discardFrame(staleFrameId);
    }
    if (report) {
        LOG_INFO(
            "FilamentRendererSession: presentation queue probes=240 "
            "acquired={} queueEmpty={} avgReadyDepth={:.2f} "
            "staleDiscarded={} overflowDiscarded={}",
            acquiredCount, emptyCount, averageReadyDepth,
            staleDiscardCount, overflowDiscardCount);
    }
    return acquired;
}

void FilamentRendererSession::acknowledgeFrameAcquired(FrameId frameId) {
    if (!m_impl || !m_impl->renderThread || frameId == 0) {
        return;
    }
    unsigned int textureId = 0;
    {
        QMutexLocker locker(&m_impl->frameMutex);
        textureId = m_impl->frameTextures.value(frameId, 0);
    }
    if (textureId != 0) {
        m_impl->renderThread->acknowledgeFrame(textureId);
    } else {
        LOG_ERROR(
            "FilamentRendererSession: acquired frame {} has no backend texture",
            frameId);
    }
}

void FilamentRendererSession::discardFrame(FrameId frameId) {
    if (!m_impl || !m_impl->renderThread || frameId == 0) {
        return;
    }
    unsigned int textureId = 0;
    {
        QMutexLocker locker(&m_impl->frameMutex);
        auto it = m_impl->frameTextures.find(frameId);
        if (it == m_impl->frameTextures.end()) {
            return;
        }
        textureId = it.value();
        m_impl->frameTextures.erase(it);
    }
    m_impl->renderThread->discardFrame(textureId);
}

void FilamentRendererSession::releaseFrame(const FrameRelease& release) {
    if (!m_impl || !m_impl->renderThread || !release.isValid()) {
        return;
    }
    unsigned int textureId = 0;
    {
        QMutexLocker locker(&m_impl->frameMutex);
        auto it = m_impl->frameTextures.find(release.frameId);
        if (it == m_impl->frameTextures.end()) {
            return;
        }
        textureId = it.value();
        m_impl->frameTextures.erase(it);
    }
    m_impl->renderThread->releaseFrame(
        textureId, release.consumerCompletion);
}

bool FilamentRendererSession::requiresConsumerCompletion() const noexcept {
    return true;
}

void FilamentRendererSession::setSuspended(bool suspended) {
    if (m_impl && m_impl->renderThread) {
        QMutexLocker lifecycleLocker(&m_impl->lifecycleMutex);
        m_impl->suspended.store(suspended, std::memory_order_release);
        m_impl->renderThread->setSuspended(suspended);
        if (suspended) {
            std::vector<FrameId> pendingFrameIds;
            {
                QMutexLocker frameLocker(&m_impl->frameMutex);
                pendingFrameIds.reserve(m_impl->readyFrames.size());
                for (const auto& frame : m_impl->readyFrames) {
                    pendingFrameIds.push_back(frame.frameId);
                }
                m_impl->readyFrames.clear();
            }
            for (const auto pendingFrameId : pendingFrameIds) {
                discardFrame(pendingFrameId);
            }
        }
    }
}

bool FilamentRendererSession::isFrameReady() const noexcept {
    return m_impl && m_impl->renderThread && m_impl->renderThread->isFrameReady();
}

void FilamentRendererSession::setVisualMode(RenderVisualMode) {
    // Scene material policy is added with the DB-to-Filament adapter. The
    // Session boundary is already stable and does not expose Filament types.
}

void FilamentRendererSession::setDebugName(const QString& name) {
    if (m_impl && m_impl->renderThread) {
        m_impl->renderThread->setDebugName(name);
    }
}

int FilamentRendererSession::runtimeId() const noexcept {
    return m_impl && m_impl->renderThread
        ? m_impl->renderThread->runtimeId()
        : 0;
}

std::shared_ptr<IRenderPickCapability>
FilamentRendererSession::pickCapability() const noexcept {
    return m_impl ? m_impl->pickCapability : nullptr;
}

} // namespace GeoPlatform::Rendering
