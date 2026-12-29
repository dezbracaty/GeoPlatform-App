#include "OffscreenRendererFixture.hpp"
#include <AppDBTypes.hpp>

#include <ActorDB.hpp>
#include <ActorDBSync.hpp>
#include <AppRenderingRegistration.hpp>
#include <CameraDB.hpp>
#include <RenderPickViewportHost.hpp>
#include <VtkDBSyncFactory.hpp>
#include <WidgetDBSync.hpp>
#include <WindowDB.hpp>
#include <vtkCubeSource.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <QGuiApplication>
#include <QOpenGLFunctions>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef GEOPLATFORM_TEST_FILAMENT_EXTENSION
int runFilamentDBSyncExtensionCheck(int argc, char** argv);
#endif
int runVtkPreviewScopeCheck(QGuiApplication& app, bool defaultPolicy);

using namespace GeoPlatform::Rendering;
namespace {
constexpr trans::TypeID kActorType = trans::TypeID{0x7f000002};
constexpr trans::TypeID kWidgetType = trans::TypeID{0x7f000004};
constexpr int kSecondHandle = 37;
constexpr int kLogicalSize = 96;
std::atomic_bool wrongThread{false};
std::atomic_bool widgetDestroyed{false};
std::atomic<float> renderedExtent{0};

vtkSmartPointer<vtkActor> makeCube(vtkSmartPointer<vtkCubeSource> source) {
    auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
    mapper->SetInputConnection(source->GetOutputPort());
    auto actor = vtkSmartPointer<vtkActor>::New();
    actor->SetMapper(mapper);
    return actor;
}

class ConsumerActorDB final : public ActorDB {
public:
    trans::TypeID getTypeID() const override { return kActorType; }
    bool needsVTKSync() const override { return true; }
    std::shared_ptr<AutoRegisterDB> clone() const override { return {}; }
    BoundingBox localBounds() const override {
        const float half = getExtent() * .5f;
        return {{-half,-half,-half},{half,half,half},true};
    }
    std::optional<PickHit> intersectPickRay(const Vector3&, const Vector3&, float) const override {
        return std::nullopt;
    }
    FIELD_PROPERTY_SIMPLE(ConsumerActorDB, float, Extent, notifyGeometryChange)
    void initializeSubActorProperties() override {
        setPropertySafe(PROP_Extent(), 2.0f);
    }
};

class ConsumerActorSync final : public ActorDBSync {
protected:
    bool isGeometryProperty(std::string_view name) const override { return name == "Extent"; }
    void createActor() override {
        auto source = vtkSmartPointer<vtkCubeSource>::New();
        m_source = source;
        m_actor = makeCube(source);
    }
    void updateGeometry(const std::string&) override {
        if (!isOnRenderThread()) wrongThread = true;
        const auto db = documentDB<ConsumerActorDB>(m_id);
        auto* source = vtkCubeSource::SafeDownCast(m_source);
        if (!db || !source) return;
        source->SetXLength(db->getExtent());
        source->SetYLength(db->getExtent());
        source->SetZLength(db->getExtent());
        source->Update();
        renderedExtent = db->getExtent();
    }
};

class ConsumerWidgetDB final : public WidgetDB {
public:
    trans::TypeID getTypeID() const override { return kWidgetType; }
    std::shared_ptr<AutoRegisterDB> clone() const override { return {}; }
};

class ConsumerWidgetSync final : public WidgetDBSync {
public:
    ~ConsumerWidgetSync() override { widgetDestroyed = true; }
    // World-space handles share the main camera, as the production gizmos do.
    RenderLayer getDefaultRenderLayer() const override { return RenderLayer::OVERLAY; }
    bool isWidget() const override { return true; }
    bool ownsProp(vtkSmartPointer<vtkProp> prop) const override {
        return prop && std::find(m_widgetProps.begin(), m_widgetProps.end(), prop) != m_widgetProps.end();
    }
    int identifyWidgetPart(vtkSmartPointer<vtkActor> actor) const override {
        if (m_widgetProps.size() != 2) return -1;
        if (m_widgetProps[0].GetPointer() == actor.GetPointer()) return 11;
        return m_widgetProps[1].GetPointer() == actor.GetPointer() ? kSecondHandle : -1;
    }
    bool highlightPart(int part, const VisualStyle&) override {
        if (!isOnRenderThread()) wrongThread = true;
        if (part != kSecondHandle || m_widgetProps.size() != 2) return false;
        vtkActor::SafeDownCast(m_widgetProps[1])->GetProperty()->SetColor(0, 1, 0);
        return true;
    }

protected:
    void createWidget() override {
        if (!isOnRenderThread()) wrongThread = true;
        const auto window = documentDB<WindowDB>(windowId());
        if (!window || !m_vtkRenderer) return;
        const int physicalWidth = m_vtkRenderer->GetSize()[0];
        if (physicalWidth <= 0) return;
        for (int side : {-1, 1}) {
            auto source = vtkSmartPointer<vtkCubeSource>::New();
            source->SetCenter(side, 0, 0);
            const double width = 0.8 * window->getDevicePixelRatio() * kLogicalSize
                / physicalWidth;
            source->SetXLength(width);
            source->SetZLength(0.8);
            auto actor = makeCube(source);
            actor->GetProperty()->LightingOff();
            if (side < 0) actor->GetProperty()->SetColor(0, 0, 1);
            else actor->GetProperty()->SetColor(1, 0, 0);
            addWidgetProp(actor);
        }
    }
    void onWidgetPropertyChanged(const std::string&) override {}
};

using Pixel = std::array<unsigned char, 4>;

bool isDominant(const Pixel& pixel, int channel) {
    return pixel[channel] > pixel[(channel + 1) % 3] + 50 &&
        pixel[channel] > pixel[(channel + 2) % 3] + 50;
}

struct Scanline {
    FrameId id = 0;
    std::vector<Pixel> pixels;

