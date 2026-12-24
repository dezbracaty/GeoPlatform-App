import QtQuick
import QtQuick.Layouts
import QtQuick.Window
import SmoothUI
import SmoothUI.Controls

Window {
    id: root
    required property var journalControlService
    property bool registered: false
    property bool mainAvailable: false
    property var snapshot: ({})
    objectName: "geoplatform.journal.control"
    title: TutorialPlayback ? qsTr("Operation Guide") : qsTr("Journal Replay")
    readonly property int panelWidth: 336
    readonly property int panelHeight: Math.ceil(content.implicitHeight + 28)
    width: panelWidth
    height: panelHeight
    minimumWidth: panelWidth
    maximumWidth: panelWidth
    minimumHeight: panelHeight
    maximumHeight: panelHeight
    // Cocoa panels normally hide on app deactivation; use the same
    // non-focusable top-level window policy as background replay on macOS.
    flags: (Qt.platform.os === "osx" ? Qt.Window : Qt.Tool)
           | Qt.WindowDoesNotAcceptFocus | Qt.CustomizeWindowHint | Qt.WindowTitleHint
    modality: Qt.NonModal
    visible: registered && mainAvailable && !!snapshot.active
    color: Theme.res.solidBackgroundFillColorBase

    function refresh() {
        if (journalControlService)
            snapshot = journalControlService.replayControlState()
    }
    function clockText(ms) {
        const seconds = Math.floor((ms || 0) / 1000)
        return String(Math.floor(seconds / 60)).padStart(2, "0") + ":" + String(seconds % 60).padStart(2, "0")
    }
    onRegisteredChanged: refresh()
    Connections {
        target: root.journalControlService
        function onReplayControlChanged() { root.refresh() }
    }
    // Read only a small native snapshot. Time and waiting signals can change
    // without a script dispatch; do not create per-signal QML work in replay.
    Timer {
        interval: 200
        running: root.visible
        repeat: true
        onTriggered: root.refresh()
    }
    onClosing: function(close) { close.accepted = !root.snapshot.active }

    ColumnLayout {
        id: content
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 14
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Rectangle {
                implicitWidth: 8; implicitHeight: 8; radius: 4
                color: root.snapshot.paused || root.snapshot.pending || root.snapshot.stopping
                       ? Theme.res.systemFillColorCaution : Theme.accentColor.defaultBrushFor()
            }
            Text {
                Layout.fillWidth: true
                color: Theme.res.textFillColorPrimary
                font: Typography.bodyStrong
                text: root.snapshot.stopping ? qsTr("Stopping replay…")
                      : root.snapshot.stepping ? qsTr("Single stepping…")
                      : root.snapshot.pending ? qsTr("Waiting for safe boundary…")
                      : root.snapshot.paused ? qsTr("Paused") : qsTr("Replaying")
            }
            Text {
                color: Theme.res.textFillColorSecondary
                font: Typography.body
                text: root.clockText(root.snapshot.elapsedMs)
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                color: Theme.res.textFillColorSecondary
                font: Typography.body
                text: qsTr("Replay progress")
            }
            Text {
                color: Theme.res.textFillColorPrimary
                font: Typography.bodyStrong
                text: qsTr("%1 / %2 steps").arg(root.snapshot.completed || 0).arg(root.snapshot.total || 0)
            }
        }
        ProgressBar {
            Layout.fillWidth: true
            from: 0
            to: Math.max(1, root.snapshot.total || 0)
            value: root.snapshot.completed || 0
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 56
            radius: 5
            color: Theme.res.controlFillColorDefault
            border.color: Theme.res.controlStrokeColorDefault
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 2
                Text {
                    Layout.fillWidth: true
                    color: Theme.res.textFillColorSecondary
                    font: Typography.caption
                    text: TutorialPlayback ? qsTr("Demonstration") : root.snapshot.stopping ? qsTr("Current status")
                          : root.snapshot.capturingSignals ? qsTr("Signal capture")
                          : root.snapshot.externalManual ? qsTr("Remote step control")
                          : root.snapshot.verifying ? qsTr("Verifying checkpoint")
                          : root.snapshot.waitingSignals ? qsTr("Waiting for signals")
                          : root.snapshot.paused ? qsTr("Next step") : qsTr("Current step")
                }
                Text {
                    Layout.fillWidth: true
                    color: Theme.res.textFillColorPrimary
                    font: Typography.body
                    elide: Text.ElideRight
                    text: TutorialPlayback ? (root.snapshot.paused ? qsTr("Ready to continue") : qsTr("Watch the workspace")) : root.snapshot.stopping ? qsTr("Stopping this replay instance safely…")
                          : root.snapshot.waitingSignals || (root.snapshot.tail ? qsTr("End of Journal") : root.snapshot.detail || "")
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            StandardButton {
                objectName: "geoplatform.journal.control.pause"
                Layout.fillWidth: true
                focusPolicy: Qt.NoFocus
                highlighted: true
                icon.name: root.snapshot.paused ? FluentIcons.graph_Play : FluentIcons.graph_Pause
                icon.width: 14; icon.height: 14
                text: root.snapshot.paused ? qsTr("Continue") : qsTr("Pause")
                enabled: !!root.snapshot.canToggle
                onClicked: root.journalControlService.toggleReplayPause()
            }
            StandardButton {
                objectName: "geoplatform.journal.control.step"
                Layout.fillWidth: true
                focusPolicy: Qt.NoFocus
                icon.name: FluentIcons.graph_Next
                icon.width: 14; icon.height: 14
                text: qsTr("Single Step")
                enabled: !!root.snapshot.canStep
                onClicked: root.journalControlService.stepReplay()
            }
            StandardButton {
                objectName: "geoplatform.journal.control.stop"
                Layout.fillWidth: true
                focusPolicy: Qt.NoFocus
                icon.name: FluentIcons.graph_Stop
                icon.width: 14; icon.height: 14
                icon.color: Theme.res.systemFillColorCritical
                text: root.snapshot.stopping ? qsTr("Stopping…") : qsTr("Terminate")
                enabled: !!root.snapshot.canStop
                onClicked: root.journalControlService.terminateReplay()
            }
        }
    }
}
