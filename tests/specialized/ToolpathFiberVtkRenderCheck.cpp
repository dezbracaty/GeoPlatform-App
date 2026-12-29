#include "OffscreenRendererFixture.hpp"
#include <AppDBTypes.hpp>
#include <AppRenderingRegistration.hpp>
#include <AppDBRegistration.hpp>
#include <ToolpathPreviewDB.hpp>
#include <CameraDB.hpp>
#include <WindowDB.hpp>
#include <DocumentManagerReadView.hpp>
#include <DocumentManager.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <FPSMonitor.hpp>
#include <Foundation/Log.h>
#include <ImmediateNotifyGuard.hpp>
#include <TransactionManager.hpp>
#include <VtkDBSyncFactory.hpp>

#include <vtkActor.h>
#include <vtkAssembly.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkProp3DCollection.h>
#include <vtkRenderer.h>

#include <QGuiApplication>
#include <QTemporaryDir>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QTest>
#include <QThread>
#include <QSurfaceFormat>
#include <QTimer>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <future>

class ReadbackCompleted final : public GeoPlatform::Rendering::IFrameCompletion {
public:
    GeoPlatform::Rendering::CompletionStatus poll() noexcept override {
        return GeoPlatform::Rendering::CompletionStatus::Complete;
    }
    bool wait() noexcept override { return true; }
};

namespace {
using namespace GeoPlatform::Rendering;
using namespace std::chrono_literals;
constexpr auto kProbeType = trans::TypeID{0x7f000005};

class PreviewProbeDB final : public AutoRegisterDB {
public:
    trans::TypeID getTypeID() const override { return kProbeType; }
    std::shared_ptr<AutoRegisterDB> clone() const override { return {}; }
};

class PreviewProbeSync final : public IDBSync {
public:
    void initialize(const DBInstanceID&, vtkSmartPointer<vtkRenderer> renderer,
                    std::shared_ptr<RenderThread> thread) override {
        m_vtkRenderer = std::move(renderer);
        m_renderThread = std::move(thread);
    }
    void cleanup(const DBInstanceID&) override {
        m_root = nullptr;
        sync.reset();
        m_vtkRenderer = nullptr;
        m_renderThread.reset();
    }
    void update(const DBInstanceID&, ChangeType, const std::string&) override {}
    void update(const DBInstanceID&, ChangeType, const trans::Prop&) override {}
    void setVisible(bool) override {}
    vtkSmartPointer<vtkObject> getPrimaryVTKObject() const override { return {}; }

    bool inspect(DBInstanceID id, bool retired) {
        if (!m_renderThread) {
            std::cerr << "Preview probe was not attached to the renderer\n";
            return false;
        }
        auto check = std::make_shared<std::packaged_task<bool(vtkGenericOpenGLRenderWindow*)>>(
            [this, id, retired](auto* window) {
                if (!isOnRenderThread() || !window || !QOpenGLContext::currentContext()) return false;
                if (retired) {
                    const bool staleVisibilityIgnored = m_root && !m_root->GetVisibility();
                    const bool removed = !findDBSync(id) && m_root &&
                        !m_vtkRenderer->HasViewProp(m_root) &&
                        !sync->getVTKProp() && !sync->ownsProp(m_root);
                    m_root = nullptr;
                    sync.reset();
                    std::cout << "cleanup removed=" << removed << " old visibility command ignored="
                              << staleVisibilityIgnored << " GL current=1\n";
                    return removed && staleVisibilityIgnored;
                }
                worker = QThread::currentThread();
                sync = findDBSync(id);
                if (!sync) return false;
                auto* root = vtkAssembly::SafeDownCast(sync->getVTKProp());
                if (!root || sync->getPrimaryVTKObject().GetPointer() != root ||
                    !sync->ownsProp(root) || root->GetPickable() ||
                    !m_vtkRenderer->HasViewProp(root)) return false;
                auto* children = root->GetParts();
                vtkCollectionSimpleIterator iterator;
                children->InitTraversal(iterator);
                int owned = 0;
                while (auto* child = children->GetNextProp3D(iterator)) {
                    auto* actor = vtkActor::SafeDownCast(child);
                    if (!actor || !sync->ownsProp(child) || child->GetPickable() ||
                        sync->partIdForProp(child).isValid()) return false;
                    if (!actor->GetMapper()) return false;
                    ++owned;
                }
                m_root = root;
                std::cout << "preview object=" << id.getValue()
                          << " owns root and " << owned << " non-pickable children\n";
                return owned == 3;
            });
        auto result = check->get_future();
        dispatchRenderCommand([check](auto* window, auto*) { (*check)(window); });
        return QTest::qWaitFor([&] { return result.wait_for(0s) == std::future_status::ready; }, 3000) &&
            result.get();
    }

    std::shared_ptr<IDBSync> sync;
    QThread* worker = nullptr;

private:
    vtkSmartPointer<vtkProp> m_root;
};

// The suspension event and this fence are posted to the same worker.
bool waitForWorker(QThread* worker) {
    if (!worker || worker->thread() != worker) return false;
    auto fence = std::make_shared<std::promise<void>>();
    auto result = fence->get_future();
    return QMetaObject::invokeMethod(worker, [fence] { fence->set_value(); }, Qt::QueuedConnection) &&
        result.wait_for(3s) == std::future_status::ready;
}
}