    int objectWidth() const {
        return pixels.empty() ? 0 : static_cast<int>(std::count_if(
            pixels.begin(), pixels.end(), [&](const Pixel& pixel) { return pixel != pixels.front(); }));
    }

    int colorWidth(int channel) const {
        return static_cast<int>(std::count_if(pixels.begin(), pixels.end(),
            [channel](const Pixel& pixel) { return isDominant(pixel, channel); }));
    }
};

bool readScanline(QOpenGLContext& context, QOffscreenSurface& surface,
                  const PresentableFrame& frame, QSize size, Scanline& latest) {
    if (!frame.hasTexture() || frame.pixelSize != size || !context.makeCurrent(&surface)) return false;
    auto* gl = context.functions();
    GLuint framebuffer = 0;
    gl->glGenFramebuffers(1, &framebuffer);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               static_cast<GLuint>(frame.nativeTexture), 0);
    const bool complete = gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        latest.id = frame.frameId;
        latest.pixels.resize(static_cast<std::size_t>(size.width()));
        gl->glReadPixels(0, size.height() / 2, size.width(), 1, GL_RGBA, GL_UNSIGNED_BYTE,
                         latest.pixels.data());
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->glDeleteFramebuffers(1, &framebuffer);
    context.doneCurrent();
    return complete;
}

