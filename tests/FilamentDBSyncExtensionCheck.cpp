#include "SynchronousReadback.hpp"
#include "OffscreenRendererFixture.hpp"

#include <AppRenderingRegistration.hpp>
#include <ActorDB.hpp>
#include <FilamentDBSyncFactory.hpp>
#include <FilamentRenderableResource.hpp>
#include <FilamentSceneAdapter.hpp>
#include <FilamentSpace.hpp>
#include <RenderingBootstrap.hpp>

#include <QGuiApplication>
#include <QOpenGLFunctions>
#include <QTest>

#include <array>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <string_view>
#include <utility>

using namespace GeoPlatform::Rendering;

namespace {
constexpr trans::TypeID kConsumerType = trans::TypeID{0x7f000003};
const DBInstanceID kPartId(42423);
const QSize kViewport(96, 96);

class FilamentConsumerDB final : public ActorDB {
public:
    trans::TypeID getTypeID() const override { return kConsumerType; }
    bool needsVTKSync() const override { return false; }
    std::shared_ptr<AutoRegisterDB> clone() const override { return {}; }
    BoundingBox localBounds() const override {
        return {{-1, 0, -1}, {1, 0, 1}, true};
    }
    std::optional<PickHit> intersectPickRay(
        const Vector3&, const Vector3&, float) const override {
        return std::nullopt;
    }
    FIELD_PROPERTY_SIMPLE(FilamentConsumerDB, bool, Green, notifyMaterialChange)
    void initializeSubActorProperties() override {
        setPropertySafe(PROP_Green(), false);
    }
};

class PlainFilamentConsumerDB final : public AutoRegisterDB {
public:
    trans::TypeID getTypeID() const override { return kConsumerType; }
    std::shared_ptr<AutoRegisterDB> clone() const override { return {}; }
};

struct CompletionGate {
    std::mutex mutex;
    std::condition_variable condition;
    bool armed{false};
    bool entered{false};
    bool released{false};

    void waitIfArmed() {
        std::unique_lock lock(mutex);
        if (!armed) return;
        armed = false;
        entered = true;
        condition.wait_for(lock, std::chrono::seconds(5), [&] { return released; });
    }
};

class FilamentConsumerSync final : public IFilamentDBSync {
public:
    FilamentConsumerSync(DBInstanceID id, FilamentSceneAdapter& adapter)
        : m_id(id), m_adapter(adapter),
          m_renderable(adapter.engine(), adapter.scene(), adapter.materialLibrary()) {}

    DBInstanceID objectId() const noexcept override { return m_id; }

    void initialize() override {
        const auto db = m_adapter.document()->getDB(m_id);
        if (!db) return;
        FilamentGeometry geometry;
        // In App space the default Filament camera faces the XZ plane.
        const auto tangent = toFilamentTangentFrame({0, -1, 0});
        for (const auto& vertex : {Vector3(-1, 0, -1), Vector3(1, 0, -1),
                                   Vector3(1, 0, 1), Vector3(-1, 0, 1)}) {
            geometry.vertices.push_back({toFilamentSpace(vertex), tangent});
        }
        const auto material = descriptor(*db);
        geometry.indices = {0, 1, 2, 0, 2, 3};
        geometry.primitives.push_back({0, 0, 6, material.baseColor});
        geometry.valid = true;
        if (m_renderable.rebuild(std::move(geometry), {material},
                                 Transform::Matrix4::Identity())) {
            m_adapter.bindPickIdentity(m_renderable.entityId(), m_id, kPartId);
        }
    }

    void applyChanges(std::span<const DocumentChange> changes) override {
        for (const auto& change : changes) {
            if (change.propertyName != "Green") continue;
            if (const auto db = m_adapter.document()->get<FilamentConsumerDB>(m_id)) {
                m_renderable.updateMaterials({descriptor(*db)});
            }
            return;
        }
    }

    void synchronize(const QSize&) override {}

    void shutdown() noexcept override {
        m_adapter.unbindPickIdentity(m_renderable.entityId());
        m_renderable.reset();
    }

private:
    static FilamentMaterialDescriptor descriptor(const AutoRegisterDB& db) {
        FilamentMaterialDescriptor material;
        material.unlit = true;
        const auto* actor = dynamic_cast<const FilamentConsumerDB*>(&db);
        material.baseColor = actor && actor->getGreen() ? Vector3(0, 1, 0) : Vector3(1, 0, 0);
        return material;
    }

