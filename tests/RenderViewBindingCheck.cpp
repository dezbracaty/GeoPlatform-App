#include "RenderViewBindingService.hpp"
#include "CoreRegistration.hpp"
#include "TestModelGraphFixture.hpp"

#include <AppRenderingRegistration.hpp>
#include <AppDBTypes.hpp>
#include <CameraDB.hpp>
#include <DBRelationsRegistration.hpp>
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <FPSMonitor.hpp>
#include <PickService.hpp>
#include <RendererBackendCatalog.hpp>
#include <RenderView.hpp>
#include <RenderingBootstrap.hpp>
#include <Transaction.hpp>
#include <WindowDB.hpp>

#include <QGuiApplication>
#include <QElapsedTimer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtQml/QQmlExtensionPlugin>
#include <QtTest/QTest>

#include <iostream>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <vector>

Q_IMPORT_QML_PLUGIN(RenderPlugin)

using GeoPlatform::Rendering::RenderView;
using GeoPlatform::Rendering::RenderViewState;

namespace {

constexpr auto viewport = R"qml(
import QtQuick
import GeoPlatform 1.0
import Render 1.0
Window {
    id: root
    width: 360; height: 240
    property alias viewport: renderer
    readonly property QtObject bindings: RenderViewBindings
    property int role: ThreadRendererQmlItem.Prepare
    function copyCameraFrom(source) {
        return RenderViewBindings.copyCameraState(renderer.renderView, source.renderView)
    }
    ThreadRendererQmlItem {
        id: renderer
        objectName: "binding-check"
        anchors.fill: parent
        rendererRole: root.role
        renderActive: parent ? parent.visible : false
    }
}
)qml";

std::unique_ptr<QQuickWindow> createWindow(QQmlComponent& component, int role) {
    std::unique_ptr<QObject> result(component.createWithInitialProperties({{"role", role}}));
    if (auto* window = qobject_cast<QQuickWindow*>(result.get())) {
        window->setFlag(Qt::WindowDoesNotAcceptFocus);
        result.release();
        return std::unique_ptr<QQuickWindow>(window);
    }
    std::cerr << component.errorString().toStdString();
    return {};
}

void pointCamera(WindowDB& window, float x) {
    const auto camera = window.getCamera();
    camera->setOrbitMode(false);
    camera->setPosition({x, 0, 80});
    camera->setTarget({x, 0, 0});
    camera->setUpVector({0, 1, 0});
    camera->setFieldOfView(35);
    window.updateActiveCamera();
}

bool renderHit(const GeoPlatform::Rendering::RenderPickResult& result,
               const TestModelGraphFixture& fixture, bool surface) {
    using GeoPlatform::Rendering::PickStatus;
    return result.status == PickStatus::Hit &&
        result.payload.objectId == fixture.instance->getDBInstanceID() &&
        (!surface || (result.payload.partId == fixture.part->getDBInstanceID() &&
                     result.payload.worldPosition.has_value()));
}

DBInstanceID windowId(const QQuickWindow& window) {
    QObject* item = window.property("viewport").value<QObject*>();
    return item ? DBInstanceID(item->property("viewId").toULongLong()) : INVALID_DB_ID;
}

bool hasBackend(const QQuickWindow& window, const RenderView& view, const QString& expected) {
    auto* item = window.property("viewport").value<QObject*>();
    return item && view.state().backendId == expected &&
        item->property("resolvedBackendId").toString() == expected;
}

class ExplicitBackendFactory final : public GeoPlatform::Rendering::IRendererBackendFactory {
public:
    explicit ExplicitBackendFactory(
        GeoPlatform::Rendering::ViewportFactory delegate)
        : m_delegate(std::move(delegate)) {}

    GeoPlatform::Rendering::RendererBackendDescriptor descriptor() const override {
        auto value = m_delegate.descriptor;
        value.backendId = QStringLiteral("explicit-vtk");
        return value;
    }

    std::shared_ptr<GeoPlatform::Rendering::IRendererSession> createSession(
        const GeoPlatform::Rendering::RendererSessionCreateInfo& info) const override {
        auto session = m_delegate.createSession(info);
        if (session) m_created.store(true);
        return session;
    }

    bool created() const { return m_created.load(); }

private:
    GeoPlatform::Rendering::ViewportFactory m_delegate;
    mutable std::atomic_bool m_created{false};
};

