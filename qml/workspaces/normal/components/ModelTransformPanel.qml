import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0

Item {
    id: root
    anchors.fill: parent
    objectName: "modelTransformPanel"
    SmoothUI.theme: Theme.of(root)

    readonly property bool scaling: ModelTransformBridge.mode === ModelTransformBridge.Scale
    readonly property bool rotating: ModelTransformBridge.mode === ModelTransformBridge.Rotate
    readonly property bool editingSize: scaling && units.currentIndex === 1
    readonly property string unit: rotating ? "°" : scaling && !editingSize ? "%" : qsTr("mm")
    property int revision: ModelTransformBridge.revision
    property int lastEditedAxis: -1
    property bool invalidInput: false

    function isNumber(text) {
        return /^-?\d+(\.\d+)?$/.test(text) && Number.isFinite(Number(text))
    }

    function resetInputs() {
        revision = ModelTransformBridge.revision
        for (let index = 0; index < fields.count; ++index) {
            const field = fields.itemAt(index)
            if (field)
                field.numberBox.reset()
        }
        lastEditedAxis = -1
        invalidInput = false
    }

    function apply() {
        const input = [0, 0, 0]
        let axes = 0
        for (let index = 0; index < fields.count; ++index) {
            const box = fields.itemAt(index).numberBox
            if (box.draftText === box.initialText)
                continue
            const text = box.draftText.trim()
            if (!isNumber(text)) {
                invalidInput = true
                return
            }
            input[index] = Number(text)
            if (input[index] !== Number(box.initialText))
                axes |= 1 << index
        }
        if (axes === 0) {
            resetInputs()
            return
        }
        let lockedAxis = -1
        if (scaling && uniform.checked) {
            lockedAxis = lastEditedAxis >= 0 && (axes & (1 << lastEditedAxis))
                ? lastEditedAxis : (axes & 1 ? 0 : axes & 2 ? 1 : 2)
        }
        if (ModelTransformBridge.apply(revision, axes,
                                       Qt.vector3d(input[0], input[1], input[2]),
                                       editingSize, lockedAxis)) {
            resetInputs()
        } else {
            invalidInput = true
        }
    }

    Connections {
        target: ModelTransformBridge
        function onValuesChanged() { root.resetInputs() }
        function onSessionChanged() {
            units.currentIndex = 0
            uniform.checked = true
            root.resetInputs()
        }
    }

    ScrollView {
        id: scrollView
        anchors.fill: parent
        clip: true
        leftPadding: PrintWorkspaceStyle.space16
        rightPadding: PrintWorkspaceStyle.space16
        topPadding: PrintWorkspaceStyle.space16
        bottomPadding: PrintWorkspaceStyle.space16
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ScrollBar.vertical.policy: ScrollBar.AsNeeded

        ColumnLayout {
            width: scrollView.availableWidth
            spacing: PrintWorkspaceStyle.space8

            Label {
                text: qsTr("World coordinates")
                color: root.SmoothUI.theme.res.textFillColorSecondary
            }

            RowLayout {
                visible: root.scaling
                Layout.fillWidth: true
                spacing: PrintWorkspaceStyle.space12
                ComboBox {
                    id: units
                    objectName: "print.transform.units"
                    Layout.fillWidth: true
                    model: [qsTr("Scale (%)"), qsTr("Size (mm)")]
                    currentIndex: 0
                    onActivated: root.resetInputs()
                }
                CheckBox {
                    id: uniform
                    objectName: "print.transform.uniform"
                    text: qsTr("Uniform scale")
                    checked: true
                }
            }

            Repeater {
                id: fields
                model: ["X", "Y", "Z"]
                delegate: RowLayout {
                    id: field
                    required property int index
                    required property string modelData
                    property alias numberBox: box
                    Layout.fillWidth: true
                    spacing: PrintWorkspaceStyle.space8

                    Label { text: field.modelData }
                    NumberBox {
                        id: box
                        objectName: "print.transform." + field.modelData.toLowerCase()
                        Accessible.name: field.modelData + " " + root.unit
                        Layout.fillWidth: true
                        implicitHeight: PrintWorkspaceStyle.controlHeight
                        precision: 3
                        smallChange: root.rotating ? 1 : 0.1
                        largeChange: root.rotating ? 5 : 1
                        property string initialText: ""
                        property string draftText: ""
                        property bool resetting: false

                        function reset() {
                            const v = root.editingSize ? ModelTransformBridge.dimensions
                                                       : ModelTransformBridge.values
                            const actual = [v.x, v.y, v.z][field.index]
                            resetting = true
                            value = Number(actual.toFixed(precision))
                            initialText = String(value)
                            text = initialText
                            draftText = initialText
                            resetting = false
                        }
                        function noteEdit(next) {
                            draftText = next
                            root.lastEditedAxis = field.index
                            root.invalidInput = false
                        }
                        Component.onCompleted: reset()
                        onTextEdited: noteEdit(text)
                        onValueChanged: {
                            // Steppers write value. Focus loss may normalize text
                            // or restore the previous valid value, so keep raw drafts.
                            if (!resetting && root.isNumber(draftText) && Number(draftText) !== value)
                                noteEdit(String(value))
                        }
                        Keys.onReturnPressed: root.apply()
                        Keys.onEnterPressed: root.apply()
                        Keys.onEscapePressed: root.resetInputs()
                    }
                    Label {
                        text: root.unit
                        Layout.minimumWidth: 22
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    visible: root.invalidInput
                    text: qsTr("Enter a valid value.")
                    wrapMode: Text.WordWrap
                    color: root.SmoothUI.theme.res.textFillColorSecondary
                }
                Item { Layout.fillWidth: !root.invalidInput }
                Button {
                    objectName: "print.transform.apply"
                    text: qsTr("Apply")
                    onClicked: root.apply()
                }
            }
        }
    }
}
