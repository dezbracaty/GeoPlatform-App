#include <QGuiApplication>
#include <QQuickWindow>
#include <QQuickItem>
#include <QKeyEvent>
#include <QQuickStyle>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QtQml/QQmlExtensionPlugin>
#include <QTest>
#include <QWheelEvent>
#include <QStandardPaths>
#include <memory>
#include <iostream>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
int assertions = 0;
void check(bool ok, const char* message) {
    ++assertions;
    if (!ok) throw std::runtime_error(message);
}
QVariant evaluate(QObject* scope, const QString& code) {
    QQmlExpression expression(qmlContext(scope), scope, code);
    auto result = expression.evaluate();
    if (expression.hasError()) throw std::runtime_error(expression.error().toString().toStdString());
    return result;
}
void waitFor(QObject* scope, const QString& condition) {
    for (int i = 0; i < 100; ++i) {
        if (evaluate(scope, condition).toBool()) return;
        QTest::qWait(20);
    }
    throw std::runtime_error(("Timed out: " + condition).toStdString());
}
}

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("UserGuideTourCheck");
    try {
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(SMOOTHUI_TEST_IMPORTS));
        QQmlComponent component(&engine);
        component.setData(R"QML(
import QtQuick
import QtQuick.Controls
import SmoothUI.Controls
import SmoothUI.impl
ApplicationWindow {
    id: root
    width: 1000; height: 700; visible: true
    property int presses: 0
    property int wheels: 0
    property int shortcuts: 0
    property int spaceShortcuts: 0
    property int closes: 0
    property int nextCalls: 0
    property var originalGuideSteps: []
    property alias guide: guide
    property alias viewport: viewport
    property alias clipArea: clipArea
    property alias navigationTest: navigationTest
    property var navigationSaved: ({})
    Shortcut { sequence: "Ctrl+O"; context: Qt.ApplicationShortcut; onActivated: root.shortcuts++ }
    Item {
        id: clipArea
        x: 40; y: 50; width: 920; height: 600
        Rectangle {
            id: viewport
            x: 20; y: 30; width: 860; height: 500
            color: "steelblue"
            MouseArea {
                id: viewportInput
                anchors.fill: parent
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Space) { root.spaceShortcuts++; event.accepted = true }
                }
                onPressed: root.presses++
                onWheel: function(event) { root.wheels++; event.accepted = true }
            }
        }
    }
    Tour {
        id: guide
        objectName: "test.tour"
        offset: 0
        blockTargetInteraction: true
        steps: [
            { title: "Viewport", description: "This entire area is the 3D viewport. Rotate, pan and zoom to inspect models on the build plate. The guide must wrap this complete explanation inside the card instead of clipping a single line.", target: function() { return viewport } },
            { title: "Next", description: "Second step", target: function() { return viewport }, onNextListener: function() { root.nextCalls++; guide.close() } }
        ]
        onClosed: root.closes++
    }
    NavigationView {
        id: navigationTest
        visible: false
        width: parent.width; height: parent.height
        title: "Guide test"
        router: PageRouter {}
        items: [
            PaneItem { key: "/dock"; title: "3D Print with a long translated label" },
            PaneItem { key: "/model-center"; title: "Model Center with a long translated label" },
            PaneItem { key: "/"; title: "Dashboard with a long translated label" }
        ]
        footerItems: [
            PaneItem { key: "/settings"; title: "Settings" },
            PaneItem { key: "/about"; title: "About" }
        ]
    }
}
)QML", QUrl("file:///UserGuideTourFixture.qml"));
        std::unique_ptr<QObject> fixture(component.create());
        if (!fixture) throw std::runtime_error(component.errorString().toStdString());
        auto* window = qobject_cast<QQuickWindow*>(fixture.get());
        check(window, "Fixture is not a real QQuickWindow");
        auto eval = [&](const QString& code) { return evaluate(fixture.get(), code); };
        window->requestActivate();
        QTest::qWait(30);
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        check(eval("shortcuts === 1").toBool(), "Shortcut baseline is inactive; blocking test would be inconclusive");
        eval("shortcuts = 0; originalGuideSteps = guide.steps");
        check(eval("guide.open()").toBool(), "Tour did not open");
        waitFor(fixture.get(), "guide.targetValid && guide.cardRect.height > 50");
        QTest::qWait(50);
        auto* description = fixture->findChild<QObject*>("test.tour.description");
        check(description && description->property("lineCount").toInt() > 1, "Long description did not wrap inside the card");
        // Compute the expectation independently using the actual target item.
        check(eval("(function() { const r = viewport.mapToItem(guide.popupParent, 0, 0, viewport.width, viewport.height); const h = guide.highlightRect; return r.x === h.x && r.y === h.y && r.width === h.width && r.height === h.height })()").toBool(), "Viewport highlight is not the complete viewport");
        auto contained = [&] {
            check(eval("(function() { const r = guide.cardRect; return r.x >= 0 && r.y >= 0 && r.x + r.width <= width && r.y + r.height <= height })()").toBool(), "Card extends beyond the window");
        };
        contained();
        eval("clipArea.x = 80; clipArea.y = 70");
        waitFor(fixture.get(), "guide.targetRect.x === 100 && guide.targetRect.y === 100");
        contained();
        eval("clipArea.clip = true; clipArea.width = 300; clipArea.height = 200");
        waitFor(fixture.get(), "guide.highlightRect.width === 280 && guide.highlightRect.height === 170");
        contained();
        eval("clipArea.clip = false; width = 580; height = 400");
        waitFor(fixture.get(), "guide.highlightRect.width === 480 && guide.highlightRect.height === 300");
        contained();
        // Real window dispatch verifies the transparent hole is blocked too.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(120, 120));
        QWheelEvent wheel(QPointF(120, 120), window->mapToGlobal(QPoint(120, 120)),
                          QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &wheel);
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        check(eval("presses === 0 && wheels === 0 && shortcuts === 0").toBool(), "Tour leaked window input to a business control");
        for (int i = 0; i < 12; ++i) {
            QTest::keyClick(window, Qt::Key_Tab, i % 2 ? Qt::ShiftModifier : Qt::NoModifier);
            check(eval("(function() { var item = activeFocusItem; while (item && item.objectName !== 'test.tour.card') item = item.parent; return !!item })()").toBool(), "Tab escaped the guide card");
        }
        eval("viewport.visible = false");
        waitFor(fixture.get(), "!guide.targetValid && guide.highlightRect.width === 0");
        eval("viewport.visible = true");
        waitFor(fixture.get(), "guide.targetValid");
        eval("guide.busy = true");
        check(eval("!guide.targetValid").toBool(), "Preparing retained a stale highlight");
        QTest::keyClick(window, Qt::Key_Tab);
        check(eval("activeFocusItem.objectName === 'test.tour.close'").toBool(), "Busy guide did not retain an enabled focus target");
        eval("guide.busy = false; guide.next()");
        check(eval("guide.index === 1").toBool(), "Next step failed");
        eval("guide.previous()");
        check(eval("guide.index === 0").toBool(), "Previous step failed");
        QTest::keyClick(window, Qt::Key_Escape);
        waitFor(fixture.get(), "!guide.popupItem");
        check(eval("closes === 1").toBool(), "Escape did not close once");
        check(eval("guide.lastCloseReason === 'dismissed'").toBool(), "Escape lost the user dismissal reason");
        eval("guide.blockTargetInteraction = false; guide.open()");
        waitFor(fixture.get(), "guide.targetValid");
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(120, 120));
        check(eval("presses === 1").toBool(), "Original Gallery click-through behavior changed");
        eval("guide.next(); guide.next()");
        check(eval("guide.index === 1 && !!guide.popupItem").toBool(), "Public next() changed its original last-step behavior");
        eval("guide.currentStep.onNextListener(guide)");
        check(eval("nextCalls === 1 && closes === 2").toBool(), "Custom finish callback failed");
        check(eval("guide.lastCloseReason === 'programmatic'").toBool(), "Legacy close() changed its default reason");
        eval("guide.open(); guide.close(); guide.close()");
        check(eval("closes === 3").toBool(), "Close is not idempotent");
        check(eval("guide.lastCloseReason === 'programmatic'").toBool(), "Repeated close changed the first close reason");
        eval("guide.open(); visible = false");
        waitFor(fixture.get(), "!guide.popupItem");
        check(eval("closes === 4").toBool(), "Window hiding did not clean up the tour");
        check(eval("guide.lastCloseReason === 'interrupted'").toBool(), "Window hiding was treated as a user dismissal");
        eval("visible = true; guide.steps = []; guide.steps.push({title: 'Gallery push', description: 'Original caller pattern', target: function() { return viewport }})");
        check(eval("guide.open()").toBool(), "Gallery Array.push caller could not open");
        waitFor(fixture.get(), "guide.targetValid && guide.currentStep.title === 'Gallery push'");
        eval("guide.close()");
        // Keyboard advancement is opt-in and must win over focused card buttons and the camera shortcut.
        eval("viewportInput.forceActiveFocus()");
        QTest::keyClick(window, Qt::Key_Space);
        check(eval("spaceShortcuts === 1").toBool(), "Space shortcut baseline is inactive");
        eval("guide.steps = originalGuideSteps; guide.blockTargetInteraction = true; guide.keyboardNavigation = true; guide.open()");
        waitFor(fixture.get(), "guide.targetValid");
        auto* closeItem = fixture->findChild<QQuickItem*>("test.tour.close");
        check(closeItem != nullptr, "Close button missing for keyboard focus test");
        // Journal dispatch uses portable QKeyEvents sent to the window, unlike QTest's native shortcut path.
        QKeyEvent journalPress(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
        QKeyEvent journalRelease(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, "\r");
        QCoreApplication::sendEvent(window, &journalPress);
        QCoreApplication::sendEvent(window, &journalRelease);
        check(eval("guide.index === 1 && !!guide.popupItem").toBool(), "Portable Journal key advanced more than once");
        eval("guide.previous()");
        for (auto modifier : {Qt::ControlModifier, Qt::ShiftModifier, Qt::AltModifier, Qt::MetaModifier}) {
            closeItem->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_Space, modifier);
            QTest::keyClick(window, Qt::Key_Return, modifier);
            check(eval("guide.index === 0 && !!guide.popupItem && spaceShortcuts === 1").toBool(), "Modified advancement key activated a card or business control");
        }
        closeItem->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        check(eval("guide.index === 1 && !!guide.popupItem").toBool(), "Return activated Close instead of advancing once");
        eval("guide.previous(); guide.busy = true");
        closeItem->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        check(eval("guide.index === 0 && !!guide.popupItem && spaceShortcuts === 1").toBool(), "Busy Space advanced, closed or triggered the camera shortcut");
        eval("guide.busy = false");
        QKeyEvent repeated(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, " ", true);
        QCoreApplication::sendEvent(window, &repeated);
        check(eval("guide.index === 0 && !!guide.popupItem").toBool(), "Auto-repeat advanced the guide");
        QTest::keyClick(window, Qt::Key_Enter, Qt::KeypadModifier);
        check(eval("guide.index === 1 && !!guide.popupItem").toBool(), "Keypad Enter did not advance once");
        eval("guide.previous()");
        fixture->findChild<QQuickItem*>("test.tour.next")->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        check(eval("guide.index === 1 && !!guide.popupItem").toBool(), "Enter on Next did not advance exactly once");
        auto* previousItem = fixture->findChild<QQuickItem*>("test.tour.previous");
        previousItem->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        waitFor(fixture.get(), "!guide.popupItem");
        check(eval("nextCalls === 2 && spaceShortcuts === 1").toBool(), "Space did not finish through the same callback or leaked to the camera shortcut");
        eval("guide.keyboardNavigation = false");
        eval("guide.open()");
        waitFor(fixture.get(), "guide.targetValid");
        fixture->findChild<QQuickItem*>("test.tour.close")->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        waitFor(fixture.get(), "!guide.popupItem");
        check(eval("guide.index === 0").toBool(), "Opt-out Gallery Space no longer activates the focused Close button");
        // The guide presents one whole navigation region, not individual entries or More.
        eval("clipArea.visible = false; navigationTest.visible = true");
        const QStringList modes = {"Minimal", "Compact", "Open", "Top"};
        for (const auto& mode : modes) {
            eval("navigationTest.displayMode = NavigationViewType." + mode);
            QTest::qWait(250);
            eval("navigationSaved = navigationTest.beginGuide(); navigationTest.prepareGuideNavigation()");
            waitFor(fixture.get(), "navigationTest.guideNavigationReady");
            check(eval("navigationTest.sideBarView.visible && navigationTest.sideBarFooterView.visible"
                       " && navigationTest.sideBarView.Window.window === navigationTest.Window.window"
                       " && navigationTest.sideBarFooterView.Window.window === navigationTest.Window.window").toBool(),
                  "Whole navigation or footer is not visible in the guide window");
            check(eval("!navigationTest.guideSummary().menu").toBool(), "Whole navigation guide opened a More popup");
            eval("navigationTest.restoreGuideState(navigationSaved)");
            check(eval("navigationTest.guideSummary().pane === navigationSaved.pane"
                       " && navigationTest.guideSummary().scrollY === navigationSaved.scrollY"
                       " && navigationTest.guideSummary().topX === navigationSaved.topX"
                       " && navigationTest.guideSummary().footerX === navigationSaved.footerX").toBool(),
                  "Navigation presentation state was not restored");
        }
        eval("navigationTest.visible = false; clipArea.visible = true; guide.steps = [{title: 'Final', description: 'Finish', target: function() { return viewport }}]; guide.open()");
        waitFor(fixture.get(), "guide.targetValid");
        eval("guide.advance()");
        check(eval("!guide.popupItem && guide.lastCloseReason === 'complete'").toBool(), "Built-in final advance did not report completion");
        std::cout << "UserGuideTourCheck: " << assertions << " assertions passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "UserGuideTourCheck: " << error.what() << '\n';
        return 1;
    }
}
