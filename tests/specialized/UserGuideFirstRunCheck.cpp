#include "ApplicationHelper.h"
#include "AppInfo.h"
#include "IsolatedSettingsFixture.hpp"
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QPointer>
#include <QQuickStyle>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QtQml/QQmlExtensionPlugin>
#include <iostream>
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
int assertions = 0;
void check(bool ok, const QString& message) {
    ++assertions;
    if (!ok) throw std::runtime_error(message.toStdString());
}
void write(const QString& path, const QString& content) {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), "Cannot write fixture " + path);
    file.write(content.toUtf8());
}
void copy(const QString& source, const QString& destination) {
    check(QFile::copy(QStringLiteral(APP_UI_QML_ROOT) + '/' + source, destination),
          "Cannot copy production " + source);
}
QVariant eval(QObject* object, const QString& code) {
    QQmlExpression expression(qmlContext(object), object, code);
    const auto result = expression.evaluate();
    check(!expression.hasError(), expression.error().toString());
    return result;
}
void waitFor(QObject* object, const QString& condition) {
    for (int i = 0; i < 150; ++i) {
        if (eval(object, condition).toBool()) return;
        QTest::qWait(20);
    }
    throw std::runtime_error(("Timed out: " + condition).toStdString());
}
void remainFalse(QObject* object, const QString& condition) {
    for (int i = 0; i < 20; ++i) {
        check(!eval(object, condition).toBool(), "Unexpected: " + condition);
        QTest::qWait(20);
    }
}
}

