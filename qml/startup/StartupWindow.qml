import QtQuick
import QtQuick.Window
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0

LifecycleWindow {
    id: root
    objectName: "geoplatform.startup"
    readonly property rect workArea: StartupState.splashWorkArea
    width: workArea.width > 0 ? Math.min(startupContent.implicitWidth, workArea.width) : startupContent.implicitWidth
    height: workArea.height > 0 ? Math.min(startupContent.implicitHeight, workArea.height) : startupContent.implicitHeight
    visible: true
    flags: Qt.Window | Qt.FramelessWindowHint
           | ((Qt.platform.os === "osx" || StartupState.precomposeMainWindow)
              && StartupState.backgroundReplay ? Qt.WindowDoesNotAcceptFocus : 0)
    title: Application.displayName
    color: "transparent"
    x: Math.floor(workArea.x + (workArea.width - width) / 2)
    y: Math.floor(workArea.y + (workArea.height - height) / 2)
    onClosing: function(event) { event.accepted = false; StartupState.requestExit() }

    WindowOpacityFixer {}
    Rectangle {
        anchors.fill: parent
        radius: Theme.dialogRadius
        color: startupContent.backgroundColor
        border.color: startupContent.borderColor
    }
    StartupLoadingContent {
        id: startupContent
        anchors.fill: parent
        animating: root.visible && root.visibility !== Window.Minimized
                   && (StartupState.replayMode
                       ? (root.active || StartupState.backgroundReplay)
                         && (StartupState.precomposeMainWindow || !StartupState.mainWindowAttached)
                       : !StartupState.mainLoadingPresented)
    }
}
