import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl

RowLayout {
    id: root

    property real value: 0
    property real minimumValue: 0
    property real maximumValue: 100
    property int precision: 2
    property string unit: ""
    property bool draftMode: false
    property string draftText: ""
    property string editorLabel: ""
    property bool compact: false
    signal draftEdited(string text)
    signal submitRequested()
    signal cancelRequested()

    signal valueEdited(real newValue)

    SmoothUI.theme: Theme.of(root)

    Layout.fillWidth: compact
    Layout.preferredWidth: compact ? 110 : 156
    Layout.minimumWidth: compact ? 66 : 156
    Layout.maximumWidth: compact ? Number.POSITIVE_INFINITY : 156
    spacing: compact ? 4 : 8

    function focusEditor() {
        editor.forceActiveFocus(Qt.TabFocusReason)
        editor.selectAll()
    }

    Label {
        visible: root.compact
        text: root.editorLabel
        font: Typography.caption
    }

    TextField {
        id: editor
        objectName: root.draftMode ? root.objectName + ".input" : ""
        Accessible.name: root.editorLabel
        Layout.fillWidth: root.compact
        Layout.preferredWidth: root.compact ? 76 : 112
        Layout.minimumWidth: root.compact ? 46 : 112
        Layout.maximumWidth: root.compact ? Number.POSITIVE_INFINITY : 112
        implicitHeight: 36
        horizontalAlignment: Text.AlignRight
        selectByMouse: true
        validator: root.draftMode ? null : numberValidator
        maximumLength: root.draftMode ? 64 : 32767
        text: root.draftMode ? root.draftText : root.formattedValue()

        onTextEdited: if (root.draftMode) root.draftEdited(text)
        onAccepted: if (root.draftMode) root.submitRequested()
        onEditingFinished: if (!root.draftMode) root.commitValue()
        Keys.onEscapePressed: function(event) {
            if (root.draftMode) {
                root.cancelRequested()
                event.accepted = true
            } else {
                event.accepted = false
            }
        }
    }

    DoubleValidator {
        id: numberValidator
        bottom: root.minimumValue
        top: root.maximumValue
        decimals: root.precision
    }

    Label {
        visible: !root.compact
        Layout.preferredWidth: 36
        Layout.minimumWidth: 36
        Layout.maximumWidth: 36
        horizontalAlignment: Text.AlignLeft
        text: root.unit
        font: Typography.caption
        color: root.SmoothUI.theme.res.textFillColorTertiary
    }

    onDraftTextChanged: {
        if (draftMode && editor.text !== draftText)
            editor.text = draftText
    }

    onValueChanged: {
        if (!draftMode && !editor.activeFocus) {
            editor.text = formattedValue()
        }
    }

    function formattedValue() {
        return Number(root.value).toFixed(root.precision)
    }

    function commitValue() {
        var parsed = Number(editor.text)
        if (!isNaN(parsed)
                && parsed >= root.minimumValue
                && parsed <= root.maximumValue) {
            root.valueEdited(parsed)
        } else {
            editor.text = formattedValue()
        }
    }
}
