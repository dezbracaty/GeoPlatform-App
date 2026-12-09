import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI.Controls
import GPlatform

ContentDialog {
    id: dialog
    objectName: sizeConfirmation ? "import.size.dialog" : "import.units.dialog"
    required property Item hostItem
    required property string fileName
    required property string currentSize
    required property string convertedSize
    required property string suspectedUnit
    required property real conversionFactor
    property bool sizeConfirmation: false
    property bool canFit: true
    property string targetPlatform: ""
    property string platformSize: ""
    property string exceededAxes: ""
    property string scaleDescription: ""
    property bool decided: false
    signal decision(int choice)

    parent: hostItem ? hostItem.Overlay.overlay : null
    width: parent ? Math.min(640, parent.width - 32) : 640
    title: sizeConfirmation ? qsTr("Model exceeds the printable volume") : qsTr("Model dimensions may use different units")
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape

    function choose(choice) {
        if (decided) return
        decided = true
        decision(choice)
        close()
    }
    onClosed: choose(0)
    onOpened: keepButton.forceActiveFocus()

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
        Label {
            Layout.fillWidth: true
            text: dialog.sizeConfirmation
                ? qsTr("The STEP dimensions use the file's declared units, converted to millimeters. Choose how to import this instance.")
                : qsTr("This STL has no unit information. Its volume suggests the coordinates may be in %1. Choose how to import it.").arg(dialog.suspectedUnit)
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.sizeConfirmation
            text: qsTr("Target platform: %1 (%2)").arg(dialog.targetPlatform).arg(dialog.platformSize)
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.sizeConfirmation
            text: qsTr("Exceeded axes / outline: %1").arg(dialog.exceededAxes)
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            text: qsTr("Current size: %1").arg(dialog.currentSize)
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            text: dialog.sizeConfirmation
                ? (dialog.canFit ? qsTr("Size after fitting: %1 (%2)").arg(dialog.convertedSize).arg(dialog.scaleDescription)
                                 : qsTr("A centered placement inside this printable outline cannot be guaranteed. Keep the original size or cancel."))
                : qsTr("Size after conversion: %1").arg(dialog.convertedSize)
            wrapMode: Text.Wrap
        }
    }
    footer: DialogButtonBox {
        Button {
            objectName: dialog.sizeConfirmation ? "import.size.cancel" : "import.units.cancel"
            text: qsTr("Cancel import")
            onClicked: dialog.choose(0)
        }
        Button {
            id: keepButton
            objectName: dialog.sizeConfirmation ? "import.size.keep" : "import.units.keep"
            text: dialog.sizeConfirmation ? qsTr("Keep original size (100%)") : qsTr("Keep original size")
            onClicked: dialog.choose(1)
        }
        Button {
            objectName: dialog.sizeConfirmation ? "import.size.fit" : "import.units.convert"
            visible: !dialog.sizeConfirmation || dialog.canFit
            text: dialog.sizeConfirmation ? qsTr("Fit proportionally") : qsTr("Convert to millimeters (×%1)").arg(dialog.conversionFactor)
            onClicked: dialog.choose(2)
        }
    }
}