// Exercise the real backend, including glyph colors and filter-driven selection invalidation.
int main(int argc, char** argv) {
    GeoPlatform::Rendering::registerAppRendering();
    QTemporaryDir renderPreferences;
    if (!renderPreferences.isValid()) return 1;
    qputenv("GEOPLATFORM_CONFIG_ROOT", renderPreferences.path().toUtf8());
    QGuiApplication app(argc, argv);
    const auto vtkAntialiasing = GeoPlatform::Rendering::createAppVtkAntialiasingPreferences();
    const bool overlap = app.arguments().contains("--overlap");
    Log::setup(argv, QStringLiteral("ToolpathFiberVtkRenderCheck"));
    const auto logging = qScopeGuard([] { Log::shutdown(); });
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
    const auto previewId = preview->getDBInstanceID();
    const auto probe = std::make_shared<PreviewProbeSync>();
    if (!overlap && !VtkDBSyncFactory::getInstance().registerDBSync(
            kProbeType,
            [probe] { return probe; }, RendererRoleSets::Preview)) return 14;
    const auto probeDb = overlap ? nullptr : AutoRegisterDB::create<PreviewProbeDB>();
    if (!overlap && (!probeDb ||
        !DocumentManager::instance()->getDBInstance(probeDb->getDBInstanceID()))) return 14;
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
    if (!DocumentManager::instance()->registerDBInstance(window, AppDBTypes::WINDOW_DB).isValid()) return 4;
    if (!window->bindCameraId(camera->getDBInstanceID())) return 4;
    window->getCoordinateSystem()->setLogicalViewportSize({512,512}); window->updateActiveCamera();
    DocumentManager::instance()->setActiveWindow(window->getDBInstanceID());
    GeoPlatform::Rendering::RendererInstanceContext context;
    context.role = GeoPlatform::Rendering::RendererRole::Preview;
    context.cameraId = camera->getDBInstanceID(); context.windowId = window->getDBInstanceID();
    auto thread = createOffscreenRenderer(root, u"vtk", QSize(512, 512), context);
    if (!thread) return 3;
    const auto picker = thread->pickCapability();
    if (!picker) return 14;

    int result = 5, phase = 0, frames = 0;
    int picks = 0;
    double originalX = 0;
    QPointF pickPosition;
    bool checkingProbe = false;
    const auto inspect = [&](bool retired) {
        const QScopedValueRollback guard(checkingProbe, true);
        return probe->inspect(previewId, retired);
    };
    bool finished = false;
    QTimer heartbeat;
    heartbeat.setInterval(40);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { thread->requestRender(); });
    const auto finish = [&](int status) {
        if (finished) return;
        finished = true; result = status; heartbeat.stop();
        thread->requestShutdown(); app.quit();
    };
    QObject::connect(picker.get(), &IRenderPickCapability::pickCompleted, &app,
        [&](const RenderPickResult& pick) {
            if (finished) return;
            std::cout << "native pick " << pick.requestId << " status="
                      << static_cast<int>(pick.status) << " object="
                      << pick.payload.objectId.getValue() << '\n';
            if (pick.requestId != static_cast<std::uint64_t>(picks) ||
                pick.status != PickStatus::Miss || pick.payload.objectId.isValid() ||
                pick.payload.partId || pick.payload.subTarget) {
                finish(15);
            } else if (++picks == 2) {
                picker->requestPick({2, pickPosition, PickDetail::Surface});
            }
        }, Qt::QueuedConnection);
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
        if (checkingProbe) return;
        int purple = 0, blue = 0, orange = 0, cyan = 0, gold = 0;
        int purpleX = 0;
        QPointF purplePixel;
        for (int y=0; y<size.height(); ++y) for (int x=0; x<size.width(); ++x) {
            const auto c = image.pixelColor(x,y);
            if (c.red()>120 && c.blue()>170 && c.green()<120) {
                ++purple;
                purpleX += x;
                purplePixel = {(x + .5) / size.width(), 1.0 - (y + .5) / size.height()};
            }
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
        if ((phase == 3 || phase >= 6) &&
            (orange>3 || cyan>3 || purple>3 || blue>3 || gold>3)) { finish(10); return; }
        if (!overlap && phase == 0 && picks < 3) {
            if (picks == 0) {
                if (!inspect(false)) { finish(14); return; }
                picks = 1;
                pickPosition = purplePixel;
                picker->requestPick({1, pickPosition, PickDetail::Object});
            }
            return;
        }
        if (phase == 4 || phase == 5) {
            if (purple <= 50) { finish(16); return; }
            const double x = static_cast<double>(purpleX) / purple;
            if (phase == 4) originalX = x;
            if (phase == 5 && x <= originalX + 20) { finish(16); return; }
            std::cout << "path purple centroid x=" << x << '\n';
        }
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
        else if (overlap) finish(0);
        else if (phase == 4) {
            preview->setInspectedElementIndex(-1);
            preview->setHiddenExtrusionRoles({});
        }
        else if (phase == 5) preview->setPosition({8, 0, 0});
        else if (phase == 6) preview->setVisible(false);
        else if (phase == 7) {
            heartbeat.stop();
            thread->setSuspended(true);
            if (!waitForWorker(probe->worker)) { finish(17); return; }
            // Queue an old-generation command while suspended, then remove
            // the DB. The adapter processes the deletion before the FIFO.
            probe->sync->setVisible(true);
            if (!DocumentManager::instance()->unregisterDBInstance(previewId)) {
                finish(17);
                return;
            }
            thread->setSuspended(false);
            heartbeat.start();
        } else {
            finish(inspect(true) ? 0 : 18);
        }
    }, Qt::QueuedConnection);
    QTimer::singleShot(20000, &app, [&] { std::cerr << "Render timeout, phase " << phase << '\n'; finish(11); });
    thread->start(); heartbeat.start(); app.exec();
    thread->requestShutdown(); if (!thread->shutdownBlocking(5000, 0)) return 13;
    return result;
}
