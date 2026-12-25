import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform

ToolbarSurface {
    id: root
    objectName: "fiberMaskCreationGuide"
    readonly property var state: FiberMaskBridge.state
    readonly property string modifierName: Qt.platform.os === "osx" ? "⌘ Command" : "Ctrl"
    readonly property string highlightedModifier: "<b><font color='" + Theme.accentColor.defaultBrushFor(SmoothUI.dark) + "'>" + modifierName + "</font></b>"
    readonly property int horizontalPadding: PrintWorkspaceStyle.space12
    property bool workspaceActive: true

    visible: workspaceActive && FiberMaskBridge.active && state.creating === true
    implicitWidth: contentRow.implicitWidth + 2 * horizontalPadding
    implicitHeight: Math.max(Theme.compactControlHeight, contentRow.implicitHeight + 2 * PrintWorkspaceStyle.space4)
    width: implicitWidth
    height: implicitHeight
    surfaceRadius: Theme.controlRadius
    backgroundHoverEnabled: false

    RowLayout {
        id: contentRow
        anchors.fill: parent
        anchors.leftMargin: root.horizontalPadding
        anchors.rightMargin: root.horizontalPadding
        spacing: PrintWorkspaceStyle.space8

        Label {
            id: instruction
            objectName: "fiberMaskCreationInstruction"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            font: Typography.body
            textFormat: Text.StyledText
            elide: Text.ElideRight
            color: root.SmoothUI.theme.res.textFillColorPrimary
            text: {
                const cylinder = Number(root.state.shape) === 1;
                if (Number(root.state.shape) === 0) {
                    switch (Number(root.state.stage)) {
                    case 1: return qsTr("Click the opposite corner of the rectangle");
                    case 2: return qsTr("Click to set the height, or enter a height");
                    case 3: return qsTr("Review the dimensions and save the mask");
                    default: return qsTr("Click the first corner of the rectangle");
                    }
                }
                if (root.state.creationDragging) {
                    if (!root.state.drawingEnabled)
                        return qsTr("Hold %1 to continue, or release to finish").arg(root.highlightedModifier);
                    return cylinder ? qsTr("Release to set the cylinder height")
                                    : qsTr("Release the mouse to finish drawing");
                }
                if (root.state.error)
                    return String(root.state.error).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
                if (Number(root.state.stage) === 3)
                    return cylinder ? qsTr("Adjust the height, then save the mask")
                                    : qsTr("Confirm to save the mask");
                if (Number(root.state.stage) === 2)
                    return qsTr("Hold %1 and drag the depth arrow, or enter a signed depth").arg(root.highlightedModifier)
                if (cylinder)
                    return root.state.drawingEnabled ? qsTr("Drag from the center to set the diameter")
                        : qsTr("Hold %1 and drag from the center").arg(root.highlightedModifier);
                return root.state.drawingEnabled ? qsTr("Drag to draw a box")
                    : qsTr("Hold %1 and drag to draw a box").arg(root.highlightedModifier);
            }
        }
        Rectangle {
            Layout.preferredWidth: 1
            Layout.preferredHeight: cancelHint.implicitHeight
            color: root.SmoothUI.theme.res.dividerStrokeColorDefault
        }
        Label {
            id: cancelHint
            text: qsTr("Esc to cancel")
            font: Typography.caption
            color: root.SmoothUI.theme.res.textFillColorSecondary
        }
    }
}
