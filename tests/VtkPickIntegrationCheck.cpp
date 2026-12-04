#include <AppRenderingRegistration.hpp>
#include "renderThread.hpp"
#include "VtkBackendRegistration.hpp"
#include "VtkDBSyncFactory.hpp"
#include "IDBSync.hpp"
#include "../src/PrintWorkspace/PrintBedToolbar.hpp"

#include <CameraDB.hpp>
#include <ModelGraphRelations.hpp>
#include "TestModelGraphFixture.hpp"
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <FPSMonitor.hpp>
#include <TempDBScope.hpp>
#include <PrintBedTemplateDB.hpp>
#include <TransactionManager.hpp>
#include <SnapPreviewDB.hpp>
#include <TransientPolyDataActorDB.hpp>
#include <vtkCellArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkMapper.h>
#include <vtkActor.h>
#include <vtkImageData.h>
#include <vtkPropAssembly.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkTexture.h>
#include <QOpenGLFunctions>

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QScopeGuard>
#include <QSurfaceFormat>
#include <QTest>
#include <QTimer>

#include <atomic>
#include <memory>
#include <iostream>
#include <cstring>

class ReadbackCompleted final : public GPlatform::Rendering::IFrameCompletion {
public:
    GPlatform::Rendering::CompletionStatus poll() noexcept override {
        return GPlatform::Rendering::CompletionStatus::Complete;
    }
    bool wait() noexcept override { return true; }
};