    DBInstanceID m_id;
    FilamentSceneAdapter& m_adapter;
    FilamentRenderableResource m_renderable;
};

using Pixel = std::array<unsigned char, 4>;

std::optional<Pixel> readCenterPixel(QOpenGLContext& context, QOffscreenSurface& surface,
                                     const PresentableFrame& frame, IRendererSession& session) {
    Test::ReadbackFrame lease(session, frame.frameId);
    if (!frame.hasTexture() || frame.pixelSize != kViewport ||
        !context.makeCurrent(&surface)) return std::nullopt;
    auto* gl = context.functions();
    GLuint framebuffer = 0;
    gl->glGenFramebuffers(1, &framebuffer);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               static_cast<GLuint>(frame.nativeTexture), 0);
    std::optional<Pixel> pixel;
    if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        lease.begin();
        gl->glReadPixels(kViewport.width() / 2, kViewport.height() / 2, 1, 1,
                         GL_RGBA, GL_UNSIGNED_BYTE, pixel.emplace().data());
        const bool readbackOk = gl->glGetError() == GL_NO_ERROR;
        lease.finish(readbackOk);
        if (!readbackOk) pixel.reset();
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->glDeleteFramebuffers(1, &framebuffer);
    context.doneCurrent();
    return pixel;
}

bool red(const Pixel& pixel) {
    return pixel[0] > pixel[1] + 40 && pixel[0] > pixel[2] + 40;
}

bool green(const Pixel& pixel) {
    return pixel[1] > pixel[0] + 40 && pixel[1] > pixel[2] + 40;
}
}

