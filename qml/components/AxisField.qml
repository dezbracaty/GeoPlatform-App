import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl

Rectangle {
    id: axis
    SmoothUI.theme: Theme.of(axis)
    property string label: ""
    property string fieldName: ""
    property real value: 0
    property bool valueAvailable: true
    property bool invalid: false
    property bool submitOnEnter: false
    property int precision: 2
    property color secondaryText: SmoothUI.theme.res.textFillColorSecondary
    property color lineColor: SmoothUI.theme.res.dividerStrokeColorDefault
    property bool edited: false
    signal committed(real value)
    signal rejected()

    function submit(force) {
        if (!edited && !force)
            return;
        edited = false;
        const number = Number(axisEditor.text);
        if (axisEditor.text.length > 0 && axisEditor.acceptableInput && isFinite(number))
            committed(number);
        else
            rejected();
        reset();
    }
    function reset() {
        edited = false;
        axisEditor.text = valueAvailable ? Number(value).toFixed(precision) : "";
    }
    onValueChanged: if (!edited) reset()
    onValueAvailableChanged: if (!edited) reset()
    onPrecisionChanged: if (!edited) reset()
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    Layout.preferredHeight: 29
    color: SmoothUI.dark ? SmoothUI.theme.res.controlFillColorDefault : "#ffffff"
    radius: 4
    border.width: 1
    border.color: axis.invalid ? SmoothUI.theme.res.systemFillColorCritical
        : axisEditor.activeFocus ? SmoothUI.theme.accentColor.defaultBrushFor(SmoothUI.dark) : lineColor

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 6
        anchors.rightMargin: 3
        spacing: 3
        Label {
            text: axis.label
            font.pixelSize: 10
            color: axis.secondaryText
        }
        TextField {
            id: axisEditor
            objectName: axis.fieldName
            readonly property real value: axis.value
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            implicitHeight: 28
            implicitWidth: 60
            font.pixelSize: 11
            background.opacity: 0
            horizontalAlignment: Text.AlignRight
            selectByMouse: true
            text: axis.valueAvailable ? Number(axis.value).toFixed(axis.precision) : ""
            placeholderText: axis.valueAvailable ? "" : "—"
            validator: DoubleValidator {
                bottom: -1000000
                top: 1000000
                decimals: 3
                notation: DoubleValidator.StandardNotation
                locale: "C"
            }
            onTextEdited: axis.edited = true
            onEditingFinished: axis.submit()
            onActiveFocusChanged: if (!activeFocus) axis.submit()
            Keys.onPressed: function(event) {
                if (axis.submitOnEnter && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                    axis.submit(true);
                    event.accepted = true;
                }
            }
        }
    }
}