int main(int argc, char** argv) {
    IsolatedSettingsFixture settingsFixture;
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    settingsFixture.initialize("UserGuideFirstRunCheck");
    auto* settings = settingsFixture.reopen();
    qmlRegisterSingletonType<SettingsHelper>("GeoPlatform", 1, 0, "SettingsHelper",
        [](QQmlEngine*, QJSEngine*) -> QObject* { return SettingsHelper::getInstance(); });
    qmlRegisterSingletonType<AppInfo>("GeoPlatform", 1, 0, "AppInfo",
        [](QQmlEngine*, QJSEngine*) -> QObject* {
            auto* info = AppInfo::getInstance();
            QQmlEngine::setObjectOwnership(info, QQmlEngine::CppOwnership);
            return info;
        });
    const QString scenario = argc > 1 ? QString::fromLocal8Bit(argv[1]) : "fresh";
    try {
        QTemporaryDir fixture;
        check(fixture.isValid(), "Cannot create isolated fixture directory");
        const auto module = fixture.path() + "/GeoPlatform";
        QDir().mkpath(module + "/window");
        QDir().mkpath(module + "/components");
        QDir().mkpath(module + "/dialogs");
        QDir().mkpath(module + "/global");
        const auto tutorialCovers = fixture.path() + "/resources/tutorials/covers";
        check(QDir().mkpath(tutorialCovers), "Cannot create tutorial cover directory");
        copy("../resources/tutorials/covers/interface.jpg", tutorialCovers + "/interface.jpg");
        // Load the production routing, guide and tutorial popup components unchanged.
        copy("window/MainScreen.qml", module + "/window/MainScreen.qml");
        copy("components/UserGuide.qml", module + "/components/UserGuide.qml");
        copy("dialogs/TutorialCatalog.qml", module + "/dialogs/TutorialCatalog.qml");
        copy("components/AppPopup.qml", module + "/components/AppPopup.qml");
        copy("components/AppSurface.qml", module + "/components/AppSurface.qml");
        copy("components/PrintPopoverHeader.qml", module + "/components/PrintPopoverHeader.qml");
        copy("global/PrintWorkspaceStyle.qml", module + "/global/PrintWorkspaceStyle.qml");
        QString qmldir = "module GeoPlatform\n"
                         "MainScreen 1.0 window/MainScreen.qml\n"
                         "TutorialCatalog 1.0 dialogs/TutorialCatalog.qml\n"
                         "AppPopup 1.0 components/AppPopup.qml\n"
                         "AppSurface 1.0 components/AppSurface.qml\n"
                         "PrintPopoverHeader 1.0 components/PrintPopoverHeader.qml\n"
                         "singleton PrintWorkspaceStyle 1.0 global/PrintWorkspaceStyle.qml\n";
        const auto singleton = [&](const QString& name, const QString& body) {
            write(module + '/' + name + ".qml", "pragma Singleton\nimport QtQuick\nQtObject {\n" + body + "\n}\n");
            qmldir += "singleton " + name + " 1.0 " + name + ".qml\n";
        };
        singleton("Global", "property var mainScreen: null\nproperty int displayMode: 2\nproperty var starter: null");
        singleton("AIAccountBridge", "function refreshAccount() {}\nsignal accountCenterRequested(string section)");
        singleton("AIChatBridge", "property bool panelVisible: false\nproperty bool streaming: false\n"
            "function openPanel() { panelVisible = true }\nfunction closePanel() { panelVisible = false }\n"
            "function togglePanel() { panelVisible = !panelVisible }");
        singleton("TransactionDebugBridge", "property bool runtimeEnabled: false");
        singleton("MenuData", "signal menuActionDispatch(var item)");
        singleton("ActionManager", "function triggerAction(code) { return true }");
        singleton("FiberMaskBridge", "property bool active: false");
        singleton("CutToolBridge", "property bool active: false");
        singleton("CalibrationBridge", "signal changed()");
        singleton("StartupState", QString("property bool ready: %1\nproperty bool replayMode: false")
            .arg(scenario == "fresh" ? "false" : "true"));
        // The isolated guide fixture has no tutorial sessions or external process launcher.
        singleton("ExternalOpenService", "readonly property bool tutorialPlaybackInProgress: false\n"
            "function tutorialCatalog() { return [] }\nfunction tutorialAvailable() { return false }\n"
            "function launchTutorialScene(id) { return false }");
        write(module + "/components/CalibrationPanel.qml", "import QtQuick\nItem { property var printHost: null }\n");
        write(module + "/components/AIAssistantPanel.qml", R"(
import QtQuick
import GeoPlatform
Item {
    id: panel
    width: 240; height: 300
    property bool guideMode: false
    readonly property bool opened: AIChatBridge.panelVisible
    readonly property Item guidePanelItem: panel
    function guideSummary() { return { visible: opened, mode: guideMode } }
}
)");
        write(module + "/components/AIAssistantToggleButton.qml", "import QtQuick.Controls\nButton {}\n");
        write(module + "/dialogs/AccountCenterPopup.qml", "import QtQuick\nItem { function openSection(section) {} }\n");
        write(module + "/MenuBar.qml", "import QtQuick.Controls as C\nC.MenuBar { property string groupName }\n");
        qmldir += "MenuBar 1.0 MenuBar.qml\n";
        write(module + "/qmldir", qmldir);
        write(fixture.path() + "/Dashboard.qml", "import SmoothUI.Controls\nContentPage { objectName: 'dashboard'; title: 'Dashboard' }\n");
        write(fixture.path() + "/PrintHost.qml", R"(
import QtQuick
import QtQuick.Controls
import SmoothUI.Controls
ContentPage {
    id: host
    objectName: "printWorkspaceHost"
    title: "Print"
    property bool dockReady: true
    property string activePageName: "prepare"
    readonly property var activeWorkspaceContent: workspace
    readonly property Item guidePrintBar: viewport
    function rendererForPage(name) { return viewport }
    function ensureWorkspacePage(name) { return viewport }
    function guidePageReady(name) { return activePageName === name && viewport.hasPresentedFrame }
    function guideTab(name) { return viewport }
    function activatePage(name, environment, camera) { activePageName = name }
    Rectangle {
        id: viewport
        objectName: "test.renderer"
        anchors.fill: parent
        color: "steelblue"
        property bool renderActive: true
        property bool isFrameReady: true
        property bool hasPresentedFrame: false
    }
    Item {
        id: workspace
        anchors.fill: parent
        property bool renderActive: viewport.renderActive
        readonly property Item guideViewport: viewport
        property Item guideOverlay: Overlay.overlay
        readonly property var guideGroups: []
        readonly property Item guideLeftToolbar: viewport
        readonly property Item guideRightToolbar: viewport
        function guideState() { return {} }
        function guideSummary() { return {} }
        function restoreGuideState(state) {}
    }
}
)");
        write(fixture.path() + "/Fixture.qml", R"(
import QtQuick
import QtQuick.Controls
import GeoPlatform
ApplicationWindow {
    id: window
    width: 1100; height: 760; visible: true
    property alias screen: screen
    property alias invalidOverlay: invalidOverlay
    property var savedOverlay: null
    Item { id: invalidOverlay; width: 0; height: 200 }
    MainScreen {
        id: screen
        anchors.fill: parent
        pageRouter.routes: ({
            "/": Qt.resolvedUrl("Dashboard.qml").toString(),
            "/dock": { url: Qt.resolvedUrl("PrintHost.qml").toString(), singleton: true }
        })
    }
}
)");
        if (scenario == "handled") {
            settings->markPrintGuideHandled();
            settingsFixture.reopen(); // Reopen the actual isolated INI before QML loads.
        }
        if (scenario == "fresh") {
            settings->saveRememberLastPage(true);
            settings->saveLastPage("/");
        }
        if (scenario == "engine_teardown") {
            write(fixture.path() + "/RouterWindow.qml", R"(
import QtQuick
import SmoothUI.Controls
Fixture {
    id: window
    property string __route
    property var __windowRegister
    property int launchMode: 0
    signal init(var argument)
    signal newInit(var argument)
    Component.onCompleted: WindowRouter.addWindow(window)
}
)");
            write(fixture.path() + "/RouterStarter.qml", R"(
import QtQuick
import SmoothUI.Controls
Starter {
    property var hiddenWindow: null
    property var parentedWindow: null
    property Component windowFactory: Component { Window { visible: false } }
    Component.onCompleted: {
        WindowRouter.routes = { "/main": Qt.resolvedUrl("RouterWindow.qml").toString() }
        WindowRouter.go("/main")
        hiddenWindow = windowFactory.createObject(null)
        parentedWindow = windowFactory.createObject(null)
    }
}
)");
            QStringList engineWarnings;
            QPointer<QQuickWindow> routedWindow;
            QPointer<QQuickWindow> hiddenWindow;
            QPointer<QQuickWindow> parentedWindow;
            {
                QQmlEngine otherEngine;
                QQmlComponent foreignComponent(&otherEngine);
                foreignComponent.setData("import QtQuick\nWindow { visible: false }", QUrl());
                std::unique_ptr<QObject> foreignOwner(foreignComponent.create());
                check(bool(foreignOwner), foreignComponent.errorString());
                QQmlEngine::setObjectOwnership(foreignOwner.get(), QQmlEngine::JavaScriptOwnership);
                otherEngine.globalObject().setProperty("retainedWindow", otherEngine.newQObject(foreignOwner.get()));
                QPointer<QObject> foreignWindow(foreignOwner.get());
                QObject parentOwner;
                QQmlApplicationEngine engine;
                QObject::connect(&engine, &QQmlEngine::warnings, &app,
                    [&](const QList<QQmlError>& warnings) {
                        for (const auto& warning : warnings) engineWarnings.append(warning.toString());
                    });
                engine.addImportPath(QStringLiteral(SMOOTHUI_TEST_IMPORTS));
                engine.addImportPath(fixture.path());
                std::unique_ptr<QObject> cppWindow;
                QPointer<QQuickItem> deferredVisual = new QQuickItem;
                deferredVisual->QObject::setParent(&parentOwner);
                {
                    const auto cleanupWindows = qScopeGuard([&engine] {
                        ApplicationHelper::releaseQmlWindows(engine);
                    });
                    engine.load(QUrl::fromLocalFile(fixture.path() + "/RouterStarter.qml"));
                    check(engine.rootObjects().size() == 1, "Starter did not load");
                    auto* starter = engine.rootObjects().first();
                    check(!qobject_cast<QQuickWindow*>(starter), "Application root must be a non-window Starter");
                    routedWindow = qobject_cast<QQuickWindow*>(eval(starter, "WindowRouter.windows[0]").value<QObject*>());
                    hiddenWindow = qobject_cast<QQuickWindow*>(starter->property("hiddenWindow").value<QObject*>());
                    parentedWindow = qobject_cast<QQuickWindow*>(starter->property("parentedWindow").value<QObject*>());
                    check(routedWindow && hiddenWindow && parentedWindow, "Router or boundary windows missing");
                    // KDD Group destruction detaches its C++ owned visual and
                    // queues deletion while the routed window is being released.
                    QObject::connect(routedWindow, &QObject::destroyed, &parentOwner,
                        [&deferredVisual] {
                            if (!deferredVisual) return;
                            deferredVisual->QObject::setParent(nullptr);
                            deferredVisual->deleteLater();
                        });
                    check(qmlEngine(routedWindow) == &engine &&
                          QQmlEngine::objectOwnership(routedWindow) == QQmlEngine::JavaScriptOwnership &&
                          !routedWindow->QObject::parent(), "Router ownership does not match production");
                    check(!hiddenWindow->isVisible() && !hiddenWindow->QObject::parent(), "Hidden candidate is not orphaned");
                    parentedWindow->QObject::setParent(&parentOwner);
                    QQmlComponent cppComponent(&engine);
                    cppComponent.setData("import QtQuick\nWindow { visible: false }", QUrl());
                    cppWindow.reset(cppComponent.create());
                    check(cppWindow && qmlEngine(cppWindow.get()) == &engine &&
                          QQmlEngine::objectOwnership(cppWindow.get()) == QQmlEngine::CppOwnership,
                          "C++ ownership boundary missing");
                    auto* presentation = new QTimer(routedWindow);
                    presentation->setInterval(16);
                    QObject::connect(presentation, &QTimer::timeout, routedWindow, &QQuickWindow::update);
                    presentation->start();
                    routedWindow->requestActivate();
                    waitFor(routedWindow, "screen.currentPrintHost() !== null");
                    eval(routedWindow, "screen.currentPrintHost().rendererForPage('prepare').hasPresentedFrame = true");
                    auto* catalog = routedWindow->findChild<QObject*>("tutorialCatalog");
                    check(catalog != nullptr, "Unified guide missing from routed window");
                    waitFor(catalog, "opened");
                    check(!eval(routedWindow, "screen.userGuide.running").toBool(), "First run started the old tour");
                    QTest::keyClick(routedWindow, Qt::Key_Escape);
                    waitFor(catalog, "!visible");
                    check(settings->printGuideHandled(), "Actual Escape did not persist handled");
                    QTimer::singleShot(0, &app, &QCoreApplication::quit);
                    check(app.exec() == 0, "Application event loop did not exit normally");
                    // Startup uses an intentionally absent product logo. Only
                    // warnings emitted by window/engine teardown belong here.
                    engineWarnings.clear();
                }
                check(!routedWindow && !hiddenWindow, "Orphan QML windows survived cleanup");
                check(!deferredVisual, "Owner-queued visual DeferredDelete survived window cleanup");
                check(cppWindow && foreignWindow && parentedWindow, "Cleanup destroyed an externally owned window");
                cppWindow.reset();
                delete parentedWindow.data();
                foreignOwner.reset();
            } // Engine destroys its singleton cache only after the routed window.
            check(engineWarnings.isEmpty(), "QML teardown warnings: " + engineWarnings.join('\n'));
            std::cout << "UserGuideFirstRunCheck engine_teardown: " << assertions << " assertions passed\n";
            return 0;
        }
        const auto create = [&]() {
            auto engine = std::make_unique<QQmlEngine>();
            engine->addImportPath(QStringLiteral(SMOOTHUI_TEST_IMPORTS));
            engine->addImportPath(fixture.path());
            QQmlComponent component(engine.get(), QUrl::fromLocalFile(fixture.path() + "/Fixture.qml"));
            std::unique_ptr<QObject> object(component.create());
            check(bool(object), component.errorString());
            auto* window = qobject_cast<QQuickWindow*>(object.get());
            check(window != nullptr, "Fixture requires a real QQuickWindow");
            // The fixture renderer supplies the same continuous presentation
            // callbacks as the real renderer, including stable-geometry frames.
            auto* presentation = new QTimer(window);
            presentation->setInterval(16);
            QObject::connect(presentation, &QTimer::timeout, window, &QQuickWindow::update);
            presentation->start();
            window->requestActivate();
            QTest::qWait(80);
            return std::make_pair(std::move(engine), std::move(object));
        };
        auto instance = create();
        auto* object = instance.second.get();
        auto* window = qobject_cast<QQuickWindow*>(object);
        const auto current = QStringLiteral("screen.currentPrintHost()");
        if (scenario == "fresh") {
            check(eval(object, "screen.currentPrintHost() !== null && SettingsHelper.getLastPage() === '/'").toBool(),
                  "Startup did not prepare the scene while preserving the remembered page");
            eval(object, "StartupState.ready = true");
            remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
            check(eval(object, "screen.pageRouter && !screen.currentPrintHost()").toBool(), "Guide took over remembered dashboard");
            eval(object, "screen.pageRouter.go('/dock')");
        }
        waitFor(object, current + " !== null");
        remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
        check(eval(object, current + ".rendererForPage('prepare').isFrameReady").toBool(), "Frame-ready baseline missing");

        if (scenario == "fresh") {
            eval(object, current + ".activePageName = 'preview'; " + current + ".rendererForPage('prepare').hasPresentedFrame = true");
            remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
            eval(object, current + ".activePageName = 'prepare'; " + current + ".rendererForPage('prepare').renderActive = false");
            remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
            eval(object, current + ".rendererForPage('prepare').renderActive = true; savedOverlay = " + current + ".activeWorkspaceContent.guideOverlay; " + current + ".activeWorkspaceContent.guideOverlay = invalidOverlay");
            remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
            window->setVisible(false);
            eval(object, current + ".activeWorkspaceContent.guideOverlay = savedOverlay");
            remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
            window->setVisible(true);
            window->requestActivate();
        }

        if (scenario == "late_ready") {
            eval(object, "screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)");
            waitFor(object, "screen.userGuide.targetUnavailable");
            check(!settings->printGuideHandled(), "Unavailable target marked the guide handled");
            eval(object, current + ".rendererForPage('prepare').visible = false; " + current + ".rendererForPage('prepare').hasPresentedFrame = true");
            remainFalse(object, "!screen.userGuide.targetUnavailable");
            eval(object, current + ".rendererForPage('prepare').visible = true");
            waitFor(object, "screen.userGuide.recordedStep === 'viewport' && !screen.userGuide.targetUnavailable");
            // A cold workspace can present its first frame after the preparation
            // timeout. Recover the same step without replaying prepare or input.
            eval(object, current + ".rendererForPage('preview').hasPresentedFrame = false; screen.userGuide.go(3)");
            waitFor(object, "screen.userGuide.targetUnavailable && screen.userGuide.currentStep.id === 'tab.preview'");
            eval(object, current + ".rendererForPage('preview').hasPresentedFrame = true");
            waitFor(object, "screen.userGuide.recordedStep === 'tab.preview' && !screen.userGuide.targetUnavailable");
            check(eval(object, current + ".activePageName === 'preview' && !screen.userGuide.targetUnavailable").toBool(),
                  "Late frame changed the guide step or workspace");
            QTest::keyClick(window, Qt::Key_Escape);
            waitFor(object, "!screen.userGuide.running");
            check(eval(object, current + ".activePageName === 'prepare'").toBool(), "Closing recovered guide did not restore workspace");
            check(settings->printGuideHandled(), "Dismissing recovered guide did not persist handled");
            // A failed preparation must stay unavailable, even when ready()
            // succeeds. Only the timeout path may resume its readiness check.
            eval(object, "screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)");
            waitFor(object, "screen.userGuide.recordedStep === 'viewport'");
            eval(object, "screen.userGuide.currentStep.prepare = function() { throw new Error('fixture prepare failed') }; screen.userGuide.go(0)");
            waitFor(object, "screen.userGuide.targetUnavailable");
            remainFalse(object, "screen.userGuide.recordedStep === 'viewport' || !screen.userGuide.targetUnavailable");
            QTest::keyClick(window, Qt::Key_Escape);
            waitFor(object, "!screen.userGuide.running");
            // A late notification must not reopen a guide dismissed while unavailable.
            eval(object, current + ".rendererForPage('prepare').hasPresentedFrame = false; screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)");
            waitFor(object, "screen.userGuide.targetUnavailable");
            QTest::keyClick(window, Qt::Key_Escape);
            waitFor(object, "!screen.userGuide.running");
            eval(object, current + ".rendererForPage('prepare').hasPresentedFrame = true");
            remainFalse(object, "screen.userGuide.running");
            // Continue remains available after timeout; a late frame belongs
            // to the new current step and must not restore the previous one.
            eval(object, current + ".rendererForPage('prepare').hasPresentedFrame = false; screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)");
            waitFor(object, "screen.userGuide.targetUnavailable");
            QTest::keyClick(window, Qt::Key_Return);
            waitFor(object, "screen.userGuide.recordedStep === 'navigation.overview'");
            eval(object, current + ".rendererForPage('prepare').hasPresentedFrame = true");
            remainFalse(object, "screen.userGuide.currentStep.id !== 'navigation.overview'");
            QTest::keyClick(window, Qt::Key_Escape);
            waitFor(object, "!screen.userGuide.running");
        } else if (scenario == "failed") {
            eval(object, "screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)");
            waitFor(object, "screen.userGuide.targetUnavailable");
            QTest::keyClick(window, Qt::Key_Escape);
            waitFor(object, "!screen.userGuide.running");
            check(!settings->printGuideHandled(), "Closing before a valid displayed step marked handled");
            eval(object, "screen.currentPrintHost().activeWorkspaceContent.guideOverlay = null");
            check(!eval(object, "screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)").toBool(), "Invalid overlay opened a guide");
            check(!eval(object, "screen.userGuide.running").toBool() && !settings->printGuideHandled(), "Failed open marked handled");
        } else {
            eval(object, current + ".rendererForPage('prepare').hasPresentedFrame = true");
            auto* catalog = object->findChild<QObject*>("tutorialCatalog");
            check(catalog != nullptr, "Unified guide missing");
            if (scenario == "handled") {
                remainFalse(object, "screen.userGuide.running || SettingsHelper.printGuideAutoAttempted");
                check(!catalog->property("visible").toBool(), "Handled first-run guide opened");
                eval(object, "screen.handleMenuAction({actionCode: 'ui.guide.start'})");
            }
            waitFor(catalog, "opened");
            check(!eval(object, "screen.userGuide.running").toBool(), "First run started the old tour");
            check(settings->printGuideHandled() == (scenario == "handled"), "Opening a guide marked handled");
            if (scenario == "handled") {
                auto* info = AppInfo::getInstance();
                const auto locale = info->locale();
                const auto restoreLocale = qScopeGuard([info, locale] { info->setLocale(locale); });
                info->setLocale(QStringLiteral("en_US"));
                check(!catalog->property("chinese").toBool(), "Open catalog did not switch to English");
                info->setLocale(QStringLiteral("zh_CN"));
                check(catalog->property("chinese").toBool(), "Open catalog did not switch to Chinese");
            }
            if (scenario == "reload") {
                window->setVisible(false);
                waitFor(catalog, "!visible");
                check(!settings->printGuideHandled() && settings->printGuideAutoAttempted(), "Window interruption changed handled or forgot attempt");
                instance.second.reset();
                instance.first.reset();
                instance = create();
                object = instance.second.get();
                window = qobject_cast<QQuickWindow*>(object);
                waitFor(object, current + " !== null");
                eval(object, current + ".rendererForPage('prepare').hasPresentedFrame = true");
                remainFalse(object, "screen.userGuide.running");
                catalog = object->findChild<QObject*>("tutorialCatalog");
                check(catalog && !catalog->property("visible").toBool(), "Automatic guide reopened after interruption");
                eval(object, "screen.handleMenuAction({actionCode: 'ui.guide.start'})");
                waitFor(catalog, "opened");
                check(!settings->printGuideHandled(), "Manual rewatch after interruption marked handled before finish");
                QTest::keyClick(window, Qt::Key_Escape);
                waitFor(catalog, "!visible");
                check(settings->printGuideHandled(), "Closing the reopened guide did not persist handled");
            } else {
                QTest::keyClick(window, Qt::Key_Escape);
                waitFor(catalog, "!visible");
                check(settings->printGuideHandled(), "Explicit guide dismissal did not persist handled");
                eval(object, "screen.startUserGuide(screen.currentPrintHost().activeWorkspaceContent)");
                waitFor(object, "screen.userGuide.recordedStep === 'viewport'");
                eval(object, "screen.userGuide.go(screen.userGuide.makeSteps().length - 1)");
                waitFor(object, "screen.userGuide.recordedStep === 'ai.panel'");
                QTest::keyClick(window, Qt::Key_Return);
                waitFor(object, "!screen.userGuide.running");
                check(settings->printGuideHandled(), "Manual rewatch could not complete");
            }
        }
        std::cout << "UserGuideFirstRunCheck " << scenario.toStdString() << ": " << assertions << " assertions passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "UserGuideFirstRunCheck " << scenario.toStdString() << ": " << error.what() << '\n';
        return 1;
    }
}
