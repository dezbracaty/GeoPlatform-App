#include "RenderViewBindingService.hpp"
#include "CoreRegistration.hpp"

#include <CameraDB.hpp>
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
        result.release();
        return std::unique_ptr<QQuickWindow>(window);
    }
    std::cerr << component.errorString().toStdString();
    return {};
}

DBInstanceID windowId(const QQuickWindow& window) {
    QObject* item = window.property("viewport").value<QObject*>();
    return item ? DBInstanceID(item->property("viewId").toULongLong()) : INVALID_DB_ID;
}

} // namespace

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    GPlatform::Rendering::configureGraphicsBeforeApplication();
    QGuiApplication app(argc, argv);
    GPlatform::Rendering::configureGraphicsAfterApplication();
    const auto role = app.arguments().contains("--filament")
        ? GPlatform::Rendering::RendererRole::Realistic : GPlatform::Rendering::RendererRole::Prepare;

    auto* document = DocumentManager::instance();
    auto picks = std::make_shared<PickService>();
    GPlatform::Rendering::configureRenderViewLifecycleSink(picks);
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

    window->show();
    if (!QTest::qWaitFor([&] { return views.front()->state().hasPresentedFrame; }, 10000)) {
        std::cerr << "Quick window did not present its first native frame\n";
        return 6;
    }
    const auto firstSize = views.front()->state().physicalSize;
    window->resize(412, 286);
    if (!QTest::qWaitFor([&] {
        const auto state = views.front()->state();
        return state.logicalGeometry.size() == QSizeF(412, 286) &&
            state.physicalSize == QSize(412, 286) * state.devicePixelRatio &&
            firstDb->getViewportSize().x == 412.0f && state.physicalSize != firstSize;
    })) return 7;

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
        completions.front().requestId != newPick || completions.front().viewId != firstId) return 9;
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
    GPlatform::Rendering::configureRenderViewLifecycleSink({});
    std::cout << "GPlatform.RenderViewBindings resolved to the App-owned C++ service and copied the cold camera through QML. "
                 "RenderView presented native frames, resized and rebuilt its scene graph. "
                 "The current native pick settled, both retired requests stayed unpublished, and both views closed.\n";
    return bindings.finishClosingViews() ? 0 : 13;
}
