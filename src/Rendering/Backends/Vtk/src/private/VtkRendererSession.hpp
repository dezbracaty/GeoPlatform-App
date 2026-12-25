#pragma once

#include <IRendererSession.hpp>
#include <AppRendererBackend.hpp>

#include <memory>

namespace GeoPlatform::Rendering {

class VtkRendererSession final : public IRendererSession {
    Q_OBJECT

public:
    static std::shared_ptr<VtkRendererSession> create(
        const RendererSessionCreateInfo& createInfo, std::shared_ptr<IDocumentReadView> document);

    ~VtkRendererSession() override;

    GraphicsApi graphicsApi() const noexcept override;
    bool isGraphicsContextValid() const noexcept override;
    bool createRenderSurface() override;

    void start() override;
    bool isRunning() const noexcept override;
    bool shutdownBlocking(
        unsigned long waitMs, unsigned long terminateWaitMs) override;
    void requestShutdown() override;
    bool supportsDeferredShutdown() const noexcept override { return true; }

    void requestResize(const QSize& physicalSize) override;
    void requestRender() override;
    void setFramePolicy(FramePolicy policy) override;
    std::optional<PresentableFrame> tryAcquireReadyFrame() override;
    void acknowledgeFrameAcquired(FrameId frameId) override;
    bool acknowledgeFrameOutput(FrameId frameId) override;
    void discardFrame(FrameId frameId) override;
    void releaseFrame(const FrameRelease& release) override;
    bool requiresConsumerCompletion() const noexcept override;
    void setSuspended(bool suspended) override;
    bool isFrameReady() const noexcept override;

    void setVisualMode(RenderVisualMode mode) override;
    void setDebugName(const QString& name) override;
    int runtimeId() const noexcept override;
    std::shared_ptr<IRenderPickCapability> pickCapability() const noexcept override;

private:
    struct Impl;

    explicit VtkRendererSession(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

} // namespace GeoPlatform::Rendering
