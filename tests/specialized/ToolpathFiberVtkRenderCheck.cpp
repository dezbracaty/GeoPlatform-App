#include "OffscreenRendererFixture.hpp"
#include <AppRenderingRegistration.hpp>
#include <AppDBRegistration.hpp>
#include <ToolpathPreviewDB.hpp>
#include <CameraDB.hpp>
#include <WindowDB.hpp>
#include <DocumentManagerReadView.hpp>
#include <DocumentManager.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <FPSMonitor.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <TransactionManager.hpp>

#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QSurfaceFormat>
#include <QTimer>
#include <iostream>
#include <algorithm>
#include <cmath>

class ReadbackCompleted final : public GeoPlatform::Rendering::IFrameCompletion {
public:
    GeoPlatform::Rendering::CompletionStatus poll() noexcept override {
        return GeoPlatform::Rendering::CompletionStatus::Complete;
    }
    bool wait() noexcept override { return true; }
};

// Exercise the real backend, including glyph colors and filter-driven selection invalidation.
int main(int argc, char** argv) {
    GeoPlatform::Rendering::registerAppRendering();
    QGuiApplication app(argc, argv);
    const bool overlap = app.arguments().contains("--overlap");
    GeoPlatform::AppDB::registerModule();
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(4, 1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    QOpenGLContext root;
    root.setFormat(format);
    if (!root.create()) return 1;
    QOffscreenSurface surface;
    surface.setFormat(root.format()); surface.create();
    if (!root.makeCurrent(&surface)) return 2;
    root.doneCurrent();

    auto preview = trans::TransDB::create<GeoPlatform::ToolpathPreviewDB>();
    GeoPlatform::ToolpathPreviewData data;
    data.layers.push_back({0, 0, 4, .2f, .2f, 0});
    Vector3 points[]{{-20,-10,.2f},{-10,-10,.2f},{10,-10,.2f},{10,10,.2f},{-20,10,.2f}};
    if (overlap) points[3] = {-5,-10,.2f};
    for (int i = 0; i < 4; ++i) {
        GeoPlatform::ToolpathPreviewSegment s;
        s.startMm = points[i]; s.endMm = points[i+1]; s.id = i; s.runId = i+1;
        s.sourceCommandId = 10 + i*10;
        s.deposition = i == 0 ? GeoPlatform::ToolpathDepositionKind::ContinuousFiberPowered :
            i == 1 ? GeoPlatform::ToolpathDepositionKind::ContinuousFiberPassive : GeoPlatform::ToolpathDepositionKind::None;
        s.fiberPhase = i == 0 ? GeoPlatform::ToolpathFiberPhase::Powered : i == 1 ? GeoPlatform::ToolpathFiberPhase::Tail :
            i == 2 ? GeoPlatform::ToolpathFiberPhase::Finish : GeoPlatform::ToolpathFiberPhase::None;
        s.extrusionRole = i < 2 ? 20 : 0; s.fiberDisplayRole = i < 3 ? 20 : 0;
        s.widthMm = 1; s.heightMm = .2f;
        data.segments.push_back(s);
    }
    auto route = std::make_shared<GeoPlatform::ToolpathFiberRoute>();
    route->beginSourceLine = 1; route->cutSourceLine = 11; route->depletedSourceLine = 21; route->endSourceLine = 31;
    route->tailRanges.push_back({1,2}); route->finishRanges.push_back({2,3});
    for (int i = 0; i < 2; ++i) {
        GeoPlatform::ToolpathPreviewOption e;
        e.positionMm = points[i == 0 ? 1 : 2]; e.afterSegment = i+1;
        e.kind = i == 0 ? GeoPlatform::ToolpathEventKind::FiberCut : GeoPlatform::ToolpathEventKind::FiberDepleted;
        e.sourceCommandId = i == 0 ? 11 : 21; e.fiberDisplayRole = 20; e.fiberRoute = route;
        data.options.push_back(e);
    }
    preview->setPreviewData(std::move(data));
    preview->setColorMode(GeoPlatform::ToolpathPreviewColorMode::FeatureType);
    preview->setShowFiberCutPoints(true); preview->setHighlightFiberTail(true); preview->setShowFiberProcess(true);
    preview->setShowTravel(false);
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false); camera->setPosition({0,0,80}); camera->setTarget({0,0,0});
    camera->setUpVector({0,1,0}); camera->setAspectRatio(1); camera->setFieldOfView(35);
    auto window = trans::TransDB::create<WindowDB>();
    if (!window->bindCameraId(camera->getDBInstanceID())) return 4;
    window->getCoordinateSystem()->setLogicalViewportSize({512,512}); window->updateActiveCamera();
    DocumentManager::instance()->setActiveWindow(window->getDBInstanceID());
    GeoPlatform::Rendering::RendererInstanceContext context;
    context.role = GeoPlatform::Rendering::RendererRole::Preview;
    context.cameraId = camera->getDBInstanceID(); context.windowId = window->getDBInstanceID();
    auto thread = createOffscreenRenderer(root, u"vtk", QSize(512, 512), context);
    if (!thread) return 3;

    int result = 5, phase = 0, frames = 0;
    bool finished = false;
    QTimer heartbeat;
    heartbeat.setInterval(40);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { thread->requestRender(); });
    const auto finish = [&](int status) {
        if (finished) return;
        finished = true; result = status; heartbeat.stop();
        thread->requestShutdown(); app.quit();
    };
    QObject::connect(thread.get(), &GeoPlatform::Rendering::IRendererSession::frameReady, &app, [&] {
        if (finished) return;
        const auto acquired = thread->tryAcquireReadyFrame();
        if (!acquired) return;
        if (!acquired->hasTexture()) {
            thread->discardFrame(acquired->frameId);

            finish(6);
            return;
        }
        if (++frames < 5) {
            thread->discardFrame(acquired->frameId);

            return;
        }
        const auto texture = static_cast<GLuint>(acquired->nativeTexture);
        const auto size = acquired->pixelSize;
        thread->acknowledgeFrameAcquired(acquired->frameId);

        const auto release = [&] {
            thread->releaseFrame({acquired->frameId, std::make_shared<ReadbackCompleted>()});

        };
        if (!root.makeCurrent(&surface)) { release(); finish(6); return; }
        auto* gl = root.extraFunctions();
        GLuint frame = 0; gl->glGenFramebuffers(1, &frame); gl->glBindFramebuffer(GL_FRAMEBUFFER, frame);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        QImage image(size, QImage::Format_RGBA8888);
        gl->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0); gl->glDeleteFramebuffers(1, &frame); root.doneCurrent();
        // glReadPixels synchronously completed this test's GPU access.
        release();
        int purple = 0, blue = 0, orange = 0, cyan = 0, gold = 0;
        for (int y=0; y<size.height(); ++y) for (int x=0; x<size.width(); ++x) {
            const auto c = image.pixelColor(x,y);
            purple += c.red()>120 && c.blue()>170 && c.green()<120;
            // Main paths are lit, unlike emissive event glyphs: classify hue rather than exact RGB.
            blue += c.blue()>245 && std::abs(c.red()-70)<5 && std::abs(c.green()-155)<5;
            orange += c.red()>230 && c.green()>80 && c.green()<180 && c.blue()<90;
            cyan += c.blue()>200 && c.green()>180 && c.red()<110;
            gold += c.red()>130 && c.green()>100 && c.blue()<100 && c.red()>c.green() && c.red()<1.5*c.green();
        }
        std::cout << "phase " << phase << " purple=" << purple << " blue=" << blue << " cut=" << orange
                  << " depleted=" << cyan << " selected=" << gold << '\n';
        if ((phase == 0 || phase == 2) && !(purple>50 && blue>5 && (phase == 2 || (orange>5 && cyan>3)))) { finish(7); return; }
        if (phase == 1 && gold < 50) { finish(8); return; }
        if (phase == 2 && gold > 3) { finish(9); return; }
        if (phase == 3 && (orange>3 || cyan>3 || purple>3 || blue>3 || gold>3)) { finish(10); return; }
        TransientUpdateGuard transient;
        ImmediateNotifyGuard immediate;
        ++phase; frames = 0;
        if (phase == 1) {
            const auto& elements = preview->inspectionElements();
            for (std::size_t i=0; i<elements.size(); ++i)
                if (elements[i].kind == GeoPlatform::ToolpathPreviewDB::InspectionElement::Kind::Event && elements[i].index == 0)
                    preview->setInspectedElementIndex(int(i));
        } else if (phase == 2) preview->setShowFiberCutPoints(false);
        else if (phase == 3) { preview->setShowFiberCutPoints(true); preview->setHiddenExtrusionRoles({20}); }
        else finish(0);
    }, Qt::QueuedConnection);
    QTimer::singleShot(20000, &app, [&] { std::cerr << "Render timeout, phase " << phase << '\n'; finish(11); });
    thread->start(); heartbeat.start(); app.exec();
    thread->requestShutdown(); if (!thread->shutdownBlocking(5000, 0)) return 13;
    return result;
}
