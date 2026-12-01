import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import GPlatform

ContentDialog {
    id: dialog
    objectName: "import.step.dialog"
    required property Item hostItem
    required property string fileName
    required property var defaults
    required property real linearMin
    required property real linearMax
    required property real angularMin
    required property real angularMax
    property bool decided: false
    signal decision(var options)

    parent: hostItem ? hostItem.Overlay.overlay : null
    width: parent ? Math.min(530, parent.width - 32) : 530
    title: qsTr("STEP import options")
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape

    function finish(options) {
        if (decided) return
        decided = true
        decision(options)
    }

    function rememberOptions(options) {
        SettingsHelper.saveStepMeshOptions({
            linearDeflectionMm: options.linearDeflectionMm,
            angularDeflectionRad: options.angularDeflectionRad,
            splitCompound: options.splitCompound
        })
    }

    function formatted(value, minimum, maximum, fallback, decimals) {
        var number = typeof value === "number" && value >= minimum && value <= maximum ? value : fallback
        return number.toLocaleString(Qt.locale(), "f", decimals)
    }

    Component.onCompleted: {
        var options = SettingsHelper.getStepMeshOptions()
        linearInput.text = formatted(options.linearDeflectionMm, linearMin, linearMax, defaults.linearDeflectionMm, 3)
        angularInput.text = formatted(options.angularDeflectionRad, angularMin, angularMax, defaults.angularDeflectionRad, 2)
        splitInput.checked = typeof options.splitCompound === "boolean" ? options.splitCompound : defaults.splitCompound
    }
    onClosed: finish({})
    onOpened: cancelButton.forceActiveFocus()

    ColumnLayout {
        width: dialog.availableWidth
        spacing: PrintWorkspaceStyle.space12

        Label {
            Layout.fillWidth: true
            text: dialog.fileName
            textFormat: Text.PlainText
            font: Typography.bodyStrong
            elide: Text.ElideMiddle
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: PrintWorkspaceStyle.space12
            rowSpacing: PrintWorkspaceStyle.space12

            Label { text: qsTr("Linear deflection (mm)") }
            TextField {
                id: linearInput
                objectName: "import.step.linear"
                Layout.fillWidth: true
                Accessible.name: qsTr("Linear deflection (mm)")
                selectByMouse: true
                validator: DoubleValidator {
                    bottom: dialog.linearMin
                    top: dialog.linearMax
                    decimals: 3
                    notation: DoubleValidator.StandardNotation
                }
            }
            Label { text: qsTr("Angular deflection (rad)") }
            TextField {
                id: angularInput
                objectName: "import.step.angular"
                Layout.fillWidth: true
                Accessible.name: qsTr("Angular deflection (rad)")
                selectByMouse: true
                validator: DoubleValidator {
                    bottom: dialog.angularMin
                    top: dialog.angularMax
                    decimals: 2
                    notation: DoubleValidator.StandardNotation
                }
            }
        }
        Label {
            Layout.fillWidth: true
            visible: !linearInput.acceptableInput || !angularInput.acceptableInput
            wrapMode: Text.Wrap
            text: qsTr("Enter a linear deflection of %1–%2 mm and an angular deflection of %3–%4 rad.")
                .arg(dialog.linearMin).arg(dialog.linearMax).arg(dialog.angularMin).arg(dialog.angularMax)
        }
        CheckBox {
            id: splitInput
            objectName: "import.step.split"
            text: qsTr("Split compound solids into separate parts")
        }
        CheckBox {
            id: closedSolidsInput
            objectName: "import.step.closedSolidsOnly"
            text: qsTr("Import closed solids only")
            checked: dialog.defaults.closedSolidsOnly
        }
    }

    footer: DialogButtonBox {
        Button {
            id: cancelButton
            objectName: "import.step.cancel"
            text: qsTr("Cancel")
            onClicked: dialog.finish({})
        }
        Button {
            objectName: "import.step.confirm"
            text: qsTr("Import")
            highlighted: true
            enabled: linearInput.acceptableInput && angularInput.acceptableInput
            onClicked: dialog.finish({
                linearDeflectionMm: Number.fromLocaleString(Qt.locale(), linearInput.text),
                angularDeflectionRad: Number.fromLocaleString(Qt.locale(), angularInput.text),
                splitCompound: splitInput.checked,
                closedSolidsOnly: closedSolidsInput.checked
            })
        }
    }
}
