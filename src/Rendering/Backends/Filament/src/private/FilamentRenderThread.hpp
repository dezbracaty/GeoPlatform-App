#pragma once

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

namespace GPlatform::Rendering {

class FilamentRenderThread final : public QThread {
    Q_OBJECT

public:
    FilamentRenderThread(
        QOpenGLContext* context,
        QSize initialSize,
        RendererInstanceContext rendererContext = {},
        std::shared_ptr<IDocumentReadView> document = {},
        PickEligibility pickEligibility = {},
        QObject* parent = nullptr);
    ~FilamentRenderThread() override;

    bool hasValidContext() const noexcept;
    bool hasSurface() const noexcept;
    void setSurface(QOffscreenSurface* surface);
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
    void textureReady(unsigned int textureId, const QSize& size);
    void initializationFailed();
    void pickCompleted(const GPlatform::Rendering::RenderPickResult& result);

protected:
    void run() override;

private:
    FrameAttempt renderNext();
    void submitPickRequests(const QSize& viewportSize);
    void finishPick(RenderPickResult result,
                    std::uint64_t viewportGeneration,
                    std::uint64_t sceneGeneration);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    FrameScheduler m_frameScheduler;
};

} // namespace GPlatform::Rendering
