import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl

ColumnLayout {
    id: root
    SmoothUI.theme: Theme.of(root)
    property var editor
    readonly property var point: editor ? editor.inspection : ({})
    readonly property bool active: point.active === true
    readonly property bool editable: active && point.editable === true
    readonly property bool selectingPoint: point.sourceVertex > 0
    property string objectPrefix: "print.configuration.cadPoint"
    objectName: objectPrefix
    visible: active
    spacing: 4

    Connections {
        target: root.editor
        function onCoordinateFocusRequested(token) {
            Qt.callLater(root.focusFirstCoordinate, token)
        }
    }

    function focusFirstCoordinate(token) {
        const field = coordinates.itemAt(0)
        if (visible && editable && point.token === token && field && field.enabled)
            field.focusEditor()
    }

    Label {
        Layout.fillWidth: true
        text: root.point.operationId === "holeDiameter" ? qsTr("CAD through-hole")
            : root.point.operationId === "faceOffset" ? qsTr("CAD plane") : qsTr("CAD control point")
        font: Typography.bodyStrong
    }
    Label {
        Layout.fillWidth: true
        text: !root.active ? "" : root.selectingPoint
            ? qsTr("%1 · STEP #%2").arg(root.point.partName).arg(root.point.sourceVertex) : root.point.partName
        wrapMode: Text.Wrap
    }
    Label {
        objectName: root.objectPrefix + ".position"
        Layout.fillWidth: true
        visible: root.selectingPoint
        text: root.point.position ? qsTr("Local XYZ (mm)  %1")
            .arg([root.point.position.x, root.point.position.y, root.point.position.z].map(
                value => Number(value).toLocaleString(Qt.locale(), "f", 2)).join(" / ")) : ""
        wrapMode: Text.Wrap
    }
    Label {
        Layout.fillWidth: true
        visible: root.active && !root.editable
        text: qsTr("Read-only vertex")
    }
    RowLayout {
        objectName: root.objectPrefix + ".coordinates"
        visible: root.editable
        Layout.fillWidth: true
        spacing: 8

        Repeater {
            id: coordinates
            model: root.editable ? root.editor.editFields : []
            delegate: InspectorNumberField {
                required property var modelData
                objectName: root.objectPrefix + "." + modelData.id
                draftMode: true
                compact: true
                draftText: root.point.texts ? root.point.texts[modelData.id] || "" : ""
                editorLabel: modelData.label
                onDraftEdited: text => root.editor.setDraftText(root.point.token, modelData.id, text)
                onSubmitRequested: root.editor.applyDraft(root.point.token)
                onCancelRequested: {
                    if (root.point.draftActive)
                        root.editor.cancelDraft(root.point.token)
                }
            }
        }
        Label {
            text: root.editor && root.editor.editFields.length ? root.editor.editFields[0].unit : ""
            font: Typography.caption
        }
    }
    Label {
        objectName: root.objectPrefix + ".error"
        Layout.fillWidth: true
        visible: text.length > 0
        text: root.point.error || ""
        wrapMode: Text.Wrap
    }
}
