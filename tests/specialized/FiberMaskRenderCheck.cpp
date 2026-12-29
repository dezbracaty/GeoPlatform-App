#include "../SynchronousReadback.hpp"
#include "OffscreenRendererFixture.hpp"
#include <AppDBTypes.hpp>
#include <AppRenderingRegistration.hpp>
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <DBRelationsRegistration.hpp>
#include <AppDBRegistration.hpp>
#include <InteractionRegistration.hpp>
#include <ActionManager.hpp>
#include <FiberMaskBridge.hpp>
#include <SelectionBridge.hpp>
#include <ViewportInputRouter.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <WindowDB.hpp>
#include <FiberMaskDB.hpp>
#include <FiberMaskGeometryUtils.hpp>
#include <CameraDB.hpp>
#include <TempDBScope.hpp>
#include <TransientPolyDataActorDB.hpp>
#include "TestModelGraphFixture.hpp"
#include <QGuiApplication>
#include <QOpenGLExtraFunctions>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <QImage>
#include <QTimer>
#include <cmath>
#include <iostream>

int main(int argc, char** argv) {
    GeoPlatform::Rendering::registerAppRendering();
    QGuiApplication app(argc, argv);
    GeoPlatform::AppDB::registerModule();
    GeoPlatform::DBRelations::registerModule();
    GeoPlatform::Interaction::registerModule();
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(3, 2);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    format.setStencilBufferSize(8);
    QOpenGLContext root;
    root.setFormat(format);
    if (!root.create())
        return 1;
    QOffscreenSurface surface;
    surface.setFormat(root.format());
    surface.create();
    if (!root.makeCurrent(&surface))
        return 2;
    root.doneCurrent();
    auto* doc = DocumentManager::instance();
    const auto graph =
        createTestModelGraph({{{.1f, -1.f, 1.f}, {1.7f, -1.f, 1.f}, {1.7f, 1.f, 1.f}},
                              {{.1f, -1.f, 1.f}, {1.7f, 1.f, 1.f}, {.1f, 1.f, 1.f}},
                              {{.1f, -1.f, 0.f}, {1.7f, 1.f, 0.f}, {1.7f, -1.f, 0.f}},
                              {{.1f, -1.f, 0.f}, {.1f, 1.f, 0.f}, {1.7f, 1.f, 0.f}}},
                             "mask render owner");
    auto mask = trans::TransDB::create<FiberMaskDB>();
    mask->setDimensions({1.2f, 1.2f, 1.f});
    mask->setPosition({-.9f, 0, .5f});
    if (!doc->attachOwnedChild(graph.instance->getDBInstanceID(), mask->getDBInstanceID(),
                               FiberMaskDB::kOwnerRelation))
        return 4;
    TempDBScope scope;
    auto draft = scope.create<TransientPolyDataActorDB>();
    draft->setUseCellColors(true);
    FiberMaskDB::Region region;
    region.dimensions = {1.2f, 1.2f, 1.2f};
    draft->setGeometry(FiberMaskGeometryUtils::createMesh(region.shape, region.dimensions));
    draft->setPosition({.9f, 0, .5f});
    draft->setPickable(false);
    draft->getMaterial()->setLighting(false);
    draft->getMaterial()->setDiffuseColor({1.f, .1f, .1f});
    draft->setOpacity(.27f);
    auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false);
    camera->setPosition({0, 0, 8});
    camera->setTarget({0, 0, 0});
    camera->setUpVector({0, 1, 0});
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::PERSPECTIVE);
    camera->setFieldOfView(35);
    auto window = trans::TransDB::create<WindowDB>();
    doc->registerDBInstance(window, AppDBTypes::WINDOW_DB);
    if (!window->bindCameraId(camera->getDBInstanceID()))
        return 7;
    window->getCoordinateSystem()->setLogicalViewportSize({192, 192});
    window->updateActiveCamera();
    doc->setActiveWindow(window->getDBInstanceID());
    SelectionBridge::instance()->setSelectedObjects({graph.instance->getDBInstanceID()});
    if (!FiberMaskBridge::instance()->enterSelectedModel()) return 11;
    std::shared_ptr<TransientPolyDataActorDB> savedPreview;
    for (const auto id : doc->getAllDBInstanceIds(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB)) {
        const auto actor = doc->getDB<TransientPolyDataActorDB>(id);
        if (actor && actor->isVisible() && actor->isPickable()) savedPreview = actor;
    }
    if (!savedPreview) return 12;
    // Keep the known rendering fixture's projection after entering the real tool.
    camera->setPosition({0, 0, 8});
    camera->setTarget({0, 0, 0});
    window->updateActiveCamera();
    const auto sendPointer = [&](const QString& type, Vector3 position) {
        const auto screen = window->getCoordinateSystem()->screenFromWorld(position);
        ViewportInputRouter::getInstance()->pushMouseEvent(
            window->getDBInstanceID().getValue(), type,
            type == "move" ? Qt::NoButton : Qt::LeftButton,
            type == "press" ? Qt::LeftButton : Qt::NoButton, {},
            Qt::NoModifier, false, screen.x, screen.y, screen.x,
            screen.y, screen.x, screen.y);
    };
    GeoPlatform::Rendering::RendererInstanceContext context;
    context.windowId = window->getDBInstanceID();
    context.cameraId = camera->getDBInstanceID();
    auto thread = createOffscreenRenderer(
        root, u"filament", QSize(192, 192), context,
        GeoPlatform::Rendering::appPickEligibility());
    if (!thread) return 3;
    const auto picker = thread->pickCapability();
    if (!picker) return 13;
    int stage = 0, result = 5, frames = 0, initialRed = 0, initialFootprint = 0;
    double referenceCyanX = 0;
    QTimer heartbeat;
    heartbeat.setInterval(40);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { thread->requestRender(); });
    QObject::connect(
        thread.get(), &GeoPlatform::Rendering::IRendererSession::frameReady, &app,
        [&] {
            const auto acquired = thread->tryAcquireReadyFrame();
            if (!acquired) return;
            GeoPlatform::Rendering::Test::ReadbackFrame lease(*thread, acquired->frameId);
            const auto texture = static_cast<GLuint>(acquired->nativeTexture);
            const auto size = acquired->pixelSize;
            if (root.makeCurrent(&surface)) {
                auto* gl = root.extraFunctions();
                GLuint frame = 0;
                gl->glGenFramebuffers(1, &frame);
                gl->glBindFramebuffer(GL_FRAMEBUFFER, frame);
                gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                           texture, 0);
                if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                    QImage image(size, QImage::Format_RGBA8888);
                    if (image.isNull()) {
                        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
                        gl->glDeleteFramebuffers(1, &frame);
                        root.doneCurrent();
                        return;
                    }
                    gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                    lease.begin();
                    gl->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE,
                                     image.bits());
                    const bool readbackOk = gl->glGetError() == GL_NO_ERROR;
                    lease.finish(readbackOk);
                    if (!readbackOk) {
                        result = 6;
                        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
                        gl->glDeleteFramebuffers(1, &frame);
                        root.doneCurrent();
                        app.quit();
                        return;
                    }
                    // Alpha blending against the light background produces pale colors.
                    // Channel differences measure tint; opaque-color ratios do not.
                    int red = 0, cyan = 0, cyanX = 0, footprint = 0;
                    // The textured bed also contains warm pixels. Probe red only
                    // over the opaque model face used by the depth-occlusion check.
                    window->updateActiveCamera();
                    const auto bounds = graph.instance->worldBounds();
                    const auto a = window->getCoordinateSystem()->screenFromWorld(
                        {bounds.min.x, bounds.min.y, bounds.max.z});
                    const auto b = window->getCoordinateSystem()->screenFromWorld(
                        {bounds.max.x, bounds.max.y, bounds.max.z});
                    const int left = int(std::min(a.x, b.x)) + 2;
                    const int right = int(std::max(a.x, b.x)) - 2;
                    const int bottom = size.height() - int(std::max(a.y, b.y)) + 2;
                    const int top = size.height() - int(std::min(a.y, b.y)) - 2;
                    const auto draftLeft = window->getCoordinateSystem()->screenFromWorld({.15f, 0, bounds.min.z}).x;
                    for (int y = 0; y < size.height(); ++y)
                        for (int x = 0; x < size.width(); ++x) {
                            const auto c = image.pixelColor(x, y);
                            red += x >= left && x <= right && y >= bottom && y <= top && c.red() > 50 && c.red() - c.green() > 20 &&
                                   c.red() - c.blue() > 20;
                            if (c.blue() > 50 && c.green() > 50 && c.blue() - c.red() > 20 &&
                                c.green() - c.red() > 10) {
                                ++cyan;
                                cyanX += x;
                                if (x > draftLeft)
                                    ++footprint;
                            }
                        }
                    if (++frames == 20 || frames % 100 == 0) {

                        std::cerr << "Stage " << stage << " probe pixels red=" << red << " cyan=" << cyan << "\n";
                    }
                    if (stage == 0 && red >= 12 && cyan >= 12) {

                        initialRed = red;
                        stage = 20;
                        frames = 0;
                        // Native Filament picking ignores transparent primitives by default.
                        draft->setOpacity(1);
                    } else if (stage == 20 && frames >= 4 && red >= 12) {
                        stage = 23;
                        const auto p = window->getCoordinateSystem()->screenFromWorld({.9f, 0, 1.1f});
                        GeoPlatform::Rendering::RenderPickRequest request;
                        request.requestId = 71;
                        request.normalizedPosition = QPointF(p.x / size.width(), p.y / size.height());
                        picker->requestPick(request);
                    } else if (stage == 21 && red >= 12) {
                        stage = 22;
                        const auto p = window->getCoordinateSystem()->screenFromWorld({.9f, 0, 1.1f});
                        GeoPlatform::Rendering::RenderPickRequest request;
                        request.requestId = 72;
                        request.normalizedPosition = QPointF(p.x / size.width(), p.y / size.height());
                        picker->requestPick(request);
                    } else if (stage == 1 && red == 0 && cyan >= 12) {
                        // Normal scene depth must occlude the box; restore it in front.
                        stage = 2;
                        draft->setPosition({.9f, 0, .5f});
                    } else if (stage == 2 && red >= 12 && cyan >= 12) {
                        stage = 3;
                        region.dimensions = {1.8f, 1.8f, 1.2f};
                        draft->setGeometry(
                            FiberMaskGeometryUtils::createMesh(region.shape, region.dimensions));
                    } else if (stage == 3 && red > initialRed * 1.2 && cyan >= 12) {

                        stage = 4;
                        draft.reset();
                        scope.clear();
                    } else if (stage == 4 && red == 0 && cyan >= 12) {

                        stage = 5;
                        mask->setVisible(false);
                        savedPreview->setVisible(false);
                    } else if (stage == 5 && red == 0 && cyan == 0) {
                        stage = 6;
                        mask->setVisible(true);
                        savedPreview->setVisible(true);
                    } else if (stage == 6 && cyan >= 12) {
                        referenceCyanX = double(cyanX) / cyan;
                        stage = 12;
                        mask->setPosition({-.45f, 0, .5f});
                    } else if (stage == 12 && cyan >= 12 && double(cyanX) / cyan > referenceCyanX + 5) {
                        // Round-trip the mask-local edit before starting a new Ctrl gesture.
                        stage = 14;
                        mask->setPosition({-.9f, 0, .5f});
                    } else if (stage == 14 && cyan >= 12 && std::abs(double(cyanX) / cyan - referenceCyanX) < 2) {
                        FiberMaskBridge::instance()->cancel();
                        savedPreview.reset();
                        stage = 7;
                        // From here, preview notifications must request frames without polling.
                        heartbeat.stop();
                        SelectionBridge::instance()->setSelectedObjects(
                            {graph.instance->getDBInstanceID()});
                        if (!FiberMaskBridge::instance()->enterSelectedModel()) {
                            result = 8;
                            app.quit();
                        } else {
                            FiberMaskBridge::instance()->request("new");
                            window->updateActiveCamera();
                            sendPointer("press", {.3f, -.7f, bounds.min.z});
                            sendPointer("release", {.3f, -.7f, bounds.min.z});
                            sendPointer("move", {.8f, -.2f, bounds.min.z});
                        }
                    } else if (stage == 7 && footprint >= 12) {
                        // No button is down while the footprint grows.
                        if (FiberMaskBridge::instance()->state().value("stage").toInt() != 1) {
                            result = 9;
                            app.quit();
                        } else {

                            initialFootprint = footprint;
                            stage = 8;
                            sendPointer("move", {1.5f, .7f, bounds.min.z});
                        }
                    } else if (stage == 8 && footprint > initialFootprint * 1.5) {

                        stage = 9;
                        FiberMaskBridge::instance()->cancel();
                    } else if (stage == 9 && cyan == 0) {
                        stage = 10;
                        if (!FiberMaskBridge::instance()->enterSelectedModel()) {
                            result = 10;
                            app.quit();
                        }
                    } else if (stage == 10 && cyan >= 12) {
                        stage = 11;
                        doc->unregisterDBInstance(graph.instance->getDBInstanceID());
                    } else if (stage == 11 && red == 0 && cyan == 0) {
                        result = 0;
                        heartbeat.stop();
                        thread->requestShutdown();
                        app.quit();
                    }
                }
                gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
                gl->glDeleteFramebuffers(1, &frame);
                root.doneCurrent();
            }
        },
        Qt::QueuedConnection);
    QObject::connect(picker.get(), &GeoPlatform::Rendering::IRenderPickCapability::pickCompleted, &app,
        [&](const GeoPlatform::Rendering::RenderPickResult& pick) {
            if (pick.requestId != 71 && pick.requestId != 72) return;
            const bool correct = pick.requestId == 71
                ? pick.status == GeoPlatform::Rendering::PickStatus::Miss
                : pick.status == GeoPlatform::Rendering::PickStatus::Hit &&
                  pick.payload.objectId == draft->getDBInstanceID();
            if (!correct) {
                std::cerr << "Temporary actor Pickable-only GPU update failed: request=" << pick.requestId
                          << " status=" << int(pick.status) << " id=" << pick.payload.objectId.getValue() << '\n';
                result = 13;
                heartbeat.stop();
                thread->requestShutdown();
                app.quit();
                return;
            }
            if (pick.requestId == 71) {
                draft->setPickable(true); // Deliberately no geometry/material rebuild.
                stage = 21; // Cross a completed frame before submitting the next query.
            } else {
                stage = 1;
                draft->setOpacity(.27f);
                // Place the red box entirely behind the opaque upper face.
                draft->setPosition({.9f, 0, 0});
            }
        }, Qt::QueuedConnection);
    QObject::connect(
        thread.get(), &GeoPlatform::Rendering::IRendererSession::renderingFailed, &app,
        [&] {
            result = 6;
            app.quit();
        },
        Qt::QueuedConnection);
    QTimer::singleShot(15000, &app, [&] {
        std::cerr << "Fiber mask render timeout at stage " << stage << '\n';
        heartbeat.stop();
        thread->requestShutdown();
        app.quit();
    });
    thread->start();
    heartbeat.start();
    app.exec();
    thread->requestShutdown();
    if (!thread->shutdownBlocking(5000, 0)) return 14;
    ActionManager::getInstance()->cleanupBeforeShutdown();
    if (result == 0)
        std::cout << "Filament pixels verified: confirmed mask, draft occlusion, live resize, "
                     "mask/owner transform updates, Ctrl drag before release, cancel, hide/show and "
                     "cascade deletion\n";
    return result;
}
