#include <CameraDB.hpp>
#include <AppDBTypes.hpp>

#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <GraphicsRuntime.hpp>
#include <RendererBackendCatalog.hpp>
#include <AppRendererBackend.hpp>
#include <RendererInstanceContext.hpp>
#include <RenderingContext.hpp>
#include <VtkDBSyncFactory.hpp>
#include <WindowDB.hpp>
#include <WindowDBManager.hpp>

#include <VtkAntialiasingSettings.hpp>

#include <QEvent>
#include <QGuiApplication>
#include <QSettings>
#include <QSize>
#include <QTemporaryDir>
#include <QString>

#include <future>
#include <iostream>
#include <string_view>
#include <thread>

namespace {

int fail(int code, const char* message) {
    std::cerr << message << '\n';
    return code;
}

int checkAntialiasing(int argc, char** argv) {
    using GeoPlatform::Rendering::RendererRole;
    using Settings = VtkAntialiasingSettings;

    QTemporaryDir config;
    if (!config.isValid()) return fail(30, "Could not isolate render.ini");
    qputenv("GEOPLATFORM_CONFIG_ROOT", config.path().toUtf8());
    const auto ini = config.filePath("render.ini");
    {
        QSettings seed(ini, QSettings::IniFormat);
        seed.setValue("Quality/Antialiasing", false);
        seed.setValue("Quality/AntialiasingType", "MSAA");
        seed.setValue("Quality/AntialiasingSamples", 16);
        seed.setValue("Quality/EnableBackgroundRendering", true);
        seed.setValue("RefreshRate/CustomRate", 144);
        seed.sync();
        if (seed.status() != QSettings::NoError) return fail(31, "Could not seed render.ini");
    }
    QGuiApplication app(argc, argv);
    auto settings = std::make_unique<Settings>();
    const auto saved = settings->antialiasingPreference();
    if (saved.enabled || saved.type != Settings::Msaa || saved.samples != 4)
        return fail(32, "Existing render.ini AA preference or sample normalization changed");

    const auto retiringWorker = Settings::workerAccess();
    QObject subscriber;
    int changes = 0;
    retiringWorker->subscribe(&subscriber, [&] { ++changes; });
    const Settings::AntialiasingResult fxaa{true, 0, Settings::AntialiasingFallback::SampleCount};
    retiringWorker->report(RendererRole::Prepare, saved.revision, fxaa);
    settings->setAntialiasingEnabled(true);
    settings->setAntialiasingSamples(8);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    if (settings->antialiasingResult(RendererRole::Prepare) || changes != 2)
        return fail(33, "AA changes did not invalidate the queued obsolete result or wake the subscriber");
    const auto current = retiringWorker->preference();
    retiringWorker->report(RendererRole::Preview, current.revision, fxaa);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    if (settings->antialiasingResult(RendererRole::Prepare) ||
        settings->antialiasingResult(RendererRole::Preview) != fxaa)
        return fail(34, "Current AA result was not routed to Preview");

    // Recreate the GUI owner while a worker retains its old lease past shutdown.
    // Sending with the replacement revision would corrupt its result if the
    // worker looked up the current QObject instead of using its own lease.
    retiringWorker->report(RendererRole::Prepare, current.revision, fxaa);
    std::promise<void> ownerReleased;
    auto released = ownerReleased.get_future();
    std::thread lateWorker([&] {
        released.wait();
        retiringWorker->report(RendererRole::Prepare, 0, fxaa);
    });
    settings.reset();
    auto replacement = std::make_unique<Settings>();
    ownerReleased.set_value();
    lateWorker.join();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    const auto restored = replacement->antialiasingPreference();
    QSettings disk(ini, QSettings::IniFormat);
    if (!restored.enabled || restored.type != Settings::Msaa || restored.samples != 8 ||
        replacement->antialiasingResult(RendererRole::Prepare) ||
        replacement->antialiasingResult(RendererRole::Preview) ||
        disk.value("Quality/EnableBackgroundRendering").toBool() != true ||
        disk.value("RefreshRate/CustomRate").toInt() != 144) {
        return fail(35, "Late AA result or unrelated INI keys crossed GUI owner lifetimes");
    }
    std::cout << "AA settings, render.ini, revision, and retiring worker checks passed.\n";
    return 0;
}

class TestSecondBackendFactory final
    : public GeoPlatform::Rendering::IRendererBackendFactory {
public:
    GeoPlatform::Rendering::RendererBackendDescriptor descriptor() const override {
        return {
            QStringLiteral("bevy-test"),
            QStringLiteral("Bevy Test"),
            {GeoPlatform::Rendering::GraphicsApi::OpenGL,
             GeoPlatform::Rendering::GraphicsApi::Metal}
        };
    }

    std::shared_ptr<GeoPlatform::Rendering::IRendererSession> createSession(
        const GeoPlatform::Rendering::RendererSessionCreateInfo&) const override {
        return {};
    }
};

} // namespace