int checkPlateToolbarVtk(QGuiApplication& app, QOpenGLContext& rootContext) {
    using namespace GPlatform::Rendering;
    const bool rename = app.arguments().contains("--plate-name");
    const auto button = PrintBedToolbar::Button::Lock;
    const bool missingOpen = app.arguments().contains("--missing-open");
    const bool missingClosed = app.arguments().contains("--missing-closed");
    if (missingOpen) Q_CLEANUP_RESOURCE(plate_toolbar_open);
    if (missingClosed) Q_CLEANUP_RESOURCE(plate_toolbar_closed);
    for (bool locked : {false, true}) {
        const auto& normal = PrintBedToolbar::icon(button, false, locked);
        const auto& hover = PrintBedToolbar::icon(button, true, locked);
        const bool missing = locked ? missingClosed : missingOpen;
        if (normal.isNull() != missing || hover.isNull() != missing ||
            PrintBedToolbar::covers(button, .5f, .5f, locked) == missing ||
            PrintBedToolbar::covers(button, 0.f, 0.f, locked)) return 20;
        for (int y = 0; y < normal.height(); ++y) {
            for (int x = 0; x < normal.width(); ++x) {
                const int alpha = qAlpha(normal.pixel(x,y));
                if (alpha != qAlpha(hover.pixel(x,y)) || bool(alpha) != PrintBedToolbar::covers(button,
                        (x + .5f) / normal.width(), (y + .5f) / normal.height(), locked)) return 21;
            }
        }
    }

    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    const auto camera = trans::TransDB::create<CameraDB>();
    camera->setPosition({100,100,300});
    camera->setTarget({100,100,0});
    camera->setUpVector({0,1,0});
    int isolatedNotifications = 0;
    const auto listener = document->addChangeListener([&](const auto& change) {
        if (change.id == bed->getDBInstanceID() && change.propertyName == (rename ? "PlateName" : "Locked")) {
            ++isolatedNotifications;
            throw std::runtime_error("Early plate observer ahead of real VTK views");
        }
    });
    const auto removeListener = qScopeGuard([&] { document->removeChangeListener(listener); });
    const auto readView = std::make_shared<DocumentManagerReadView>(*document);
    std::array<std::shared_ptr<RenderThread>, 2> views;
    const std::array viewIds{DBInstanceID(4343), DBInstanceID(4344)};
    const auto shutdown = qScopeGuard([&] {
        for (auto& view : views) if (view && view->isRunning()) {
            QMetaObject::invokeMethod(view.get(), "shutDown", Qt::QueuedConnection);
            view->wait(5000);
        }
    });
    const auto mount = [&](int index, RendererRole role) {
        auto context = std::make_unique<QOpenGLContext>();
        context->setFormat(rootContext.format());
        context->setShareContext(&rootContext);
        if (!context->create() || !context->isValid()) return false;
        auto surface = std::make_shared<QOffscreenSurface>();
        surface->setFormat(context->format());
        surface->create();
        if (!surface->isValid()) return false;
        RendererInstanceContext rendererContext;
        rendererContext.role = role;
        rendererContext.windowId = viewIds[index];
        rendererContext.cameraId = camera->getDBInstanceID();
        auto& view = views[index];
        view = RenderThread::create(QSize(128,128), nullptr, rendererContext, readView);
        auto* renderSurface = surface.get();
        view->setsurface(renderSurface);
        view->setSurfaceOwner(surface);
        context->moveToThread(view.get());
        auto* sharedContext = context.release();
        view->setcontext(sharedContext);
        view->moveToThread(view.get());
        QObject::connect(view.get(), &RenderThread::textureReady, &app, [weak = std::weak_ptr(view)] {
            const auto readyView = weak.lock();
            if (!readyView) return;
            const auto exchange = readyView->frameExchange();
            if (const auto frame = exchange->acquire()) {
                exchange->installed(frame->frameId);
                exchange->release({frame->frameId, std::make_shared<ReadbackCompleted>()});
                readyView->wakeFrameProgress();
                readyView->onFrameAcquired();
            }
        }, Qt::QueuedConnection);
        view->start();
        view->requestRender();
        return true;
    };
    if (rename) {
        const auto pixels = [&](int index) {
            QByteArray data;
            const auto view = views[index];
            QMetaObject::invokeMethod(view.get(), [&] {
                const auto renderer = view->getRendererForLayer(RenderLayer::GEOMETRY);
                if (!renderer) return;
                auto* props = renderer->GetViewProps();
                vtkCollectionSimpleIterator it;
                props->InitTraversal(it);
                while (auto* prop = props->GetNextProp(it)) {
                    auto* actor = vtkActor::SafeDownCast(prop);
                    if (!actor || !actor->GetVisibility() || !actor->GetTexture()) continue;
                    auto* image = actor->GetTexture()->GetInput();
                    if (!image || image->GetNumberOfScalarComponents() != 4) continue;
                    const auto* bounds = actor->GetBounds();
                    if (bounds[2] <= bed->getHeight()) continue;
                    data = QByteArray(static_cast<const char*>(image->GetScalarPointer()), 4 * image->GetNumberOfPoints());
                    return;
                }
            }, Qt::BlockingQueuedConnection);
            return data;
        };
        const auto renameTo = [&](const std::string& name) {
            TransactionGuard transaction("Change fixture name");
            bed->setPlateName(name);
            transaction.commit();
        };
        const auto bothNames = [&](const QByteArray& expected) {
            return QTest::qWaitFor([&] { return pixels(0) == expected && pixels(1) == expected; }, 3000);
        };
        history.clear();
        QByteArray unnamed, custom;
        if (!mount(0, RendererRole::Prepare) || !QTest::qWaitFor([&] {
                unnamed = pixels(0);
                return !unnamed.isEmpty();
            }, 3000)) return 28;
        renameTo("<b>First</b> &amp;");
        if (!QTest::qWaitFor([&] {
                custom = pixels(0);
                return !custom.isEmpty() && custom != unnamed;
            }, 3000) || !mount(1, RendererRole::Preview) || !bothNames(custom)) return 29;
        if (!history.undo() || !bothNames(unnamed) || !history.redo() || !bothNames(custom)) return 30;
        for (const auto& view : views)
            QMetaObject::invokeMethod(view.get(), [view] { view->setRenderingSuspended(true); }, Qt::BlockingQueuedConnection);
        renameTo("Intermediate name");
        renameTo({});
        if (!history.undo() || !history.redo()) return 31;
        document->notifyChange(bed.get(), ChangeType::PROPERTY_CHANGED);
        for (const auto& view : views)
            QMetaObject::invokeMethod(view.get(), [view] { view->setRenderingSuspended(false); }, Qt::BlockingQueuedConnection);
        if (!bothNames(unnamed) || isolatedNotifications != 7) return 32;
        const auto preview = views[1];
        const auto propCount = [&] {
            int count = 0;
            QMetaObject::invokeMethod(preview.get(), [&] {
                count = preview->getRendererForLayer(RenderLayer::GEOMETRY)
                            ->GetViewProps()->GetNumberOfItems();
            }, Qt::BlockingQueuedConnection);
            return count;
        };
        const auto before = propCount();
        const auto drained = std::make_shared<std::atomic<int>>(0);
        preview->dispatchCommand([preview, bed, readView, drained](auto*, auto*) {
            // Scope reconciliation can retire one sync while its commands are
            // queued. Neither initialization nor its nested update may leave props behind.
            auto retired = VtkDBSyncFactory::getInstance().createDBSync(
                trans::TypeID(static_cast<uint32_t>(TypeID::PRINT_BED_DB)), RendererRole::Preview, bed);
            if (!retired) {
                drained->store(-1);
                return;
            }
            retired->setDocumentReadView(readView);
            retired->initialize(bed->getDBInstanceID(),
                                preview->getRendererForLayer(RenderLayer::GEOMETRY), preview);
            retired->cleanup(bed->getDBInstanceID());
            preview->dispatchCommand([preview, drained](auto*, auto*) {
                preview->dispatchCommand([drained](auto*, auto*) { drained->store(1); });
            });
        });
        if (!QTest::qWaitFor([&] { return drained->load() != 0; }, 3000) ||
            drained->load() != 1 || propCount() != before) {
            std::cerr << "Retired print plate left VTK decorations\n";
            return 38;
        }
        std::cout << "Prepare and Preview name textures matched through edits, replay, new mount, coalescing and refresh\n";
        return 0;
    }
    const auto textureIs = [&](int index, bool locked, bool hovered) {
        const auto view = views[index];
        const auto& expected = PrintBedToolbar::icon(button, hovered, locked);
        return QTest::qWaitFor([&] {
            bool matches = false;
            QMetaObject::invokeMethod(view.get(), [&] {
                const auto overlay = view->getRendererForLayer(RenderLayer::OVERLAY);
                if (!overlay) return;
                auto* props = overlay->GetViewProps();
                vtkCollectionSimpleIterator it;
                props->InitTraversal(it);
                while (auto* prop = props->GetNextProp(it)) {
                    auto* assembly = vtkPropAssembly::SafeDownCast(prop);
                    if (!assembly || assembly->GetParts()->GetNumberOfItems() != 1) continue;
                    auto* actor = vtkActor::SafeDownCast(assembly->GetParts()->GetItemAsObject(0));
                    if (!actor) continue;
                    const auto* texture = actor->GetTexture();
                    if (expected.isNull()) {
                        matches = !actor->GetVisibility() && !texture;
                        return;
                    }
                    auto* image = actor->GetTexture() ? actor->GetTexture()->GetInput() : nullptr;
                    matches = actor->GetVisibility() && image && image->GetDimensions()[0] == expected.width() &&
                        image->GetDimensions()[1] == expected.height() && image->GetNumberOfScalarComponents() == 4 &&
                        std::memcmp(image->GetScalarPointer(), expected.constBits(), expected.sizeInBytes()) == 0;
                    return;
                }
            }, Qt::BlockingQueuedConnection);
            return matches;
        }, 3000);
    };
    const auto toggle = [&] {
        TransactionGuard transaction("Toggle fixture lock");
        bed->setLocked(!bed->getLocked());
        transaction.commit();
    };
    const auto hovered = [&](bool hover) {
        for (int i = 0; i < int(views.size()); ++i) {
            PrintBedToolbar::setHover(viewIds[i], hover ? std::optional{PrintBedToolbar::Target{bed->getDBInstanceID(), button}} : std::nullopt);
            if (views[i]) views[i]->markSceneChanged();
        }
    };
    const auto previewHasNoTools = [&] {
        const auto view = views[1];
        return QTest::qWaitFor([&] {
            bool hasBedWithoutTools = false;
            QMetaObject::invokeMethod(view.get(), [&] {
                const auto geometry = view->getRendererForLayer(RenderLayer::GEOMETRY);
                const auto overlay = view->getRendererForLayer(RenderLayer::OVERLAY);
                if (!geometry || !overlay || geometry->GetViewProps()->GetNumberOfItems() == 0) return;
                hasBedWithoutTools = true;
                auto* props = overlay->GetViewProps();
                vtkCollectionSimpleIterator it;
                props->InitTraversal(it);
                while (auto* prop = props->GetNextProp(it))
                    if (auto* assembly = vtkPropAssembly::SafeDownCast(prop);
                        assembly && assembly->GetParts()->GetNumberOfItems() > 0) hasBedWithoutTools = false;
            }, Qt::BlockingQueuedConnection);
            return hasBedWithoutTools;
        }, 3000);
    };
    const auto verify = [&](bool locked, bool hover) {
        return textureIs(0, locked, hover) && previewHasNoTools();
    };
    history.clear();
    if (!mount(0, RendererRole::Prepare) || !textureIs(0, false, false)) return 22;
    toggle();
    if (!textureIs(0, true, false) || !mount(1, RendererRole::Preview) || !verify(true, false)) return 23;
    hovered(true);
    if (!verify(true, true) || !history.undo() || !verify(false, true) ||
        !history.redo() || !verify(true, true)) return 24;
    for (const auto& view : views)
        QMetaObject::invokeMethod(view.get(), [view] { view->setRenderingSuspended(true); }, Qt::BlockingQueuedConnection);
    toggle();
    toggle();
    if (!history.undo() || !history.redo() || !history.undo() || bed->lockedForRendering()) return 25;
    document->notifyChange(bed.get(), ChangeType::PROPERTY_CHANGED);
    for (const auto& view : views)
        QMetaObject::invokeMethod(view.get(), [view] { view->setRenderingSuspended(false); }, Qt::BlockingQueuedConnection);
    if (!verify(false, true)) return 26;
    hovered(false);
    if (!verify(false, false) || isolatedNotifications != 8) return 27;
    std::cout << "Prepare lock textures matched CPU alpha through replay and coalescing, and Preview omitted the toolbar\n";
    return 0;
}

