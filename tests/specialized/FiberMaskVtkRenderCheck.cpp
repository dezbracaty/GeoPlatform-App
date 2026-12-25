#include "OffscreenRendererFixture.hpp"
#include <VtkDBSyncFactory.hpp>
#include <vtkRenderer.h>
#include <AppRenderingRegistration.hpp>
#include <InteractionRegistration.hpp>
#include <FiberMaskBridge.hpp>
#include <SelectionBridge.hpp>
#include <WindowDB.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <AppDBRegistration.hpp>
#include <DBRelationsRegistration.hpp>
#include <CameraDB.hpp>
#include <FiberMaskDB.hpp>
#include <FiberMaskGeometryUtils.hpp>
#include <TransientPolyDataActorDB.hpp>
#include <TempDBScope.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <TransactionManager.hpp>
#include "TestModelGraphFixture.hpp"

#include <QGuiApplication>
#include <QTemporaryDir>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QSurfaceFormat>
#include <QTimer>
#include <vtkCubeSource.h>
#include <vtkTriangleFilter.h>
#include <vtkActor.h>
#include <vtkProperty.h>
#include <vtkShaderProperty.h>
#include <vtkCellData.h>
#include <vtkUnsignedCharArray.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>

namespace {

struct ActorSample {
    int state;
    bool found;
    double opacity;
    bool depthBias;
};

// The probe gets its render-thread access through the SDK's normal extension
// point. The actor under test still uses AppRendering's registered DBSync.
class ActorProbeDB final : public AutoRegisterDB {
public:
    static constexpr auto type = trans::TypeID{0xffff0001};
    trans::TypeID getTypeID() const override { return type; }

    void sampleAfterUpdate(int state) {
        notifyChange(ChangeType::PROPERTY_CHANGED, "Sample." + std::to_string(state));
    }
};

class ActorProbeSync final : public IDBSync {
public:
    ActorProbeSync(DBInstanceID subject, std::function<void(ActorSample)> report)
        : m_subject(subject), m_report(std::move(report)) {}

    void initialize(const DBInstanceID&, vtkSmartPointer<vtkRenderer>,
                    std::shared_ptr<RenderThread> thread) override {
        m_renderThread = std::move(thread);
    }
    void cleanup(const DBInstanceID&) override { m_renderThread.reset(); }
    void setVisible(bool) override {}
    vtkSmartPointer<vtkObject> getPrimaryVTKObject() const override { return nullptr; }
    bool needsRenderingContext() const override { return false; }

    void update(const DBInstanceID&, ChangeType type, const std::string& property) override {
        if (type != ChangeType::PROPERTY_CHANGED || !property.starts_with("Sample.")) return;
        const int state = std::stoi(property.substr(7));
        if (state == 3 || state == 4) {
            if (const auto sync = findDBSync(m_subject)) {
                auto context = sync->getRenderingContext();
                context.getMaterialOverride().opacity = state == 3 ? .35f : 1.f;
                sync->setRenderingContext(context);
            }
        }
        m_pendingState = state;
    }
    void update(const DBInstanceID& id, ChangeType type, const trans::Prop& prop) override {
        update(id, type, prop.name());
    }

    void synchronizeView() override {
        if (!m_pendingState) return;
        ActorSample sample{*m_pendingState, false, 0., false};
        m_pendingState.reset();
        if (const auto sync = findDBSync(m_subject)) {
            const auto object = sync->getPrimaryVTKObject();
            if (auto* actor = vtkActor::SafeDownCast(object)) {
                sample.found = true;
                sample.opacity = actor->GetProperty()->GetOpacity();
                auto* shader = actor->GetShaderProperty();
                for (vtkIdType i = 0; i < shader->GetNumberOfShaderReplacements(); ++i) {
                    std::string name, replacement;
                    bool first = false, all = false;
                    shader->GetNthShaderReplacement(i, name, first, replacement, all);
                    sample.depthBias |= replacement.find("gl_Position.z -=") != std::string::npos;
                }
            }
        }
        m_report(sample);
    }

private:
    DBInstanceID m_subject;
    std::function<void(ActorSample)> m_report;
    std::optional<int> m_pendingState;
};

class ReadbackCompleted final : public GeoPlatform::Rendering::IFrameCompletion {
public:
    GeoPlatform::Rendering::CompletionStatus poll() noexcept override {
        return GeoPlatform::Rendering::CompletionStatus::Complete;
    }
    bool wait() noexcept override { return true; }
};

} // namespace

