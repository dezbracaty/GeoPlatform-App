#include <DocumentManager.hpp>
#include "OffscreenRendererFixture.hpp"
#include <AppDBTypes.hpp>
#include "TestModelGraphFixture.hpp"

#include <AppRenderingRegistration.hpp>
#include <CameraDB.hpp>
#include <DBRelationsRegistration.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <PrintBedDB.hpp>
#include <ToolpathPreviewDB.hpp>
#include <VtkDBSyncFactory.hpp>
#include <WindowDB.hpp>

#include <QGuiApplication>
#include <QOpenGLFunctions>
#include <QTest>

#include <array>
#include <iostream>
#include <optional>

namespace {
using namespace GeoPlatform::Rendering;
using Scope = WindowDB::PlatePreviewScope;
constexpr int kSize = 192;
constexpr unsigned kLeft = 1;
constexpr unsigned kRight = 2;
constexpr unsigned kBoth = kLeft | kRight;

std::shared_ptr<GeoPlatform::ToolpathPreviewDB> makePath(float y) {
    GeoPlatform::ToolpathPreviewData data;
    data.layers.push_back({0, 0, 1, .2f, .2f, 0});
    GeoPlatform::ToolpathPreviewSegment segment;
    segment.startMm = {-7, y, .2f};
    segment.endMm = {7, y, .2f};
    segment.runId = 1;
    segment.sourceCommandId = 1;
    segment.widthMm = 1.5f;
    segment.heightMm = .2f;
    segment.extrusionRole = segment.fiberDisplayRole = 20;
    segment.deposition = GeoPlatform::ToolpathDepositionKind::ContinuousFiberPowered;
    segment.fiberPhase = GeoPlatform::ToolpathFiberPhase::Powered;
    data.segments.push_back(segment);
    auto path = AutoRegisterDB::create<GeoPlatform::ToolpathPreviewDB>();
    path->setPreviewData(std::move(data));
    path->setColorMode(GeoPlatform::ToolpathPreviewColorMode::FeatureType);
    return path;
}

struct Observation {
    FrameId frame = 0;
    unsigned models = 0;
    unsigned paths = 0;
};

bool readFrame(QOpenGLContext& context, QOffscreenSurface& surface,
               const PresentableFrame& frame, Observation& observed) {
    if (!frame.hasTexture() || frame.pixelSize != QSize(kSize, kSize) ||
        !context.makeCurrent(&surface)) return false;
    auto* gl = context.functions();
    GLuint fbo = 0;
    gl->glGenFramebuffers(1, &fbo);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               static_cast<GLuint>(frame.nativeTexture), 0);
    const bool complete = gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    using Pixel = std::array<unsigned char, 4>;
    std::array<Pixel, kSize * kSize> pixels;
    if (complete) {
        gl->glReadPixels(0, 0, kSize, kSize, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->glDeleteFramebuffers(1, &fbo);
    context.doneCurrent();
    if (!complete) return false;

    const auto row = kSize * (kSize / 2);
    const auto background = pixels[row + kSize / 2];
    const unsigned models = (pixels[row + kSize * 3 / 10] != background ? kLeft : 0) |
                            (pixels[row + kSize * 7 / 10] != background ? kRight : 0);
    std::array<int, 2> cyan{};
    for (std::size_t index = 0; index < pixels.size(); ++index) {
        const auto& p = pixels[index];
        if (p[1] > p[0] + 65 && p[2] > p[0] + 75) {
            ++cyan[index < pixels.size() / 2 ? 0 : 1];
        }
    }
    observed = {frame.frameId, models, (cyan[0] > 8 ? kLeft : 0) |
                                      (cyan[1] > 8 ? kRight : 0)};
    return true;
}

struct View {
    std::shared_ptr<WindowDB> db;
    std::shared_ptr<IRendererSession> session;
    std::shared_ptr<IRenderPickCapability> picker;
    Observation observed;
    QString error;
    std::optional<RenderPickResult> pick;

    bool start(QGuiApplication& app, QOpenGLContext& root, QOffscreenSurface& surface) {
        auto camera = AutoRegisterDB::create<CameraDB>();
        camera->setOrbitMode(false);
        camera->setPosition({0, 0, 80});
        camera->setTarget({0, 0, 0});
        camera->setUpVector({0, 1, 0});
        camera->setFieldOfView(35);
        db->setViewportSize({kSize, kSize});
        if (!db->bindCameraId(camera->getDBInstanceID())) return false;
        session = createOffscreenRenderer(root, u"vtk", {kSize, kSize},
            {RendererRole::Preview, db->getDBInstanceID(), camera->getDBInstanceID()});
        if (!session) return false;
        picker = session->pickCapability();
        if (!picker) return false;
        QObject::connect(session.get(), &IRendererSession::frameReady, &app, [&, this] {
            const auto frame = session->tryAcquireReadyFrame();
            if (!frame) return;
            if (!readFrame(root, surface, *frame, observed)) error = QStringLiteral("readback failed");
            session->discardFrame(frame->frameId);
        }, Qt::QueuedConnection);
        QObject::connect(session.get(), &IRendererSession::renderingFailed, &app,
            [this](const QString& reason) { error = reason; }, Qt::QueuedConnection);
        QObject::connect(picker.get(), &IRenderPickCapability::pickCompleted, &app,
            [this](const RenderPickResult& value) { pick = value; }, Qt::QueuedConnection);
        session->start();
        session->requestRender(); // Bootstrap. Later changes must wake the renderer.
        return true;
    }
};

bool expectFrame(const char* step, View& view, FrameId after, unsigned models, unsigned paths) {
    const bool ready = QTest::qWaitFor([&] {
        const auto& image = view.observed;
        return !view.error.isEmpty() ||
            (image.frame > after && image.models == models && image.paths == paths);
    }, 4500);
    std::cout << step << " view=" << view.db->getDBInstanceID().getValue()
              << " frame=" << view.observed.frame << " after=" << after
              << " modelMask=" << view.observed.models << " pathMask=" << view.observed.paths
              << " expected=" << models << '/' << paths << ' ' << qPrintable(view.error) << '\n';
    return ready && view.error.isEmpty();
}

bool expectPick(View& view, double x, double y, const TestModelGraphFixture* expected = nullptr) {
    static std::uint64_t request = 0;
    view.pick.reset();
    view.picker->requestPick({++request, {x, y}, PickDetail::Object});
    if (!QTest::qWaitFor([&] { return view.pick.has_value(); }, 3000)) return false;
    const auto& result = *view.pick;
    std::cout << "pick view=" << result.windowId.getValue()
              << " status=" << static_cast<int>(result.status)
              << " object=" << result.payload.objectId.getValue() << '\n';
    return result.requestId == request && result.windowId == view.db->getDBInstanceID() &&
        (expected ? result.status == PickStatus::Hit &&
                    result.payload.objectId == expected->instance->getDBInstanceID()
                  : result.status == PickStatus::Miss);
}
}

int runVtkPreviewScopeCheck(QGuiApplication& app, bool defaultPolicy) {
    registerAppRendering();
    GeoPlatform::DBRelations::registerModule();
    if (defaultPolicy) VtkDBSyncFactory::getInstance().setViewPolicy({});
    auto& document = *DocumentManager::instance();
    auto bedA = AutoRegisterDB::create<PrintBedDB>();
    auto bedB = AutoRegisterDB::create<PrintBedDB>();
    bedA->setVisible(false);
    bedB->setVisible(false);
    const auto bedAId = bedA->getDBInstanceID();
    const auto bedBId = bedB->getDBInstanceID();
    auto left = createTestBoxModel({-10, 0, 2}, {6, 6, 2});
    auto right = createTestBoxModel({10, 0, 2}, {6, 6, 2});
    if (!left || !right) return 1;
    left.instance->setParentPrintBedDBId(bedAId);
    right.instance->setParentPrintBedDBId(bedBId);
    auto lower = makePath(-8);
    auto upper = makePath(8);
    const auto lowerId = lower->getDBInstanceID();
    const auto upperId = upper->getDBInstanceID();

    QOpenGLContext root;
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(4, 1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    root.setFormat(format);
    if (!root.create()) return 2;
    QOffscreenSurface surface;
    surface.setFormat(root.format());
    surface.create();
    if (!surface.isValid()) return 2;

    View first, second;
    first.db = AutoRegisterDB::create<WindowDB>();
    second.db = AutoRegisterDB::create<WindowDB>();
    if (!document.registerDBInstance(first.db, AppDBTypes::WINDOW_DB).isValid() ||
        !document.registerDBInstance(second.db, AppDBTypes::WINDOW_DB).isValid()) return 2;
    first.db->setPlatePreview({Scope::Single, bedAId, lowerId});
    second.db->setPlatePreview({Scope::Dedicated, bedBId, upperId});
    const auto verify = [&] {
        if (!first.start(app, root, surface) || (!defaultPolicy && !second.start(app, root, surface))) return false;
        if (defaultPolicy) {
            return expectFrame("SDK without App policy", first, 0, kBoth, kBoth) &&
                expectPick(first, .7, .5, &right);
        }

        if (!expectFrame("initial Single A", first, 0, kLeft, kLeft) ||
            !expectFrame("initial Dedicated B", second, 0, kBoth, kRight) ||
            !expectPick(first, .3, .5, &left) || !expectPick(first, .7, .5) ||
            !expectPick(second, .7, .5, &right) || !expectPick(second, .5, .34)) return false;

        auto before = first.observed.frame;
        first.db->setPlatePreview({Scope::All, bedAId, lowerId});
        if (!expectFrame("All with chosen A path", first, before, kBoth, kLeft)) return false;
        before = first.observed.frame;
        first.db->setPlatePreview({});
        if (!expectFrame("Unrestricted", first, before, kBoth, kBoth)) return false;
        before = first.observed.frame;
        first.db->setPlatePreview({Scope::Single, bedAId, lowerId});
        first.db->setPlatePreview({Scope::Single, bedBId, upperId});
        if (!expectFrame("rapid switch to B", first, before, kRight, kRight) ||
            second.observed.models != kBoth || second.observed.paths != kRight ||
            !expectPick(first, .3, .5) || !expectPick(first, .7, .5, &right)) return false;

        before = first.observed.frame;
        {
            ImmediateNotifyGuard immediate;
            auto move = DocumentManager::instance()->transactionDocument().beginTransaction("Move model to B").value();
            left.instance->setParentPrintBedDBId(bedBId);
            move.commit();
        }
        if (!expectFrame("model re-enters B", first, before, kBoth, kRight) ||
            !expectPick(first, .3, .5, &left)) return false;
        before = first.observed.frame;
        if (!DocumentManager::instance()->transactionDocument().undo() ||
            !expectFrame("undo model move", first, before, kRight, kRight) ||
            !expectPick(first, .3, .5)) return false;

        first.session->setSuspended(true);
        QTest::qWait(100);
        before = first.observed.frame;
        first.db->setPlatePreview({Scope::Single, bedAId, DBInstanceID{}});
        first.db->setPlatePreview({Scope::Single, bedAId, lowerId});
        document.notifyPropertyChanged(first.db.get());
        {
            ImmediateNotifyGuard immediate;
            auto remove = DocumentManager::instance()->transactionDocument().beginTransaction("Remove lower Toolpath").value();
            if (!document.unregisterDBInstance(lowerId)) return false;
            remove.commit();
        }
        first.session->setSuspended(false);
        if (!expectFrame("resume with deleted path", first, before, kLeft, 0) ||
            second.observed.models != kBoth || second.observed.paths != kRight ||
            !expectPick(first, .3, .5, &left) || !expectPick(first, .7, .5)) return false;
        before = first.observed.frame;
        if (!DocumentManager::instance()->transactionDocument().undo() ||
            !expectFrame("undo path removal", first, before, kLeft, kLeft)) return false;

        first.session->setSuspended(true);
        QTest::qWait(100);
        before = first.observed.frame;
        {
            ImmediateNotifyGuard immediate;
            auto remove = DocumentManager::instance()->transactionDocument().beginTransaction("Remove and restore lower Toolpath while paused").value();
            if (!document.unregisterDBInstance(lowerId)) return false;
            remove.commit();
            if (!DocumentManager::instance()->transactionDocument().undo()) return false;
        }
        first.session->setSuspended(false);
        if (!expectFrame("resume after same-ID delete and undo", first, before, kLeft, kLeft)) return false;
        before = first.observed.frame;
        first.db->setPlatePreview({Scope::Single, DBInstanceID{}, DBInstanceID{}});
        return expectFrame("invalid bed and no path", first, before, kBoth, 0);
    };

    const bool passed = verify();
    const bool firstStopped = !first.session || first.session->shutdownBlocking(5000, 0);
    const bool secondStopped = !second.session || second.session->shutdownBlocking(5000, 0);
    return passed && firstStopped && secondStopped ? 0 : 3;
}
