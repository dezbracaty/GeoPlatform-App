#pragma once

#include <AppRendererBackend.hpp>

#include <FrameSynchronization.hpp>
#include <FrameScheduler.hpp>
#include <RendererInstanceContext.hpp>
#include <RenderPickTypes.hpp>

#include <QMutex>
#include <QQueue>
#include <QSet>
#include <QSize>
#include <QString>
#include <QThread>

#include <atomic>
#include <memory>

class QOffscreenSurface;
class QOpenGLContext;
class IDocumentReadView;

namespace GeoPlatform::Rendering {

class FilamentRenderThread final : public QThread,
    public std::enable_shared_from_this<FilamentRenderThread> {
    Q_OBJECT

public:
    FilamentRenderThread(
        QSize initialSize,
        RendererInstanceContext rendererContext = {},
        std::shared_ptr<IDocumentReadView> document = {},
        AppPickEligibility pickEligibility = {},
        QObject* parent = nullptr);
    ~FilamentRenderThread() override;

    bool hasValidContext() const noexcept;
    bool hasSurface() const noexcept;
    bool adoptGraphics(QOpenGLContext* context, QOffscreenSurface* surface,
                       std::shared_ptr<void> surfaceOwner);
    bool startRenderer();
#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
    void skipFirstFrameForTest();
#endif
    void requestShutdown();
    bool waitForShutdown(unsigned long waitMs);
    void setFramePolicy(FramePolicy policy);
    void requestFrame();
    void acknowledgeFrame(unsigned int textureId);
    void discardFrame(unsigned int textureId);
    void releaseFrame(
        unsigned int textureId,
        FrameCompletion consumerCompletion);
    void requestResize(const QSize& physicalSize);
    void setSuspended(bool suspended);
    bool isFrameReady() const noexcept;
    int runtimeId() const noexcept;
    void setDebugName(const QString& name);
    void requestPick(const RenderPickRequest& request);
    void cancelPick(std::uint64_t requestId);
    void cancelAllPicks();

public slots:
    void shutDown();

signals:
#ifdef GEOPLATFORM_FILAMENT_FRAME_TESTS
    void frameSkippedForTest();
#endif
    void textureReady(unsigned int textureId, const QSize& size, qint64 sceneSyncStartedNs);
    void initializationFailed(const QString& reason = QStringLiteral("Filament worker failed"));
    void pickCompleted(const GeoPlatform::Rendering::RenderPickResult& result);

protected:
    void run() override;

private:
    void advanceDrain();
    void failDrain(const char* reason);
    FrameAttempt renderNext();
    void submitPickRequests(const QSize& viewportSize);
    void finishPick(RenderPickResult result,
                    std::uint64_t viewportGeneration,
                    std::uint64_t sceneGeneration);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    FrameScheduler m_frameScheduler;
};

} // namespace GeoPlatform::Rendering