int checkExplicitBackend(QGuiApplication& app, QString backendId = {}) {
    using namespace GeoPlatform::Rendering;
    auto& catalog = RendererBackendCatalog::instance();
    std::shared_ptr<ExplicitBackendFactory> factory;
    const bool useVtk = backendId.isEmpty();
    if (!useVtk && (backendId == QStringLiteral("vtk") || !catalog.find(backendId))) {
        return 30;
    }

    auto* document = DocumentManager::instance();
    std::shared_ptr<WindowDB> windowDb;
    std::shared_ptr<CameraDB> camera;
    {
        TransientUpdateGuard transient;
        windowDb = WindowDB::createForQmlItem(QStringLiteral("explicit-backend"), QSize(192, 128));
        camera = trans::TransDB::create<CameraDB>();
        if (!windowDb || !camera ||
            !document->registerDBInstance(windowDb, AppDBTypes::WINDOW_DB).isValid() ||
            !windowDb->bindCameraId(camera->getDBInstanceID())) return 31;
        pointCamera(*windowDb, 0);
    }
    const RendererInstanceContext context{RendererRole::Prepare,
        windowDb->getDBInstanceID(), camera->getDBInstanceID()};
    const auto source = std::make_shared<DocumentManagerReadView>(*document);
    if (useVtk) {
        factory = std::make_shared<ExplicitBackendFactory>(
            makeAppViewportFactory(QStringLiteral("vtk"), source));
        backendId = factory->descriptor().backendId;
        if (!catalog.registerFactory(factory)) return 30;
    }
    QPointer<RenderView> view;
    bool bound = false;
    QObject::connect(&renderViewEvents(), &RenderViewEvents::viewCreated, &app,
        [&](RenderView* created) {
            view = created;
            auto selected = makeAppViewportFactory(backendId, source);
            selected.descriptor.backendId = QStringLiteral(" %1 ").arg(backendId.toUpper());
            bound = !view->bindSource(context, {}) && view->state().backendId.isEmpty() &&
                view->bindSource(context, selected) &&
                !view->bindSource(context, selected);
        });

    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"qml(
import QtQuick
import Render 1.0
Window {
    id: root
    width: 192; height: 128
    property int role: ThreadRendererQmlItem.Prepare
    property alias viewport: renderer
    ThreadRendererQmlItem {
        id: renderer
        anchors.fill: parent
        rendererRole: root.role
        renderActive: root.visible
    }
}
)qml", QUrl("qrc:/ExplicitBackendCheck.qml"));
    auto window = createWindow(component, static_cast<int>(RendererRole::Prepare));
    if (!window || !view || !bound ||
        !hasBackend(*window, *view, backendId)) return 32;
    window->show();
    if (!QTest::qWaitFor([&] { return view && view->state().hasPresentedFrame; }, 10000) ||
        (factory && !factory->created())) return 33;

    bool closed = false;
    QObject::connect(view, &RenderView::stateChanged, &app, [&] {
        closed = view && view->state().phase == RenderViewState::Phase::Closed;
    });
    view->close();
    window.reset();
    if (!QTest::qWaitFor([&] { return closed; }, 10000)) return 34;
    {
        TransientUpdateGuard transient;
        document->unregisterDBInstance(context.windowId);
        document->unregisterDBInstance(context.cameraId);
    }
    std::cout << "Prepare view presented a frame using backend " << backendId.toStdString() << ".\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
#ifdef Q_OS_MACOS
    qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