int runFilamentDBSyncExtensionCheck(int argc, char** argv) {
    const std::string_view mode = argv[1];
    const bool defaultPolicy = mode == "--filament-default";
    const bool useActor = mode == "--filament";
    configureGraphicsBeforeApplication();
    QGuiApplication app(argc, argv);
    configureGraphicsAfterApplication();
    if (defaultPolicy) {
        registerAppRendererFactories();
    } else {
        registerAppRendering();
    }
    if (!FilamentDBSyncFactory::instance().registerDBSync(
            kConsumerType,
            [](DBInstanceID id, FilamentSceneAdapter& adapter) {
                return std::make_unique<FilamentConsumerSync>(id, adapter);
            },
            RendererRoleSets::Realistic)) return 1;

    auto* document = DocumentManager::instance();
    const auto actor = useActor ? AutoRegisterDB::create<FilamentConsumerDB>() : nullptr;
    std::shared_ptr<AutoRegisterDB> object = actor;
    if (!useActor) object = AutoRegisterDB::create<PlainFilamentConsumerDB>();
    if (!object || document->getDBInstance(object->getDBInstanceID()) != object ||
        (actor && !actor->isPickable())) return 2;
    const auto objectId = object->getDBInstanceID();
    QOpenGLContext root;
    root.setFormat(QSurfaceFormat::defaultFormat());
    root.setShareContext(QOpenGLContext::globalShareContext());
    if (!root.create()) return 3;
    QOffscreenSurface readback;
    readback.setFormat(root.format());
    readback.create();
    if (!readback.isValid()) return 3;

    RendererInstanceContext rendererContext;
    rendererContext.role = RendererRole::Realistic;
    rendererContext.windowId = DBInstanceID(42424);
    auto eligibility = defaultPolicy ? AppPickEligibility{} : appPickEligibility();
    if (static_cast<bool>(eligibility) == defaultPolicy) return 4;
    const auto completionGate = std::make_shared<CompletionGate>();
    if (actor) {
        eligibility = [gate = completionGate, appPolicy = std::move(eligibility)](
                          const AutoRegisterDB& db) {
            gate->waitIfArmed();
            return appPolicy(db);
        };
    }
    const auto session = createOffscreenRenderer(
        root, u"filament", kViewport, rendererContext, eligibility);
    if (!session) return 4;
    eligibility = {}; // The running session owns its copy.
    const auto picker = session->pickCapability();
    if (!picker) return 4;

    FrameId latestFrame = 0;
    Pixel latestPixel{};
    QString renderError;
    QObject::connect(session.get(), &IRendererSession::renderingFailed, &app,
        [&](const QString& reason) { renderError = reason; }, Qt::QueuedConnection);
    QObject::connect(session.get(), &IRendererSession::frameReady, &app, [&] {
        const auto frame = session->tryAcquireReadyFrame();
        if (!frame) return;
        const auto pixel = readCenterPixel(root, readback, *frame, *session);
        if (pixel) {
            latestFrame = frame->frameId;
            latestPixel = *pixel;
        } else {
            renderError = QStringLiteral("could not read the Filament frame texture");
        }
    }, Qt::QueuedConnection);

    std::optional<RenderPickResult> picked;
    QObject::connect(picker.get(), &IRenderPickCapability::pickCompleted, &app,
        [&](const RenderPickResult& result) { picked = result; }, Qt::QueuedConnection);

    const auto expectFrame = [&](const char* stage, FrameId after, auto matches) {
        const bool ready = QTest::qWaitFor([&] {
            return !renderError.isEmpty() || (latestFrame > after && matches(latestPixel));
        }, 5000);
        auto& output = ready && renderError.isEmpty() ? std::cout : std::cerr;
        output << stage << " frame=" << latestFrame << " after=" << after
               << " RGB=(" << int(latestPixel[0]) << ',' << int(latestPixel[1])
               << ',' << int(latestPixel[2]) << ") " << qPrintable(renderError) << '\n';
        return ready && renderError.isEmpty();
    };

    std::uint64_t requestId = 0;
    const auto requestPick = [&](PickDetail detail) {
        picked.reset();
        picker->requestPick({++requestId, {0.5, 0.5}, detail});
    };
    const auto expectResult = [&](const char* stage, PickDetail detail, PickStatus expected) {
        const bool ready = QTest::qWaitFor([&] {
            return picked.has_value() || !renderError.isEmpty();
        }, 3500);
        if (!ready || !picked || !renderError.isEmpty()) {
            std::cerr << stage << " timed out or failed: " << qPrintable(renderError) << '\n';
            return false;
        }
        const auto& result = *picked;
        std::cout << stage << " status=" << static_cast<int>(result.status)
                  << " object=" << result.payload.objectId.getValue()
                  << " part=" << result.payload.partId.value_or(DBInstanceID{}).getValue() << '\n';
        if (result.requestId != requestId || result.windowId != rendererContext.windowId ||
            result.status != expected) return false;
        if (expected == PickStatus::Miss || expected == PickStatus::Stale) {
            return !result.payload.objectId.isValid() && !result.payload.partId;
        }
        return result.payload.objectId == objectId && result.payload.partId == kPartId &&
            (detail != PickDetail::Surface || result.payload.worldPosition.has_value());
    };
    const auto expectPick = [&](const char* stage, PickDetail detail, PickStatus expected) {
        requestPick(detail);
        return expectResult(stage, detail, expected);
    };

    const auto verifyActor = [&] {
        const auto beforeColor = latestFrame;
        actor->setGreen(true);
        if (!expectFrame("DB update turned green before pick", beforeColor, green) ||
            !expectPick("updated Surface", PickDetail::Surface, PickStatus::Hit)) {
            return false;
        }
        const auto beforeDisable = latestFrame;
        {
            std::lock_guard lock(completionGate->mutex);
            completionGate->armed = true;
        }
        requestPick(PickDetail::Surface);
        const bool nativeCompleted = QTest::qWaitFor([&] {
            std::lock_guard lock(completionGate->mutex);
            return completionGate->entered;
        }, 3500);
        if (nativeCompleted) actor->setPickable(false);
        {
            std::lock_guard lock(completionGate->mutex);
            completionGate->released = true;
        }
        completionGate->condition.notify_one();
        if (!nativeCompleted ||
            !expectResult("disabled before native acceptance", PickDetail::Surface, PickStatus::Miss) ||
            !expectFrame("Pickable=false still green", beforeDisable, green) ||
            !expectPick("disabled Surface", PickDetail::Surface, PickStatus::Miss)) {
            return false;
        }
        actor->setPickable(true);
        if (!expectPick("reenabled Surface", PickDetail::Surface, PickStatus::Hit)) {
            return false;
        }
        {
            std::lock_guard lock(completionGate->mutex);
            completionGate->armed = true;
            completionGate->entered = false;
            completionGate->released = false;
        }
        requestPick(PickDetail::Surface);
        const bool originalQueryCompleted = QTest::qWaitFor([&] {
            std::lock_guard lock(completionGate->mutex);
            return completionGate->entered;
        }, 3500);
        bool restored = false;
        if (originalQueryCompleted) {
            actor->setPickable(false);
            restored = document->unregisterDBInstance(objectId) &&
                document->registerDBInstance(actor, kConsumerType) == objectId;
        }
        {
            std::lock_guard lock(completionGate->mutex);
            completionGate->released = true;
        }
        completionGate->condition.notify_one();
        if (!restored ||
            !expectResult("old pick after restoring the same ID", PickDetail::Surface, PickStatus::Stale)) {
            return false;
        }
        const auto restoredFrame = latestFrame;
        actor->setPickable(true);
        session->requestRender();
        return expectFrame("restored instance rendered green", restoredFrame, green) &&
            expectPick("new pick on restored instance", PickDetail::Surface, PickStatus::Hit);
    };

    const auto verify = [&] {
        const auto initialStatus = useActor || defaultPolicy ? PickStatus::Hit : PickStatus::Miss;
        if (!expectFrame("initial red", 0, red) ||
            !expectPick("initial Object", PickDetail::Object, initialStatus) ||
            (actor && !verifyActor())) {
            return false;
        }
        if (!actor && !expectPick("plain object Surface", PickDetail::Surface, initialStatus)) {
            return false;
        }
        const auto beforeRemoval = latestFrame;
        return document->unregisterDBInstance(objectId) &&
            expectFrame("removed from frame before pick", beforeRemoval,
                        [](const Pixel& pixel) { return !red(pixel) && !green(pixel); }) &&
            expectPick("removed Object", PickDetail::Object, PickStatus::Miss);
    };

    session->start();
    session->requestRender(); // Bootstrap the offscreen session once.
    const bool passed = verify();
    if (!session->shutdownBlocking(5000, 0)) return 5;
    return passed ? 0 : 6;
}
