import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform 1.0

ScrollView {
    id: root
    objectName: "fiberMaskListPanel"
    clip: true
    contentWidth: availableWidth
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    readonly property var state: FiberMaskBridge.state
    readonly property var groups: FiberMaskBridge.modelGroups
    readonly property var activeGroup: groups.find(group => Number(group.id) === Number(state.modelId))
    readonly property int selectedIndex: activeGroup ? activeGroup.masks.findIndex(mask => Number(mask.id) === Number(state.selectedMaskId)) : -1
    readonly property var contourSetting: FiberMaskBridge.parameters.find(parameter => parameter.key === "generate_reinforced_perimeters")

    function contourText(mask, selected) {
        if (selected && contourSetting)
            return contourSetting.value === "1" ? qsTr("Contours on") : qsTr("Contours off");
        if (mask.contourOverride === "0")
            return qsTr("Contours off");
        if (mask.contourOverride === "1")
            return qsTr("Contours on");
        return qsTr("Inherited");
    }

    contentHeight: listContent.implicitHeight
    ColumnLayout {
        id: listContent
        width: root.availableWidth
        spacing: 3
        Repeater {
            model: root.groups
            delegate: ColumnLayout {
                id: group
                required property var modelData
                required property int index
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 3
                Label {
                    visible: root.groups.length > 1
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: qsTr("%1 · %2 masks").arg(group.modelData.name).arg(group.modelData.count)
                    font: Typography.caption
                    elide: Text.ElideMiddle
                }
                Label {
                    visible: group.modelData.count === 0
                    text: qsTr("No masks")
                    color: root.SmoothUI.theme.res.textFillColorSecondary
                    font: Typography.caption
                }
                Repeater {
                    model: group.modelData.masks
                    delegate: Rectangle {
                        id: maskRow
                        required property var modelData
                        required property int index
                        readonly property bool selected: FiberMaskBridge.active && Number(root.state.selectedMaskId) === Number(modelData.id)
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        implicitHeight: 29
                        radius: 5
                        color: selected ? Qt.alpha(root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark), 0.12)
                                        : "transparent"
                        RowLayout {
                            anchors.fill: parent
                            spacing: 4
                            Button {
                                id: maskButton
                                objectName: "fiberMaskList.model." + group.index + ".mask." + maskRow.index
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                implicitHeight: 29
                                flat: true
                                text: (maskRow.index + 1) + " · " + (maskRow.selected ? root.state.name || maskRow.modelData.name : maskRow.modelData.name)
                                checkable: true
                                checked: maskRow.selected
                                highlighted: maskRow.selected
                                onClicked: FiberMaskBridge.selectMask(maskRow.modelData.id)
                                background: Rectangle {
                                    radius: 4
                                    color: maskButton.hovered && !maskRow.selected ? root.SmoothUI.theme.res.subtleFillColorSecondary : "transparent"
                                    border.width: maskButton.activeFocus ? 1 : 0
                                    border.color: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
                                }
                                contentItem: RowLayout {
                                    spacing: 8
                                    Rectangle {
                                        Layout.preferredWidth: 10
                                        Layout.preferredHeight: 10
                                        radius: 2
                                        color: maskRow.selected ? root.state.previewColor || "#f2a519" : root.state.otherMaskColor || "#1faaff"
                                        opacity: maskRow.modelData.visible ? 1.0 : 0.35
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: maskButton.text
                                        elide: Text.ElideRight
                                        font: maskRow.selected ? Typography.bodyStrong : Typography.body
                                    }
                                    Label {
                                        text: root.contourText(maskRow.modelData, maskRow.selected)
                                        font: Typography.caption
                                        color: root.SmoothUI.theme.res.textFillColorSecondary
                                    }
                                }
                                ToolTip.visible: hovered
                                ToolTip.text: text
                            }
                            Button {
                                objectName: "fiberMaskList.model." + group.index + ".mask." + maskRow.index + ".visible"
                                flat: true
                                implicitWidth: 32
                                implicitHeight: 29
                                checkable: true
                                checked: maskRow.modelData.visible
                                icon.name: maskRow.modelData.visible ? FluentIcons.graph_View : FluentIcons.graph_Hide
                                background: Rectangle {
                                    radius: 4
                                    color: parent.hovered ? root.SmoothUI.theme.res.subtleFillColorSecondary : "transparent"
                                }
                                Accessible.name: maskRow.modelData.visible ? qsTr("Hide mask") : qsTr("Show mask")
                                ToolTip.visible: hovered
                                ToolTip.text: Accessible.name
                                onClicked: FiberMaskBridge.setMaskVisible(maskRow.modelData.id, checked)
                            }
                        }
                    }
                }
            }
        }
    }
}