int runVtkCheck(QGuiApplication& app, int widgetDpr) {
    registerAppRendering();
    auto& document = *DocumentManager::instance();
    auto& factory = VtkDBSyncFactory::getInstance();
    std::shared_ptr<ConsumerActorDB> actor;
    std::shared_ptr<ConsumerWidgetDB> widget;
    if (widgetDpr) {
        if (!factory.registerDBSync(kWidgetType,
                [] { return std::make_shared<ConsumerWidgetSync>(); }, RendererRoleSets::Prepare)) return 1;
        widget = AutoRegisterDB::create<ConsumerWidgetDB>();
        if (!widget) return 2;
    } else {
        if (!factory.registerDBSync(kActorType,
                [] { return std::make_shared<ConsumerActorSync>(); }, RendererRoleSets::Prepare)) return 1;
        actor = AutoRegisterDB::create<ConsumerActorDB>();
        if (!actor) return 2;
    }

    const auto id = widget ? widget->getDBInstanceID() : actor->getDBInstanceID();
    int dpr = widget ? widgetDpr : 1;
    QSize size(kLogicalSize * dpr, kLogicalSize * dpr);
    auto window = AutoRegisterDB::create<WindowDB>();
    auto camera = AutoRegisterDB::create<CameraDB>();
    if (!window || !camera) return 2;
    window->setDevicePixelRatio(dpr);
    window->setViewportSize({static_cast<float>(size.width()), static_cast<float>(size.height())});
    // WindowDB is registered explicitly by the production viewport as well.
    if (!document.registerDBInstance(window, AppDBTypes::WINDOW_DB).isValid()) return 2;
    camera->setPosition({0,-6, widget ? 0.0f : 4.0f});
    camera->setTarget({0,0,0});
    camera->setUpVector({0,0,1});
    if (widget) {
        camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
        camera->setOrthographicSize(4.0f);
    }

    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(4,1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    format.setStencilBufferSize(8);
    QOpenGLContext root;
    root.setFormat(format);
    if (!root.create()) return 3;
    QOffscreenSurface readback;
    readback.setFormat(root.format());
    readback.create();
    if (!readback.isValid()) return 3;

    RendererInstanceContext context;
    context.role = RendererRole::Prepare;
    context.windowId = window->getDBInstanceID();
    context.cameraId = camera->getDBInstanceID();
    const auto session = createOffscreenRenderer(root, u"vtk", size, context);
    if (!session) return 4;
    const auto picker = session->pickCapability();
    auto& picks = renderPickService();
    const auto viewId = RenderPickViewportHost::allocateViewId();
    RenderPickViewportHost::attach({viewId, context.windowId, 1, context.role,
        {{kLogicalSize, kLogicalSize}, size, static_cast<qreal>(dpr)}, true, picker});
    auto detach = qScopeGuard([&] { RenderPickViewportHost::detach(viewId, 1); });
    const auto pickView = picks.viewport(viewId);
    if (!picker || !pickView ||
        (widget && !(pickView->features & pickFeature(PickFeature::SubTarget)))) return 4;

    Scanline latest;
    QString renderError;
    std::optional<RenderPickResult> picked;
    QObject::connect(session.get(), &IRendererSession::renderingFailed, &app,
        [&](const QString& reason) { renderError = reason; }, Qt::QueuedConnection);
    QObject::connect(session.get(), &IRendererSession::frameReady, &app, [&] {
        const auto frame = session->tryAcquireReadyFrame();
        if (!frame) return;
        // Frames queued before a resize can still arrive. Only the new
        // native target size is evidence for the post-resize check.
        if (frame->pixelSize == size && !readScanline(root, readback, *frame, size, latest)) {
            renderError = QStringLiteral("could not read VTK frame");
        }
        // The readback completed before discarding the shared texture.
        session->discardFrame(frame->frameId);
    }, Qt::QueuedConnection);
    const auto completion = QObject::connect(&picks, &RenderPickService::pickCompleted, &app,
        [&](const RenderPickSnapshot& snapshot) {
            if (snapshot.viewId == viewId) picked = snapshot.result;
        });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(completion); });

    const auto expectFrame = [&](const char* stage, FrameId after, auto matches) {
        const bool ready = QTest::qWaitFor([&] {
            return !renderError.isEmpty() || (latest.id > after && matches());
        }, 4000);
        auto& output = ready && renderError.isEmpty() ? std::cout : std::cerr;
        output << stage << " viewport=" << size.width() << 'x' << size.height()
               << " DPR=" << dpr << " frame=" << latest.id << " after=" << after
               << " object span=" << latest.objectWidth() << " RGB spans="
               << latest.colorWidth(0) << ',' << latest.colorWidth(1) << ',' << latest.colorWidth(2)
               << ' ' << qPrintable(renderError) << '\n';
        return ready && renderError.isEmpty();
    };

    const auto expectPick = [&](const char* stage, double x, PickDetail detail, bool hit,
                                std::optional<std::uint32_t> subTarget = {}) {
        picked.reset();
        const auto requestId = picks.request(viewId,
            {qRound(x * kLogicalSize), kLogicalSize / 2}, 0, detail);
        if (!requestId) return false;
        const bool ready = QTest::qWaitFor([&] {
            return picked.has_value() || !renderError.isEmpty();
        }, 3000);
        if (!ready || !picked || !renderError.isEmpty()) {
            std::cerr << stage << " pick failed " << qPrintable(renderError) << '\n';
            return false;
        }
        std::cout << stage << " status=" << static_cast<int>(picked->status)
                  << " object=" << picked->payload.objectId.getValue()
                  << " subTarget=" << (picked->payload.subTarget
                      ? std::to_string(*picked->payload.subTarget) : "none") << '\n';
        return picked->requestId == requestId && picked->windowId == context.windowId &&
            picked->status == (hit ? PickStatus::Hit : PickStatus::Miss) &&
            picked->payload.objectId == (hit ? id : DBInstanceID{}) &&
            picked->payload.subTarget == subTarget;
    };

    const double secondHandleX = .75;
    const auto verifyActor = [&] {
        if (!expectFrame("Actor initial", 0, [&] { return latest.objectWidth() > 0; }) ||
            !expectPick("Actor initial", .5, PickDetail::Surface, true)) return false;
        const int initialWidth = latest.objectWidth();
        const FrameId before = latest.id;
        actor->setExtent(3.0f);
        if (!expectFrame("Actor updated before pick", before, [&] {
                return renderedExtent == 3.0f && latest.objectWidth() > initialWidth + 4;
            }) || !expectPick("Actor updated", .5, PickDetail::Object, true) ||
            !expectPick("Actor updated", .5, PickDetail::Surface, true) ||
            !picks.latest(viewId, 0, PickDetail::Surface)) return false;

        const auto beforeResize = latest.id;
        dpr = 2;
        size = QSize(kLogicalSize * dpr, kLogicalSize * dpr);
        RenderPickViewportHost::updateMetrics(viewId, 1,
            {{kLogicalSize, kLogicalSize}, size, static_cast<qreal>(dpr)});
        if (picks.latest(viewId, 0, PickDetail::Surface)) return false;
        window->setDevicePixelRatio(dpr);
        window->setViewportSize({static_cast<float>(size.width()), static_cast<float>(size.height())});
        session->requestResize(size);
        return expectFrame("Actor resized native frame before pick", beforeResize,
                           [&] { return latest.objectWidth() > 0; }) &&
            expectPick("Actor resized", .5, PickDetail::Surface, true);
    };

    const auto verifyWidget = [&] {
        const auto handlesPresent = [&](int rightChannel) {
            return latest.colorWidth(2) >= 15 * dpr && latest.colorWidth(rightChannel) >= 15 * dpr &&
                isDominant(latest.pixels[size.width() / 4], 2) &&
                isDominant(latest.pixels[size.width() * 3 / 4], rightChannel);
        };
        if (!expectFrame("Widget two handles", 0, [&] { return handlesPresent(0); }) ||
            !expectPick("Widget first handle", .25, PickDetail::Object, true, 11) ||
            !expectPick("Widget second handle", secondHandleX, PickDetail::Object, true, kSecondHandle)) {
            return false;
        }
        const FrameId before = latest.id;
        widget->setHoveredPart(kSecondHandle);
        return expectFrame("Widget second handle green before pick", before,
                   [&] { return handlesPresent(1) && latest.colorWidth(0) == 0; }) &&
            expectPick("Widget hovered second handle", secondHandleX, PickDetail::Surface, true, kSecondHandle);
    };

    // Both extensions use the same visibility and retirement contract.
    const auto verifyLifecycle = [&](auto& db, double x, std::optional<std::uint32_t> part) {
        const auto visible = [&] {
            return widget ? latest.colorWidth(1) >= 15 * dpr : latest.objectWidth() > 0;
        };
        FrameId before = latest.id;
        db->setVisible(false);
        if (!expectFrame("Hidden before pick", before, [&] { return latest.objectWidth() == 0; }) ||
            !expectPick("Hidden", x, PickDetail::Object, false)) return false;
        before = latest.id;
        db->setVisible(true);
        if (!expectFrame("Visible again before pick", before, visible) ||
            !expectPick("Restored", x, PickDetail::Object, true, part)) return false;
        before = latest.id;
        return document.unregisterDBInstance(id) &&
            expectFrame("Deleted before pick", before, [&] {
                return latest.objectWidth() == 0 && (!widget || widgetDestroyed);
            }) &&
            expectPick("Deleted", x, PickDetail::Object, false);
    };

    session->start();
    session->requestRender(); // Bootstrap only; mutations must produce their own frames.
    const bool passed = widget
        ? verifyWidget() && verifyLifecycle(widget, secondHandleX, kSecondHandle)
        : verifyActor() && verifyLifecycle(actor, .5, {});
    RenderPickViewportHost::detach(viewId, 1);
    detach.dismiss();
    if (!session->shutdownBlocking(5000, 0)) return 5;
    return passed && !wrongThread ? 0 : 6;
}
}

int main(int argc, char** argv) {
    const std::string_view mode = argc == 2 ? argv[1] : "";
#ifdef GEOPLATFORM_TEST_FILAMENT_EXTENSION
    if (mode == "--filament" || mode == "--filament-default" || mode == "--filament-app-non-actor") {
        return runFilamentDBSyncExtensionCheck(argc, argv);
    }
#endif
    QTemporaryDir renderPreferences;
    if (!renderPreferences.isValid()) return 1;
    qputenv("GEOPLATFORM_CONFIG_ROOT", renderPreferences.path().toUtf8());
    QGuiApplication app(argc, argv);
    const auto vtkAntialiasing = createAppVtkAntialiasingPreferences();
    if (mode == "--vtk-preview-scope") return runVtkPreviewScopeCheck(app, false);
    if (mode == "--vtk-preview-default") return runVtkPreviewScopeCheck(app, true);
    if (mode == "--vtk-widget-dpr1") return runVtkCheck(app, 1);
    if (mode == "--vtk-widget-dpr2") return runVtkCheck(app, 2);
    return runVtkCheck(app, 0);
}
