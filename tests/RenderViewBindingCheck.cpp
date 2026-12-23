#include "RenderViewBindingService.hpp"
#include "CoreRegistration.hpp"
#include "TestModelGraphFixture.hpp"

#include <AppRenderingRegistration.hpp>
#include <CameraDB.hpp>
#include <DBRelationsRegistration.hpp>
#include <DocumentManager.hpp>
#include <PickService.hpp>
#include <RenderView.hpp>
#include <RenderingBootstrap.hpp>
#include <WindowDB.hpp>

#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QtQml/QQmlExtensionPlugin>
#include <QtTest/QTest>

#include <iostream>
#include <memory>
#include <vector>

Q_IMPORT_QML_PLUGIN(RenderPlugin)

using GPlatform::Rendering::RenderView;
using GPlatform::Rendering::RenderViewState;

namespace {

constexpr auto viewport = R"qml(
import QtQuick
import GPlatform 1.0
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

bool renderHit(const GPlatform::Rendering::RenderPickResult& result,
               const TestModelGraphFixture& fixture, bool surface) {
    using GPlatform::Rendering::PickStatus;
    return result.status == PickStatus::Hit &&
        result.payload.objectId == fixture.instance->getDBInstanceID() &&
        (!surface || (result.payload.partId == fixture.part->getDBInstanceID() &&
                     result.payload.worldPosition.has_value()));
}

DBInstanceID windowId(const QQuickWindow& window) {
    QObject* item = window.property("viewport").value<QObject*>();
    return item ? DBInstanceID(item->property("viewId").toULongLong()) : INVALID_DB_ID;
}

} // namespace

int main(int argc, char** argv) {
#ifdef Q_OS_MACOS
    qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
#endif
    QStandardPaths::setTestModeEnabled(true);
    GPlatform::Rendering::configureGraphicsBeforeApplication();
    QGuiApplication app(argc, argv);
    GPlatform::Rendering::configureGraphicsAfterApplication();
    const auto role = app.arguments().contains("--filament")
        ? GPlatform::Rendering::RendererRole::Realistic : GPlatform::Rendering::RendererRole::Prepare;

    GPlatform::Rendering::registerAppRendering();
    GPlatform::Rendering::configureRenderPickEligibility(GPlatform::Rendering::appPickEligibility());
    GPlatform::DBRelations::registerModule();
    auto* document = DocumentManager::instance();
    auto picks = std::make_shared<PickService>();
    std::vector<PickSnapshot> completions;
    QObject::connect(picks.get(), &PickService::pickCompleted, &app, [&](const auto& result) {
        completions.push_back(result);
    });
    std::vector<QPointer<RenderView>> views;
    bool idBeforeBinding = true;
    QObject::connect(&GPlatform::Rendering::renderViewEvents(),
        &GPlatform::Rendering::RenderViewEvents::viewCreated, &app,
        [&](RenderView* view) {
            idBeforeBinding &= view->state().id != 0 &&
                view->state().phase == RenderViewState::Phase::Open &&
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
    GPlatform::Core::registerModule();
    auto& bindings = *RenderViewBindingService::getInstance();
    picks->setRenderViewLookup([&](DBInstanceID id) { return bindings.renderViewIdForWindow(id); });
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(viewport, QUrl("qrc:/RenderViewBindingCheck.qml"));
    auto window = createWindow(component, static_cast<int>(role));
    if (!window || views.size() != 1 || !idBeforeBinding || !activeHasCamera) return 1;
    if (window->property("bindings").value<QObject*>() != &bindings ||
        bindings.parent() != &app || QQmlEngine::objectOwnership(&bindings) != QQmlEngine::CppOwnership) {
        std::cerr << "GPlatform.RenderViewBindings does not resolve to the App-owned service\n";
        return 1;
    }
    const auto firstId = windowId(*window);
    const auto firstDb = document->getDB<WindowDB>(firstId);
    if (!firstDb || !firstDb->getCamera() || views.front()->state().hasPresentedFrame) return 2;
    const auto firstCamera = firstDb->getCamera();
    const auto firstSdkId = views.front()->state().id;

    auto second = createWindow(component, static_cast<int>(role));
    if (!second || views.size() != 2 || views.back()->state().id == firstSdkId) return 3;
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
    using namespace GPlatform::Rendering;
    // Finish initial context and shader work in the first window before
    // starting the second. Both windows remain live for the routed picks.
    second->show();
    if (!QTest::qWaitFor([&] { return views.back()->state().hasPresentedFrame; }, 10000)) return 15;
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
        GPlatform::Rendering::PickDetail::Object);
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
            GPlatform::Rendering::PickDetail::Object)) return 8;

    window = std::make_unique<QQuickWindow>();
    window->setFlag(Qt::WindowDoesNotAcceptFocus);
    window->resize(412, 286);
    item->setParent(window->contentItem());
    item->setParentItem(window->contentItem());
    views.front()->setRenderActive(true);
    window->show();
    if (!QTest::qWaitFor([&] { return views.front()->state().hasPresentedFrame; }, 10000) ||
        views.front()->state().id != firstSdkId || item->property("viewId").toULongLong() != firstId.getValue() ||
        firstDb->getCamera() != firstCamera) return 9;

    const auto newPick = picks->requestForView(firstId, QPoint(100, 100), PickChannel::Hover,
        GPlatform::Rendering::PickDetail::Object);
    if (!newPick || !QTest::qWaitFor([&] { return completions.size() == 1; }, 5000) ||
        completions.front().requestId != newPick || completions.front().viewId != firstId ||
        completions.front().viewGeneration == native.front().attachmentGeneration ||
        !sdkPicks.viewport(secondSdkId)) return 9;
    if (!picks->requestForView(firstId, QPoint(120, 100), PickChannel::Hover,
            GPlatform::Rendering::PickDetail::Object)) return 9;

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
        picks->latestForView(firstId, PickChannel::Hover, GPlatform::Rendering::PickDetail::Object)) {
        std::cerr << "Close recorded source=" << closingHadSource << ", completed=" << closed
                  << ", picks=" << completions.size() << '\n';
        return 10;
    }

    second.reset();
    if (!bindings.finishClosingViews() || document->getDB<WindowDB>(secondId) ||
        document->getDB<CameraDB>(secondCameraId)) return 11;

    auto reopened = createWindow(component, static_cast<int>(role));
    if (!reopened || windowId(*reopened) == firstId || views.back()->state().id == firstSdkId) return 12;
    reopened.reset();
    document->removeActiveWindowListener(activeListener);
    std::cout << "GPlatform.RenderViewBindings resolved to the App-owned C++ service and copied the cold camera through QML. "
                 "RenderView presented native frames, resized and rebuilt its scene graph. "
                 "The current native pick settled, both retired requests stayed unpublished, and both views closed.\n";
    return bindings.finishClosingViews() ? 0 : 13;
}
