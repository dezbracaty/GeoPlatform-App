import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI.Controls
import GeoPlatform
import "../components"

ContentDialog {
    id: dialog
    objectName: "external.download.dialog"
    required property Item hostItem
    required property var downloadItem
    required property string fileName
    required property string siteName
    required property string requestId
    property bool resolved: false
    readonly property bool hasProgress: !!downloadItem && downloadItem.totalSize > 0
    signal cancelRequested()
    parent: hostItem ? hostItem.Overlay.overlay : null
    title: qsTr("Downloading model")
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    width: parent ? Math.min(480, parent.width - 32) : 480
    function cancelAndClose() {
        if (!resolved) { resolved = true; cancelRequested() }
        close()
    }
    onAboutToHide: { if (!resolved) { resolved = true; cancelRequested() } }
    onOpened: cancelButton.forceActiveFocus()
    RowLayout {
        width: dialog.availableWidth
        spacing: PrintWorkspaceStyle.space12
        LoftMotion {
            objectName: "external.download.motion"
            waiting: true
            dark: Theme.dark
            active: dialog.visible && !dialog.resolved
            animate: !dialog.hasProgress && !StartupState.reduceMotion
                     && !!Window.window && Window.window.active
            staticFrame: !!Window.window && Window.window.journalScreenshotFrame
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: PrintWorkspaceStyle.space12
            Label { Layout.fillWidth: true; text: dialog.fileName; textFormat: Text.PlainText; elide: Text.ElideMiddle }
            Label { Layout.fillWidth: true; text: dialog.siteName; textFormat: Text.PlainText; elide: Text.ElideMiddle }
            Label {
                visible: dialog.hasProgress
                text: Math.round(downloadProgress.boundedFraction * 100) + "%"
                color: Theme.res.textFillColorSecondary
            }
            TaskProgressBar {
                id: downloadProgress
                objectName: "external.download.progress"
                Layout.fillWidth: true
                visible: dialog.hasProgress
                fraction: dialog.downloadItem ? dialog.downloadItem.progress : 0
                progressKey: dialog.visible && dialog.hasProgress ? dialog.requestId : ""
            }
        }
    }
    footer: DialogButtonBox {
        Button {
            id: cancelButton
            objectName: "external.download.cancel"
            text: qsTr("Cancel")
            onClicked: dialog.cancelAndClose()
        }
    }
}
