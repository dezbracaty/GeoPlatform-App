#pragma once

#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <AppRenderingRegistration.hpp>
#include <IRendererSession.hpp>
#include <QOffscreenSurface>
#include <QOpenGLContext>

#include <utility>

// Uses the same context transfer and session API available to SDK consumers.
inline std::shared_ptr<GeoPlatform::Rendering::IRendererSession> createOffscreenRenderer(
    QOpenGLContext& root, QStringView backend, QSize size,
    GeoPlatform::Rendering::RendererInstanceContext context,
    GeoPlatform::Rendering::AppPickEligibility pickEligibility = {}) {
    using namespace GeoPlatform::Rendering;
    const auto factory = makeAppViewportFactory(backend.toString(),
        std::make_shared<DocumentManagerReadView>(*DocumentManager::instance()), std::move(pickEligibility));
    const auto device = reinterpret_cast<DeviceIdentity>(root.shareGroup());
    if (!factory.createSession || !GraphicsRuntime::instance().configureApi(GraphicsApi::OpenGL) ||
        !GraphicsRuntime::instance().bindDevice(GraphicsApi::OpenGL, device)) return {};

    auto graphics = std::make_unique<QOpenGLContext>();
    graphics->setFormat(root.format());
    graphics->setShareContext(&root);
    if (!graphics->create()) return {};
    auto surface = std::make_shared<QOffscreenSurface>();
    surface->setFormat(graphics->format());
    surface->create();
    if (!surface->isValid()) return {};

    RendererSessionCreateInfo info;
    info.physicalSize = size;
    info.rendererContext = context;
    info.graphicsRuntime = GraphicsRuntime::instance().profile();
    info.graphicsContext = GraphicsContextHandle::transferred(
        GraphicsApi::OpenGL, device, reinterpret_cast<quintptr>(graphics.get()));
    info.nativeRenderSurface = reinterpret_cast<quintptr>(surface.get());
    info.renderSurfaceOwner = surface;
    auto session = factory.createSession(info);
    if (!session) return {};
    graphics.release();
    if (!root.makeCurrent(surface.get())) {
        session->requestShutdown();
        return {};
    }
    const bool ready = session->createRenderSurface();
    root.doneCurrent();
    if (!ready) session->requestShutdown();
    return ready ? session : nullptr;
}