int main(int argc, char** argv) {
    GeoPlatform::Rendering::registerAppRendering();
    QTemporaryDir renderPreferences;
    if (!renderPreferences.isValid()) return 1;
    qputenv("GEOPLATFORM_CONFIG_ROOT", renderPreferences.path().toUtf8());
    QGuiApplication app(argc, argv);
    const auto vtkAntialiasing = GeoPlatform::Rendering::createAppVtkAntialiasingPreferences();
    GeoPlatform::AppDB::registerModule();
    GeoPlatform::DBRelations::registerModule();
    GeoPlatform::Interaction::registerModule();

    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(4, 1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    format.setStencilBufferSize(8);
    QOpenGLContext root;
    root.setFormat(format);
    if (!root.create()) return 1;
    QOffscreenSurface surface;
    surface.setFormat(root.format());
    surface.create();
    if (!root.makeCurrent(&surface)) return 2;
    root.doneCurrent();

    auto cube = vtkSmartPointer<vtkCubeSource>::New();
    cube->SetXLength(20);
    cube->SetYLength(20);
    cube->SetZLength(20);
    auto triangulate = vtkSmartPointer<vtkTriangleFilter>::New();
    triangulate->SetInputConnection(cube->GetOutputPort());
    triangulate->Update();
    auto mesh = triangulate->GetOutput();
    std::vector<GeomTriangle> triangles;
    for (vtkIdType cell = 0; cell < mesh->GetNumberOfCells(); ++cell) {
        vtkIdType count = 0;
        const vtkIdType* ids = nullptr;
        mesh->GetCellPoints(cell, count, ids);
        if (count != 3) continue;
        Vector3 vertices[3];
        for (int corner = 0; corner < 3; ++corner) {
            double p[3];
            mesh->GetPoint(ids[corner], p);
            vertices[corner] = {float(p[0]), float(p[1]), float(p[2])};
        }
        triangles.push_back({vertices[0], vertices[1], vertices[2]});
    }
    const auto graph = createTestModelGraph(triangles, "coplanar mask owner");
    graph.material->setLighting(false);
    auto mask = trans::TransDB::create<FiberMaskDB>();
    mask->setDimensions({12, 12, 20}); // Top and bottom exactly coincide with model faces.
    if (!DocumentManager::instance()->attachOwnedChild(
            graph.instance->getDBInstanceID(), mask->getDBInstanceID(), FiberMaskDB::kOwnerRelation))
        return 4;
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false);
    camera->setTarget({0, 0, 10});
    camera->setUpVector({0, 1, 0});
    camera->setAspectRatio(1);
    camera->setFieldOfView(35);
    const std::array<Vector3, 7> positions{{{0, 0, 70}, {1.5f, 0, 70}, {-1.5f, 0, 70},
        {25, -11, 65}, {-25, 11, 65}, {0, 1.5f, 70}, {0, -1.5f, 70}}};
    camera->setPosition(positions.front());
    // The state actor is invisible so that the tool's pixels stay independent.
    TempDBScope stateScope;
    std::shared_ptr<TransientPolyDataActorDB> stateActor;
    std::shared_ptr<ActorProbeDB> probe;
    {
        TransientUpdateGuard transient;
        ImmediateNotifyGuard immediate;
        stateActor = stateScope.create<TransientPolyDataActorDB>();
        stateActor->setVisible(false);
        stateActor->setPickable(false);
        stateActor->setGeometry(mesh);
        stateActor->getMaterial()->setOpacity(1);
        probe = stateScope.create<ActorProbeDB>();
    }
    const auto stateId = stateActor->getDBInstanceID();
    std::optional<ActorSample> sample;
    const auto reportSample = [&](ActorSample observed) {
        QMetaObject::invokeMethod(&app, [&, observed] { sample = observed; }, Qt::QueuedConnection);
    };
    if (!VtkDBSyncFactory::getInstance().registerDBSync(
            ActorProbeDB::type,
            [stateId, reportSample] { return std::make_shared<ActorProbeSync>(stateId, reportSample); },
            GeoPlatform::Rendering::RendererRoleSets::Prepare)) return 13;
    const auto rgbaGeometry = [&](unsigned char alpha) {
        auto geometry = vtkSmartPointer<vtkPolyData>::New();
        geometry->DeepCopy(mesh);
        auto colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
        colors->SetNumberOfComponents(4);
        const unsigned char rgba[]{64, 128, 255, alpha};
        for (vtkIdType cell = 0; cell < geometry->GetNumberOfCells(); ++cell)
            colors->InsertNextTypedTuple(rgba);
        geometry->GetCellData()->SetScalars(colors);
        return geometry;
    };

    auto* doc = DocumentManager::instance();
    auto window = trans::TransDB::create<WindowDB>();
    if (!window->bindCameraId(camera->getDBInstanceID())) return 9;
    window->getCoordinateSystem()->setLogicalViewportSize({192, 192});
    window->updateActiveCamera();
    doc->setActiveWindow(window->getDBInstanceID());
    SelectionBridge::instance()->setSelectedObjects({graph.instance->getDBInstanceID()});
    if (!FiberMaskBridge::instance()->enterSelectedModel()) return 10;
    // Exercise the actual tool's RGBA body and opaque outline, not a substitute actor.
    camera->setTarget({0, 0, 10});
    camera->setPosition(positions.front());
    GeoPlatform::Rendering::RendererInstanceContext context;
    context.role = GeoPlatform::Rendering::RendererRole::Prepare;
    context.cameraId = camera->getDBInstanceID();
    context.windowId = window->getDBInstanceID();
    auto thread = createOffscreenRenderer(root, u"vtk", QSize(192, 192), context);
    if (!thread) return 3;

    int result = 5, frames = 0, phase = 0;
    std::size_t view = 0;
    bool finished = false;
    const std::array<std::pair<double, bool>, 11> expectedStates{{
        {1, false}, {.4, true}, {1, false}, {.35, true}, {1, false},
        {1, false}, {1, true}, {1, false}, {1, true}, {1, false}, {1, false}}};
    QTimer heartbeat;
    heartbeat.setInterval(40);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { thread->requestRender(); });
    const auto finish = [&](int status) {
        if (finished) return;
        finished = true;
        result = status;
        heartbeat.stop();
        thread->requestShutdown();
        app.quit();
    };
    const auto applyState = [&](int state) {
        TransientUpdateGuard transient;
        ImmediateNotifyGuard immediate;
        switch (state) {
        case 1: stateActor->getMaterial()->setOpacity(.4f); break;
        case 2: stateActor->getMaterial()->setOpacity(1); break;
        case 5: stateActor->setOpacity(.25f); break; // Final context opacity remains one.
        case 6: stateActor->setGeometry(rgbaGeometry(128)); stateActor->setUseCellColors(true); break;
        case 7: stateActor->setUseCellColors(false); break;
        case 8: stateActor->setUseCellColors(true); break;
        case 9: stateActor->setGeometry(nullptr); break;
        case 10: stateActor->setGeometry(rgbaGeometry(255)); break;
        }
        // Queue the probe after the DB writes. synchronizeView runs after the
        // session drains the DB and VTK command queues for the rendered frame.
        probe->sampleAfterUpdate(state);
    };
    QObject::connect(thread.get(), &GeoPlatform::Rendering::IRendererSession::frameReady, &app,
        [&] {
            if (finished) return;
            const auto acquired = thread->tryAcquireReadyFrame();
            if (!acquired) return;
            const auto discard = [&] {
                thread->discardFrame(acquired->frameId);

            };
            if (!acquired->hasTexture()) { discard(); finish(6); return; }
            if (phase >= 2 && phase < 2 + int(expectedStates.size())) {
                discard();
                if (!sample) return;
                const int state = phase - 2;
                const auto expected = expectedStates[state];
                if (sample->state != state || !sample->found ||
                    std::abs(sample->opacity - expected.first) >= 1.e-5 || sample->depthBias != expected.second) {
                    std::cerr << "App DBSync state " << state << ": sampled=" << sample->state
                              << " found=" << sample->found << " opacity=" << sample->opacity
                              << " depth bias=" << sample->depthBias << "; expected opacity=" << expected.first
                              << " depth bias=" << expected.second << '\n';
                    finish(13);
                    return;
                }
                std::cout << "App DBSync state " << state << ": opacity=" << sample->opacity
                          << " depth bias=" << sample->depthBias << '\n';
                sample.reset();
                ++phase;
                frames = 0;
                if (state + 1 == int(expectedStates.size())) {
                    graph.instance->setScale({10, 10, 1});
                    mask->setPosition({0, 0, -1});
                    camera->setPosition({0, 0, 70});
                } else {
                    applyState(state + 1);
                }
                return;
            }
            if (++frames < 4) { discard(); return; }
            if (!root.makeCurrent(&surface)) { discard(); finish(6); return; }
            const auto texture = static_cast<GLuint>(acquired->nativeTexture);
            const auto size = acquired->pixelSize;
            thread->acknowledgeFrameAcquired(acquired->frameId);

            auto* gl = root.extraFunctions();
            GLuint frame = 0;
            gl->glGenFramebuffers(1, &frame);
            gl->glBindFramebuffer(GL_FRAMEBUFFER, frame);
            gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            QImage image(size, QImage::Format_RGBA8888);
            gl->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
            gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
            gl->glDeleteFramebuffers(1, &frame);
            root.doneCurrent();
            // glReadPixels synchronously completed this test's GPU access.
            thread->releaseFrame(
                {acquired->frameId, std::make_shared<ReadbackCompleted>()});

            if (phase >= 2 + int(expectedStates.size())) {
                for (int y = size.height() / 2 - 4; y <= size.height() / 2 + 4; ++y)
                    for (int x = size.width() / 2 - 4; x <= size.width() / 2 + 4; ++x) {
                        const auto color = image.pixelColor(x, y);
                        if (std::abs(color.red() - color.blue()) > 8 ||
                            std::abs(color.red() - color.green()) > 8) {

                            std::cerr << "Preview behind the opaque model is visible, phase " << phase << '\n';
                            finish(12);
                            return;
                        }
                    }
                if (phase == 2 + int(expectedStates.size())) {
                    ++phase;
                    frames = 0;
                    camera->setPosition({0, 0, 1010}); // near=1, far=5000, foreground depth=1000.
                    camera->setNearClippingPlane(1.f);
                    camera->setFarClippingPlane(5000.f);
                } else {
                    std::cout << "Opaque model hid the preview in both 81-pixel occlusion patches\n";
                    finish(0);
                }
                return;
            }
            // Probe face interiors: asymmetric oblique views keep the opaque rear
            // vertical edges outside this patch, where stronger tint is intentional.
            int tinted = 0, minimum = 255, maximum = 0;
            for (int y = size.height() / 2 - 4; y <= size.height() / 2 + 4; ++y)
                for (int x = size.width() / 2 - 4; x <= size.width() / 2 + 4; ++x) {
                    const auto color = image.pixelColor(x, y);
                    const int tint = phase == 0 ? color.blue() - color.red()
                                               : color.red() - color.blue();
                    tinted += tint > 20;
                    minimum = std::min(minimum, tint);
                    maximum = std::max(maximum, tint);
                }
            if (tinted != 81 || maximum - minimum > 8) {

                std::cerr << "Coplanar fill fragmented at phase " << phase << " view " << view
                          << ": tinted=" << tinted << " range=" << minimum << ':' << maximum << '\n';
                finish(7);
                return;
            }
            if (++view < positions.size()) {
                camera->setPosition(positions[view]);
                frames = 0;
            } else if (phase == 0) {
                // A selected preview must replace the saved blue surface, even at the same pose.
                phase = 1;
                view = 0;
                frames = 0;
                if (!FiberMaskBridge::instance()->selectMask(mask->getDBInstanceID().getValue())) {
                    finish(11);
                    return;
                }
                camera->setPosition(positions.front());
            } else {
                phase = 2;
                frames = 0;
                applyState(0);
            }
        }, Qt::QueuedConnection);
    QTimer::singleShot(25000, &app, [&] {
        std::cerr << "VTK check timed out in phase " << phase << '\n';
        finish(8);
    });
    thread->start();
    heartbeat.start();
    app.exec();
    thread->requestShutdown();
    if (!thread->shutdownBlocking(5000, 0)) return 13;
    FiberMaskBridge::instance()->cancel();
    if (result == 0)
        std::cout << "VTK coplanar fills and material/context/cell-alpha depth states passed\n";
    return result;
}