#endif
    if (!qEnvironmentVariableIsSet("GEOPLATFORM_BACKGROUND_RENDERING"))
        qputenv("GEOPLATFORM_BACKGROUND_RENDERING", "1");
    QStandardPaths::setTestModeEnabled(true);
    GeoPlatform::Rendering::configureGraphicsBeforeApplication();
    QGuiApplication app(argc, argv);
    const auto arguments = app.arguments();
    const bool isVtk = !arguments.contains("--filament");
    const bool checkOnDemandVtkAa = arguments.contains("--on-demand") && isVtk;
    QTemporaryDir renderPreferences;
    if (isVtk) {
        if (!renderPreferences.isValid()) return 39;
        qputenv("GEOPLATFORM_CONFIG_ROOT", renderPreferences.path().toUtf8());
    }
    GeoPlatform::Rendering::configureGraphicsAfterApplication();
    using namespace GeoPlatform::Rendering;
    const auto role = arguments.contains("--filament") ? RendererRole::Realistic : RendererRole::Prepare;

    const auto vtkAntialiasing = role == RendererRole::Prepare
        ? createAppVtkAntialiasingPreferences() : nullptr;
    if (!RendererBackendCatalog::instance().backendIds().isEmpty()) {
        std::cerr << "SDK graphics bootstrap populated the renderer catalog\n";
        return 35;
    }
    try {
        GeoPlatform::Rendering::registerAppRendering();
    } catch (const std::runtime_error& error) {
        std::cerr << error.what() << '\n';
        return 40;
    }
    if (!GeoPlatform::Rendering::registerAppRendererFactories().isEmpty()) return 40;
    GeoPlatform::DBRelations::registerModule();
    if (arguments.contains("--explicit-backend")) {
        const auto backendArg = arguments.indexOf("--explicit-backend") + 1;
        return checkExplicitBackend(app, arguments.value(backendArg));
    }
    auto* document = DocumentManager::instance();
    auto picks = std::make_shared<PickService>();
    std::vector<PickSnapshot> completions;
    QObject::connect(picks.get(), &PickService::pickCompleted, &app, [&](const auto& result) {
        completions.push_back(result);
    });
    std::vector<QPointer<RenderView>> views;
    bool idBeforeBinding = true;
    QObject::connect(&GeoPlatform::Rendering::renderViewEvents(),
        &GeoPlatform::Rendering::RenderViewEvents::viewCreated, &app,
        [&](RenderView* view) {
            idBeforeBinding &= view->state().id != 0 &&
                view->state().phase == RenderViewState::Phase::Open &&
                view->state().backendId.isEmpty() &&
                !view->bindSource({}, {});
            views.emplace_back(view);
        });
    bool activeHasCamera = true;
    const auto activeListener = document->addActiveWindowListener(
        [&](const auto&, const auto& id) {
            if (!id.isValid()) return;
            const auto window = document->getDB<WindowDB>(id);
            activeHasCamera &= window && window->getCamera();
        });
    GeoPlatform::Core::registerModule();
    auto& bindings = *RenderViewBindingService::getInstance();
    picks->setRenderViewLookup([&](DBInstanceID id) { return bindings.renderViewIdForWindow(id); });
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(viewport, QUrl("qrc:/RenderViewBindingCheck.qml"));
    auto window = createWindow(component, static_cast<int>(role));
    if (!window || views.size() != 1 || !idBeforeBinding || !activeHasCamera) return 1;
    const auto expectedBackend = role == GeoPlatform::Rendering::RendererRole::Realistic
        ? QStringLiteral("filament") : QStringLiteral("vtk");
    if (!hasBackend(*window, *views.front(), expectedBackend)) return 24;
    if (window->property("bindings").value<QObject*>() != &bindings ||
        bindings.parent() != &app || QQmlEngine::objectOwnership(&bindings) != QQmlEngine::CppOwnership) {
        std::cerr << "GeoPlatform.RenderViewBindings does not resolve to the App-owned service\n";
        return 1;
    }
    const auto firstId = windowId(*window);
    const auto firstDb = document->getDB<WindowDB>(firstId);
    if (!firstDb || !firstDb->getCamera() || views.front()->state().hasPresentedFrame) return 2;
    const auto firstCamera = firstDb->getCamera();
    const auto firstSdkId = views.front()->state().id;

    auto second = createWindow(component, static_cast<int>(role));
    if (!second || views.size() != 2 || views.back()->state().id == firstSdkId) return 3;
    if (!hasBackend(*second, *views.back(), expectedBackend)) return 24;
    const auto secondId = windowId(*second);
    const auto secondDb = document->getDB<WindowDB>(secondId);
    if (!secondDb || !secondDb->getCamera() || secondDb->getCameraId() == firstDb->getCameraId()) return 4;
    firstCamera->setFieldOfView(37.0f);
    QVariant copied;
    if (!QMetaObject::invokeMethod(second.get(), "copyCameraFrom", Q_RETURN_ARG(QVariant, copied),
                                   Q_ARG(QVariant, window->property("viewport"))) || !copied.toBool() ||
        secondDb->getCamera()->getFieldOfView() != 37.0f || views.back()->state().hasPresentedFrame) return 5;

    auto left = createTestBoxModel({0, 0, 4}, {14, 14, 4});
    auto right = createTestBoxModel({70, 0, 4}, {14, 14, 4});
    if (!left || !right) return 14;
    pointCamera(*firstDb, 0);
    pointCamera(*secondDb, 70);
    window->show();
    if (!QTest::qWaitFor([&] { return views.front()->state().hasPresentedFrame; }, 10000)) {
        std::cerr << "Quick window did not present its first native frame\n";
        return 6;
    }
    // Finish initial context and shader work in the first window before
    // starting the second. Both windows remain live for the routed picks.
    second->show();
    if (!QTest::qWaitFor([&] { return views.back()->state().hasPresentedFrame; }, 10000)) return 15;
    if (app.arguments().contains("--on-demand")) {
        views.front()->setFramePolicy({FrameMode::OnDemand, {}});
        views.back()->setFramePolicy({FrameMode::OnDemand, {}});
        auto* monitor = window->property("viewport").value<QObject*>()->findChild<FPSMonitor*>();
        if (!monitor) return 26;
        QTest::qWait(500);
        const auto idleFrames = monitor->totalFrames();
        QTest::qWait(500);
        if (monitor->totalFrames() != idleFrames) return 26;
        firstCamera->setFieldOfView(36.0f);
        if (!QTest::qWaitFor([&] { return monitor->totalFrames() > idleFrames; }, 5000)) return 27;

        if (checkOnDemandVtkAa) {
            QQmlComponent settingsComponent(&engine);
            settingsComponent.setData("import GeoPlatform 1.0\nVtkAntialiasingController {}",
                                      QUrl("qrc:/AntialiasingOnDemandCheck.qml"));
            const std::unique_ptr<QObject> settings(settingsComponent.create());
            if (!settings) {
                std::cerr << settingsComponent.errorString().toStdString();
                return 39;
            }
            QTest::qWait(500);
            const auto beforeAaChange = monitor->totalFrames();
            if (!settings->setProperty("antialiasing", false) ||
                !QTest::qWaitFor([&] { return monitor->totalFrames() > beforeAaChange; }, 5000)) {
                std::cerr << "Changing AA did not wake the idle VTK view\n";
                return 37;
            }
            QTest::qWait(500);
            const auto afterAaChange = monitor->totalFrames();
            QTest::qWait(500);
            if (monitor->totalFrames() != afterAaChange) return 38;
            std::cout << "VTK AA setting woke the OnDemand view and returned to idle.\n";
        }
    }
    if (app.arguments().contains("--frame-rate")) {
        auto* firstMonitor = window->property("viewport").value<QObject*>()->findChild<FPSMonitor*>();
        auto* secondMonitor = second->property("viewport").value<QObject*>()->findChild<FPSMonitor*>();
        if (!firstMonitor || !secondMonitor) return 25;
        QTest::qWait(2000);
        for (int sample = 0; sample < 3; ++sample) {
            const auto firstStart = firstMonitor->totalFrames();
            const auto secondStart = secondMonitor->totalFrames();
            QElapsedTimer elapsed;
            elapsed.start();
            QTest::qWait(5000);
            const double seconds = elapsed.nsecsElapsed() / 1e9;
            std::cout << "FrameRate backend=" << expectedBackend.toStdString()
                      << " size=" << views.front()->state().physicalSize.width() << 'x'
                      << views.front()->state().physicalSize.height()
                      << " sample=" << sample + 1
                      << " first=" << (firstMonitor->totalFrames() - firstStart) / seconds
                      << " second=" << (secondMonitor->totalFrames() - secondStart) / seconds
                      << std::endl;
        }
    }
    auto& sdkPicks = renderPickService();
    std::vector<RenderPickSnapshot> native;
    QObject::connect(&sdkPicks, &RenderPickService::pickCompleted, &app, [&](const auto& snapshot) {
        native.push_back(snapshot);
    });
    const auto secondSdkId = views.back()->state().id;
    const QPoint center(180, 120);
    const auto firstFeatures = sdkPicks.viewport(firstSdkId);
    if (!firstFeatures || !(firstFeatures->features & pickFeature(PickFeature::Surface)) ||
        bool(firstFeatures->features & pickFeature(PickFeature::SubTarget)) != (role == RendererRole::Prepare))
        return 16;

    const auto leftObject = picks->requestForView(firstId, center, PickChannel::Click, PickDetail::Object);
    const auto rightSurface = sdkPicks.request(secondSdkId, center, 0, PickDetail::Surface);
    const auto rightObject = picks->requestForView(secondId, center, PickChannel::Click, PickDetail::Object);
    const auto leftSurface = sdkPicks.request(firstSdkId, center, 3, PickDetail::Surface);
    if (!leftObject || !rightSurface || !rightObject || !leftSurface ||
        !QTest::qWaitFor([&] { return native.size() == 4 && completions.size() == 4; }, 5000))
        return 17;
    const auto seeHit = [&](RenderViewId id, std::uint64_t request, DBInstanceID dbId,
                            const TestModelGraphFixture& fixture, bool surface) {
        const auto entry = std::find_if(native.begin(), native.end(), [&](const auto& observed) {
            return observed.viewId == id && observed.result.requestId == request;
        });
        if (entry == native.end() || entry->result.windowId != dbId) return false;
        std::cout << "SDK view=" << id << " DB view=" << dbId.getValue()
                  << " request=" << request << " status=" << static_cast<int>(entry->result.status)
                  << " object=" << entry->result.payload.objectId.getValue()
                  << " part=" << entry->result.payload.partId.value_or(INVALID_DB_ID).getValue() << '\n';
        return renderHit(entry->result, fixture, surface);
    };
    if (!seeHit(firstSdkId, leftObject, firstId, left, false) ||
        !seeHit(firstSdkId, leftSurface, firstId, left, true) ||
        !seeHit(secondSdkId, rightObject, secondId, right, false) ||
        !seeHit(secondSdkId, rightSurface, secondId, right, true)) return 18;

    const auto cpu = picks->pickCpuForView(firstId, center, PickDetail::Surface);
    if (!renderHit(cpu, left, true)) return 19;
    left.instance->setPickable(false);
    if (picks->pickCpuForView(firstId, center, PickDetail::Surface).status != PickStatus::Miss)
        return 19;
    left.instance->setPickable(true);
    const std::vector<DBInstanceID> wrongCandidate{right.instance->getDBInstanceID()};
    if (picks->pickCpuForView(firstId, center, PickDetail::Surface, &wrongCandidate).status != PickStatus::Miss ||
        !renderHit(picks->pickCpuForView(firstId, center, PickDetail::Surface), left, true)) return 19;
    std::cout << "App CPU picked the current model and part, rejected Pickable=false and the wrong candidate.\n";

    const auto firstSize = views.front()->state().physicalSize;
    if (!picks->latestForView(firstId, PickChannel::Click, PickDetail::Object)) return 20;
    window->resize(412, 286);
    if (!QTest::qWaitFor([&] {
        const auto state = views.front()->state();
        return state.logicalGeometry.size() == QSizeF(412, 286) &&
            state.physicalSize == QSize(412, 286) * state.devicePixelRatio &&
            firstDb->getViewportSize().x == 412.0f && state.physicalSize != firstSize;
    })) return 7;
    if (picks->latestForView(firstId, PickChannel::Click, PickDetail::Object) ||
        !picks->latestForView(secondId, PickChannel::Click, PickDetail::Object)) return 20;

    // Grab the composed Qt output at the new size and confirm the box is drawn.
    const auto physicalSize = views.front()->state().physicalSize;
    if (!QTest::qWaitFor([&] {
        const auto image = window->grabWindow();
        return image.size() == physicalSize &&
            image.pixelColor(image.width() / 2, image.height() / 2) !=
            image.pixelColor(image.width() / 6, image.height() / 6);
    }, 5000)) return 21;
    const auto resized = picks->requestForView(firstId, {206, 143}, PickChannel::Click, PickDetail::Surface);
    if (!resized || !QTest::qWaitFor([&] { return native.size() == 5; }) ||
        !seeHit(firstSdkId, resized, firstId, left, true)) return 22;
    std::cout << "Qt output resized to " << physicalSize.width() << "x" << physicalSize.height()
              << " DPR=" << views.front()->state().devicePixelRatio << " before native Surface hit.\n";
    if (role == RendererRole::Realistic) {
        if (firstFeatures->features & pickFeature(PickFeature::Primitive)) return 23;
        const auto unsupported = sdkPicks.request(firstSdkId, {206, 143}, 2, PickDetail::Primitive);
        if (!unsupported || native.size() != 5 ||
            !QTest::qWaitFor([&] { return native.size() == 6; }) ||
            native.back().result.requestId != unsupported ||
            native.back().result.status != PickStatus::Unsupported) return 23;
    }
    completions.clear();

    // Move the same logical item across an actual Qt scene-graph teardown.
    QPointer item = qobject_cast<QQuickItem*>(window->property("viewport").value<QObject*>());
    if (!item) return 8;
    bool invalidated = false;
    QObject::connect(window.get(), &QQuickWindow::sceneGraphInvalidated, &app, [&] { invalidated = true; });
    const auto pick = picks->requestForView(firstId, QPoint(100, 100), PickChannel::Hover,
        GeoPlatform::Rendering::PickDetail::Object);
    if (!pick) return 8;
    item->setParentItem(nullptr);
    item->setParent(nullptr);
    window.reset();
    if (!item || !QTest::qWaitFor([&] { return invalidated && !views.front()->state().hasPresentedFrame; }, 3000)) {
        std::cerr << "Scene graph invalidated=" << invalidated
                  << ", presented=" << views.front()->state().hasPresentedFrame << '\n';
        return 8;
    }
    if (!completions.empty() || picks->latestForView(firstId, PickChannel::Hover,
            GeoPlatform::Rendering::PickDetail::Object)) return 8;

    window = std::make_unique<QQuickWindow>();
    window->setFlag(Qt::WindowDoesNotAcceptFocus);
    window->resize(412, 286);
    item->setParent(window->contentItem());
    item->setParentItem(window->contentItem());
    views.front()->setRenderActive(true);
    window->show();
    if (!QTest::qWaitFor([&] { return views.front()->state().hasPresentedFrame; }, 10000) ||
        views.front()->state().id != firstSdkId || item->property("viewId").toULongLong() != firstId.getValue() ||
        views.front()->state().backendId != expectedBackend ||
        item->property("resolvedBackendId").toString() != expectedBackend ||
        firstDb->getCamera() != firstCamera) return 9;

    const auto newPick = picks->requestForView(firstId, QPoint(100, 100), PickChannel::Hover,
        GeoPlatform::Rendering::PickDetail::Object);
    if (!newPick || !QTest::qWaitFor([&] { return completions.size() == 1; }, 5000) ||
        completions.front().requestId != newPick || completions.front().viewId != firstId ||
        completions.front().viewGeneration == native.front().attachmentGeneration ||
        !sdkPicks.viewport(secondSdkId)) return 9;
    if (!picks->requestForView(firstId, QPoint(120, 100), PickChannel::Hover,
            GeoPlatform::Rendering::PickDetail::Object)) return 9;

    const auto firstCameraId = firstDb->getCameraId();
    const auto secondCameraId = secondDb->getCameraId();
    bool closingHadSource = false;
    bool closed = false;
    QObject::connect(views.front(), &RenderView::stateChanged, &app, [&] {
        const auto phase = views.front()->state().phase;
        if (phase == RenderViewState::Phase::Closing)
            closingHadSource = document->getDB<WindowDB>(firstId) && document->getDB<CameraDB>(firstCameraId);
        if (phase == RenderViewState::Phase::Closed) closed = true;
    });
    views.front()->close();
    if (views.front()) views.front()->close();
    window.reset();
    if (item || !closingHadSource || !QTest::qWaitFor([&] { return closed; }, 10000) ||
        document->getDB<WindowDB>(firstId) || document->getDB<CameraDB>(firstCameraId) ||
        !document->getDB<WindowDB>(secondId) || completions.size() != 1 ||
        picks->latestForView(firstId, PickChannel::Hover, GeoPlatform::Rendering::PickDetail::Object)) {
        std::cerr << "Close recorded source=" << closingHadSource << ", completed=" << closed
                  << ", picks=" << completions.size() << '\n';
        return 10;
    }

    second.reset();
    if (!bindings.finishClosingViews() || document->getDB<WindowDB>(secondId) ||
        document->getDB<CameraDB>(secondCameraId)) return 11;

    auto reopened = createWindow(component, static_cast<int>(role));
    if (!reopened || windowId(*reopened) == firstId || views.back()->state().id == firstSdkId) return 12;
    if (!hasBackend(*reopened, *views.back(), expectedBackend)) return 24;
    reopened.reset();
    if (role == RendererRole::Prepare) {
        auto preview = createWindow(component, static_cast<int>(RendererRole::Preview));
        if (!preview || !hasBackend(*preview, *views.back(), QStringLiteral("vtk"))) return 24;
        preview->show();
        if (!QTest::qWaitFor([&] { return views.back()->state().hasPresentedFrame; }, 10000)) {
            std::cerr << "Preview view did not present its first VTK frame\n";
            return 36;
        }
        preview.reset();
    }
    document->removeActiveWindowListener(activeListener);
    std::cout << "GeoPlatform.RenderViewBindings resolved to the App-owned C++ service and copied the cold camera through QML. "
                 "RenderView presented native frames, resized and rebuilt its scene graph. "
                 "The current native pick settled, both retired requests stayed unpublished, and both views closed.\n";
    return bindings.finishClosingViews() ? 0 : 13;
}
