pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI.Controls
import GeoPlatform

Item {
    id: root
    required property Item hostItem
    required property string stage
    required property string fileName
    property string warningText: ""
    property string questionText: ""
    property bool decided: false
    readonly property ContentDialog dialog: presentation.item as ContentDialog
    signal decision(var values)

    function open() { dialog.open() }
    function close() { dialog.close() }
    function choose(action) {
        if (decided) return
        decided = true
        decision({action: action})
        close()
    }

    Loader {
        id: presentation
        sourceComponent: root.stage === "mode" ? modeComponent : actionComponent
    }

    Component {
        id: modeComponent
        SelectionDialog {
            objectName: "import.3mf.dialog"
            parent: root.hostItem ? root.hostItem.Overlay.overlay : null
            title: qsTr("Open 3MF")
            confirmText: qsTr("Continue")
            cancelText: qsTr("Cancel")
            options: [
                { value: "geometry", label: qsTr("Import models"),
                    description: qsTr("Use the current printer and process. Material slots are added when needed.") },
                { value: "project", label: qsTr("Open project"),
                    description: qsTr("Restore the project's printer, settings and print plates.") }
            ]
            details: ImportDetails {}
            onSelectionAccepted: function(value) { root.choose(value) }
            onSelectionCanceled: root.choose("cancel")
        }
    }

    Component {
        id: actionComponent
        ContentDialog {
            id: actionDialog
            objectName: "import.3mf.dialog"
            parent: root.hostItem ? root.hostItem.Overlay.overlay : null
            width: parent ? Math.min(700, parent.width - 32) : 700
            title: root.stage === "native" ? qsTr("Import options") : qsTr("Replace the current project?")
            modal: true
            focus: true
            closePolicy: Popup.CloseOnEscape
            onClosed: root.choose("cancel")
            onOpened: cancelButton.forceActiveFocus()

            ImportDetails {
                width: actionDialog.availableWidth
                prompt: root.stage === "native"
                        ? root.questionText
                        : qsTr("The current models and print plates will be replaced with this project. The previous project's undo history will be cleared after the new project opens successfully.")
            }

            footer: DialogButtonBox {
                Button { id: cancelButton; objectName: "import.3mf.cancel"; text: qsTr("Cancel"); onClicked: root.choose("cancel") }
                Button { objectName: "import.3mf.no"; visible: root.stage === "native"; text: qsTr("No"); onClicked: root.choose("no") }
                Button { objectName: "import.3mf.yes"; visible: root.stage === "native"; text: qsTr("Yes"); onClicked: root.choose("yes") }
                Button {
                    objectName: "import.3mf.confirm"
                    visible: root.stage === "replace"
                    text: qsTr("Replace and open")
                    onClicked: root.choose("confirm")
                }
            }
        }
    }

    component ImportDetails: ColumnLayout {
        id: details
        property string prompt: ""
        spacing: PrintWorkspaceStyle.space12
        Label {
            Layout.fillWidth: true
            text: root.fileName
            textFormat: Text.PlainText
            font: Typography.bodyStrong
            elide: Text.ElideMiddle
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.Wrap
            text: details.prompt
        }
        ScrollView {
            objectName: "import.3mf.diagnostics"
            Layout.fillWidth: true
            visible: root.warningText.length > 0
            Layout.preferredHeight: Math.min(220, warningLabel.implicitHeight)
            clip: true
            Label {
                id: warningLabel
                width: details.width - 24
                text: root.warningText
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
    }
}