int main(int argc, char** argv) {
    GPlatform::Rendering::registerAppRendering();
    QGuiApplication app(argc, argv);
    const bool firstFrameOnly = app.arguments().contains("--first-frame");
    GPlatform::Rendering::registerVtkBackendModule();

    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(4, 1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    format.setStencilBufferSize(8);

    QOpenGLContext rootContext;
    rootContext.setFormat(format);
    if (!rootContext.create() || !rootContext.isValid()) {
        return 1;
    }
    QOffscreenSurface rootSurface;
    rootSurface.setFormat(rootContext.format());
    rootSurface.create();
    if (!rootSurface.isValid() || !rootContext.makeCurrent(&rootSurface)) {
        return 2;
    }

    if (app.arguments().contains("--plate-lock") || app.arguments().contains("--plate-name")) {
        rootContext.doneCurrent();
        return checkPlateToolbarVtk(app, rootContext);
    }

    auto* sharedContext = new QOpenGLContext();
    sharedContext->setFormat(rootContext.format());
    sharedContext->setShareContext(&rootContext);
    if (!sharedContext->create() || !sharedContext->isValid()) {
        delete sharedContext;
        return 3;
    }
    auto* renderSurface = new QOffscreenSurface();
    renderSurface->setFormat(sharedContext->format());
    renderSurface->create();
    if (!renderSurface->isValid()) {
        delete renderSurface;
        delete sharedContext;
        return 4;
    }
    rootContext.doneCurrent();

    ModelGraphRelations::registerRelations();
    const auto cubeGraph = createTestBoxModel();
    if (!cubeGraph) return 15;
    const auto cube = cubeGraph.instance;
    auto camera = trans::TransDB::create<CameraDB>();
    // A translated marker is outside VTK's default camera. The first frame
    // must already use the document camera, without a second frame to repair it.
    const float focusX = firstFrameOnly ? 100.0f : 0.0f;
    camera->setPosition(Vector3(focusX, -4.0f, 3.0f));
    camera->setTarget(Vector3(focusX, 0.0f, 0.0f));
    camera->setUpVector(Vector3(0.0f, 0.0f, 1.0f));

    TempDBScope hintScope;
    auto hint = hintScope.create<SnapPreviewDB>();
    hint->setPreview(DBInstanceID(4343), {{{focusX - 1, 0, 0}, {focusX + 1, 0, 0}}});
    hint->setVisible(true);
    // A solid green candidate lies fully inside the cube. It must be hidden
    // normally and visible when the owner requests an Orca-style gizmo pass.
    auto overlay = hintScope.create<TransientPolyDataActorDB>();
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->InsertNextPoint(-1, 0, -1);
    points->InsertNextPoint(1, 0, -1);
    points->InsertNextPoint(0, 0, 1);
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    const vtkIdType triangle[3]{0, 1, 2};
    cells->InsertNextCell(3, triangle);
    auto geometry = vtkSmartPointer<vtkPolyData>::New();
    geometry->SetPoints(points);
    geometry->SetPolys(cells);
    overlay->setPickable(false);
    overlay->setGeometry(geometry);
    overlay->getMaterial()->setColor({0, 1, 0});
    overlay->getMaterial()->setDiffuseColor({0, 1, 0});
    overlay->getMaterial()->setLighting(false);
    const int originalOffsetMode=vtkMapper::GetResolveCoincidentTopology();

    auto document = std::make_shared<DocumentManagerReadView>(
        *DocumentManager::instance());
    GPlatform::Rendering::RendererInstanceContext rendererContext;
    rendererContext.role = GPlatform::Rendering::RendererRole::Prepare;
    rendererContext.windowId = DBInstanceID(4343);
    rendererContext.cameraId = camera->getDBInstanceID();
    FPSMonitor fpsMonitor;
    auto renderThread = RenderThread::create(
        QSize(96, 96), &fpsMonitor, rendererContext, document);
    renderThread->setcontext(sharedContext);
    renderThread->setsurface(renderSurface);
    const auto surfaceOwner = std::shared_ptr<QOffscreenSurface>(renderSurface);
    renderThread->setSurfaceOwner(surfaceOwner);
    sharedContext->moveToThread(renderThread.get());
    renderThread->moveToThread(renderThread.get());

    bool receivedFrame = false;
    bool receivedPick = false;
    bool pickRequested = false;
    int result = 5;
    int previewPhase = 0;
    bool finished = false;
    const auto finish = [&](int code) {
        if (finished) return;
        // Queued texture notifications can arrive after shutdown has destroyed
        // the shared textures. Only inspect frames while the check is active.
        finished = true;
        result = code;
        QMetaObject::invokeMethod(renderThread.get(), "shutDown", Qt::QueuedConnection);
        app.quit();
    };
    const auto finishWhenComplete = [&] {
        if (!receivedFrame || !receivedPick || previewPhase != 0) {
            return;
        }
        previewPhase = 1;
        hint->setPreview(DBInstanceID(4344), {{{-1, 0, 0}, {1, 0, 0}}});
        renderThread->requestRender();
    };
    QObject::connect(
        renderThread.get(), &RenderThread::textureReady, &app,
        [&]() {
            if (finished) return;
            auto frame = renderThread->frameExchange()->acquire();
            if (!frame || !frame->hasTexture() || frame->pixelSize != QSize(96, 96)) {
                finish(6);
                return;
            }
            const auto textureId = static_cast<GLuint>(frame->nativeTexture);
            renderThread->frameExchange()->installed(frame->frameId);
            // The hint runs through the interior of the cube. Its overlay must
            // remain visible while the normal surface picker still hits the cube.
            bool hintVisible=false, overlayVisible=false;
            if (rootContext.makeCurrent(&rootSurface)) {
                auto* gl=rootContext.functions();
                GLuint framebuffer=0;gl->glGenFramebuffers(1,&framebuffer);
                gl->glBindFramebuffer(GL_FRAMEBUFFER,framebuffer);
                gl->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textureId,0);
                unsigned char pixels[5*5*4]{};
                gl->glReadPixels(46,46,5,5,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
                for (int i=0;i<25;++i) {
                    hintVisible |= pixels[i*4]>220 && pixels[i*4+1]<100 && pixels[i*4+2]<100;
                    overlayVisible |= pixels[i*4]<100 && pixels[i*4+1]>220 && pixels[i*4+2]<100;
                }
                gl->glBindFramebuffer(GL_FRAMEBUFFER,0);gl->glDeleteFramebuffers(1,&framebuffer);
                rootContext.doneCurrent();
            }
            if (vtkMapper::GetResolveCoincidentTopology()!=originalOffsetMode) {
                std::cerr<<"View hint was obscured or changed global mapper state\n";
                finish(12);return;
            }
            // glReadPixels above synchronously completed the test's only GPU
            // read of this texture. Return that lease through the real exchange.
            renderThread->frameExchange()->release({frame->frameId, std::make_shared<ReadbackCompleted>()});
            renderThread->wakeFrameProgress();
            renderThread->onFrameAcquired();
            if (firstFrameOnly) {
                if (frame->frameId != 1) {
                    std::cerr << "First-frame check missed frame 1\n";
                    finish(17);
                    return;
                }
                if (!hintVisible)
                    std::cerr << "First published frame did not use the document camera\n";
                finish(hintVisible ? 0 : 16);
                return;
            }
            if (previewPhase != 0) {
                if (previewPhase == 1 && !hintVisible) {
                    // Owner changes must take effect without recreating the DB.
                    previewPhase = 2;
                    hint->setPreview(DBInstanceID(4343), {{{-1, 0, 0}, {1, 0, 0}}});
                } else if (previewPhase == 2 && hintVisible) {
                    previewPhase = 3;
                    hint->setPreview(DBInstanceID(4343), {});
                } else if (previewPhase == 3 && !hintVisible) {
                    if (overlayVisible) {
                        std::cerr << "Ordinary transient geometry bypassed scene depth\n";
                        finish(13); return;
                    }
                    previewPhase = 4;
                    overlay->setDrawOnTop(true);
                } else if (previewPhase == 4 && overlayVisible) {
                    previewPhase = 5;
                    overlay->setDrawOnTop(false);
                } else if (previewPhase == 5 && !overlayVisible) {
                    finish(0);
                    return;
                }
                renderThread->requestRender();
                return;
            }
            receivedFrame = hintVisible;
            if (!pickRequested) {
                pickRequested = true;
                GPlatform::Rendering::RenderPickRequest pickRequest;
                pickRequest.requestId = 1;
                pickRequest.normalizedPosition = QPointF(0.5, 0.5);
                pickRequest.detail = GPlatform::Rendering::PickDetail::Surface;
                renderThread->requestPick(pickRequest);
                renderThread->requestRender();
            }
            finishWhenComplete();
        }, Qt::QueuedConnection);
    QObject::connect(
        renderThread.get(), &RenderThread::pickCompleted, &app,
        [&](const GPlatform::Rendering::RenderPickResult& pick) {
            if (finished) return;
            if (pick.requestId != 1 ||
                pick.status != GPlatform::Rendering::PickStatus::Hit ||
                pick.payload.objectId != cube->getDBInstanceID() ||
                pick.payload.partId != cubeGraph.part->getDBInstanceID() ||
                pick.windowId != rendererContext.windowId) {
                std::cerr << "VTK Pick mismatch request=" << pick.requestId
                          << " status=" << static_cast<int>(pick.status)
                          << " object=" << pick.payload.objectId.getValue()
                          << " expected=" << cube->getDBInstanceID().getValue()
                          << " window=" << pick.windowId.getValue() << '\n';
                finish(7);
                return;
            }
            receivedPick = true;
            finishWhenComplete();
        }, Qt::QueuedConnection);

    QTimer::singleShot(15000, &app, [&] {
        std::cerr << "Snap render check timed out at phase " << previewPhase << " frame=" << receivedFrame << " pick=" << receivedPick << "\n";
        finish(8);
    });

    renderThread->start();
    renderThread->requestRender();
    app.exec();
    if (renderThread->isRunning()) {
        QMetaObject::invokeMethod(
            renderThread.get(), "shutDown", Qt::QueuedConnection);
        renderThread->wait(5000);
    }
    return result;
}