int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--antialiasing")
        return checkAntialiasing(argc, argv);
    if (VtkAntialiasingSettings::workerAccess())
        return fail(36, "AA preferences were created before the GUI application");
    const RenderingContext authoredStyle;
    const RenderingContext prepareStyle = authoredStyle.withRendererRole(
        GeoPlatform::Rendering::RendererRole::Prepare);
    const RenderingContext previewStyle = authoredStyle.withRendererRole(
        GeoPlatform::Rendering::RendererRole::Preview);
    if (authoredStyle.getMaterialOverride().opacity != -1.0f ||
        prepareStyle.getMaterialOverride().opacity != -1.0f ||
        previewStyle.getMaterialOverride().opacity != 0.25f) {
        return fail(20, "Renderer role style did not isolate Preview opacity");
    }

    const RenderingContext previewWireframe =
        RenderingContext::createWireframeContext().withRendererRole(
            GeoPlatform::Rendering::RendererRole::Preview);
    if (previewWireframe.getMode() != RenderingMode::WIREFRAME ||
        previewWireframe.getMaterialOverride().opacity != 0.25f) {
        return fail(21, "Preview role style did not compose with visual mode");
    }

    auto* document = DocumentManager::instance();
    auto documentReadView =
        std::make_shared<DocumentManagerReadView>(*document);
    DocumentManager::instance()->transactionDocument().clearHistory();

    std::shared_ptr<WindowDB> firstWindow;
    std::shared_ptr<WindowDB> secondWindow;
    std::shared_ptr<CameraDB> firstCamera;
    std::shared_ptr<CameraDB> secondCamera;
    {
        TransientUpdateGuard transientUpdate;
        firstWindow = WindowDB::createForQmlItem(
            QStringLiteral("PrepareView"), QSize(800, 600));
        secondWindow = WindowDB::createForQmlItem(
            QStringLiteral("PreviewView"), QSize(800, 600));
        firstCamera = trans::TransDB::create<CameraDB>();
        secondCamera = trans::TransDB::create<CameraDB>();
    }

    if (!firstWindow || !secondWindow || !firstCamera || !secondCamera) {
        return fail(1, "Failed to create transient view objects");
    }
    if (document->getDBInstance(firstWindow->getDBInstanceID())) {
        return fail(2, "WindowDB auto-registered before WindowDBManager ownership");
    }

    WindowDBManager windowManager(document);
    windowManager.registerWindowDB(firstWindow);
    windowManager.registerWindowDB(secondWindow);
    if (documentReadView->get<WindowDB>(firstWindow->getDBInstanceID()) !=
            firstWindow ||
        documentReadView->getDBType(firstWindow->getDBInstanceID()) !=
            AppDBTypes::WINDOW_DB) {
        return fail(15, "Document Read View did not expose registered DB data");
    }
    const auto windowInstances = documentReadView->getDBs(AppDBTypes::WINDOW_DB);
    if (windowInstances.size() < 2) {
        return fail(16, "Document Read View type query omitted registered windows");
    }
    if (secondWindow->bindCameraId(firstWindow->getDBInstanceID())) {
        return fail(3, "WindowDB accepted a non-CameraDB association");
    }
    if (!firstWindow->bindCameraId(firstCamera->getDBInstanceID()) ||
        !secondWindow->bindCameraId(secondCamera->getDBInstanceID())) {
        return fail(4, "Initial immutable camera binding failed");
    }
    if (firstWindow->bindCameraId(secondCamera->getDBInstanceID())) {
        return fail(5, "WindowDB accepted a second camera binding");
    }
    if (DocumentManager::instance()->transactionDocument().canUndo()) {
        return fail(6, "Transient view creation polluted Undo history");
    }

    auto& graphicsRuntime = GeoPlatform::Rendering::GraphicsRuntime::instance();
    if (!graphicsRuntime.configureApi(GeoPlatform::Rendering::GraphicsApi::OpenGL)) {
        return fail(10, "Failed to configure the renderer contract runtime");
    }
    if (graphicsRuntime.configureApi(GeoPlatform::Rendering::GraphicsApi::Metal) ||
        !graphicsRuntime.bindDevice(
            GeoPlatform::Rendering::GraphicsApi::OpenGL, 0x1234) ||
        graphicsRuntime.bindDevice(
            GeoPlatform::Rendering::GraphicsApi::OpenGL, 0x5678)) {
        return fail(11, "GraphicsRuntime allowed an API or device replacement");
    }
    auto& catalog = GeoPlatform::Rendering::RendererBackendCatalog::instance();
    using namespace GeoPlatform::Rendering;
    AppRendererSessionFactory backendFactory;
    RendererBackendDescriptor vtkDescriptor;
    registerVtkRendererBackend([&](RendererBackendDescriptor descriptor, AppRendererSessionFactory factory) {
        vtkDescriptor = std::move(descriptor);
        backendFactory = std::move(factory);
        return true;
    });
    if (VtkAntialiasingSettings::workerAccess())
        return fail(37, "Pure factory registration initialized AA preferences");
    auto secondFactory = std::make_shared<TestSecondBackendFactory>();
    if (!catalog.registerFactory(secondFactory) ||
        catalog.registerFactory(secondFactory) ||
        !catalog.find(QStringLiteral("bevy-test")) ||
        catalog.backendIds().size() != 1) {
        return fail(12, "Renderer catalog cannot hold multiple backend factories");
    }
    if (!backendFactory || vtkDescriptor.backendId != QStringLiteral("vtk") ||
        !vtkDescriptor.supports(GraphicsApi::OpenGL)) {
        return fail(13, "Renderer catalog did not provide the VTK factory");
    }
    GeoPlatform::Rendering::RendererSessionCreateInfo createInfo;
    createInfo.physicalSize = QSize(64, 64);
    createInfo.rendererContext.role =
        GeoPlatform::Rendering::RendererRole::Prepare;
    createInfo.rendererContext.windowId = firstWindow->getDBInstanceID();
    createInfo.rendererContext.cameraId = firstCamera->getDBInstanceID();
    createInfo.graphicsRuntime = graphicsRuntime.profile();
    auto session = backendFactory(createInfo, documentReadView, {});
    if (session) {
        return fail(14, "VTK factory accepted Session creation without a graphics context");
    }

    DBInstanceID observedOldWindow = INVALID_DB_ID;
    DBInstanceID observedNewWindow = INVALID_DB_ID;
    DocumentChange observedDocumentChange;
    const auto documentSubscription = documentReadView->subscribe(
        [&](const DocumentChange& change) {
            if (change.id == secondWindow->getDBInstanceID()) {
                observedDocumentChange = change;
            }
        });
    const auto listenerId = document->addActiveWindowListener(
        [&](const DBInstanceID& oldId, const DBInstanceID& newId) {
            observedOldWindow = oldId;
            observedNewWindow = newId;
        });
    windowManager.setActiveWindow(secondWindow->getDBInstanceID());
    document->unregisterDBInstance(secondWindow->getDBInstanceID());
    if (document->getActiveWindowId() != firstWindow->getDBInstanceID() ||
        observedOldWindow != secondWindow->getDBInstanceID() ||
        observedNewWindow != firstWindow->getDBInstanceID() ||
        observedDocumentChange.id != secondWindow->getDBInstanceID() ||
        observedDocumentChange.changeType != ChangeType::OBJECT_DELETED) {
        return fail(7, "Removing the active WindowDB did not select and notify a replacement");
    }
    documentReadView->unsubscribe(documentSubscription);
    document->removeActiveWindowListener(listenerId);

    constexpr std::uint32_t filteredTypeValue = 0x00fff001u;
    const trans::TypeID filteredType(filteredTypeValue);
    auto& factory = VtkDBSyncFactory::getInstance();
    if (!factory.registerDBSync(
        filteredType,
        [] { return std::shared_ptr<IDBSync>{}; },
        GeoPlatform::Rendering::RendererRoleSets::PrepareAndPreview,
        [](const GeoPlatform::Rendering::RendererInstanceContext& context,
           const std::shared_ptr<const AutoRegisterDB>& instance) {
            return instance && instance->getDBInstanceID() == context.cameraId;
        })) {
        return fail(17, "Initial DBSync registration was rejected");
    }
    if (factory.registerDBSync(
            filteredType,
            [] { return std::shared_ptr<IDBSync>{}; },
            GeoPlatform::Rendering::RendererRoleSets::Realistic)) {
        return fail(18, "Duplicate DBSync registration was accepted");
    }

    GeoPlatform::Rendering::RendererInstanceContext prepareContext;
    prepareContext.role = GeoPlatform::Rendering::RendererRole::Prepare;
    prepareContext.windowId = firstWindow->getDBInstanceID();
    prepareContext.cameraId = firstCamera->getDBInstanceID();
    if (!factory.acceptsDBInstance(filteredType, prepareContext, firstCamera) ||
        factory.acceptsDBInstance(filteredType, prepareContext, secondCamera)) {
        return fail(8, "Registration-level instance projection predicate is incorrect");
    }

    constexpr std::uint32_t prepareOnlyTypeValue = 0x00fff002u;
    const trans::TypeID prepareOnlyType(prepareOnlyTypeValue);
    if (!factory.registerDBSync(
        prepareOnlyType,
        [] { return std::shared_ptr<IDBSync>{}; },
        GeoPlatform::Rendering::RendererRoleSets::Prepare)) {
        return fail(19, "Prepare-only DBSync registration was rejected");
    }
    if (!factory.hasDBSync(
            prepareOnlyType, GeoPlatform::Rendering::RendererRole::Prepare) ||
        factory.hasDBSync(
            prepareOnlyType, GeoPlatform::Rendering::RendererRole::Preview) ||
        !factory.hasDBSync(
            prepareOnlyType, GeoPlatform::Rendering::RendererRole::Compatibility)) {
        return fail(9, "Renderer role mask filtering is incorrect");
    }

    {
        TransientUpdateGuard transientUpdate;
        document->unregisterDBInstance(firstWindow->getDBInstanceID());
        document->unregisterDBInstance(firstCamera->getDBInstanceID());
        document->unregisterDBInstance(secondCamera->getDBInstanceID());
    }
    return 0;
}
