pragma ComponentBehavior: Bound

import QtQuick
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform

Item {
    id: root
    objectName: "slicing.preview.layerPanel"

    SmoothUI.theme: Theme.of(root)

    readonly property bool rangeGradientEnabled: Theme.gradientEnabledFor(root)
    readonly property var rangeGradientStops: rangeGradientEnabled
        ? SmoothUI.theme.accentColor.gradientStopsFor(SmoothUI.dark, false, false) : []

    width: 76
    visible: SlicingPreviewBridge.previewPanelVisible
             && !SlicingPreviewBridge.isLoading
             && SlicingPreviewBridge.totalLayers > 1
    readonly property int maxLayer: Math.max(0, SlicingPreviewBridge.totalLayers - 1)
    Keys.priority: Keys.BeforeItem
    Keys.onPressed: function(event) {
        if (event.key !== Qt.Key_Up && event.key !== Qt.Key_Down
                && event.key !== Qt.Key_Left && event.key !== Qt.Key_Right) {
            event.accepted = false
            return
        }
        // Own direction keys even when navigation is rejected by the bridge.
        event.accepted = true
        const modifiers = event.modifiers & ~Qt.KeypadModifier
        if (modifiers !== Qt.NoModifier)
            return
        switch (event.key) {
        case Qt.Key_Up: SlicingPreviewBridge.movePreviewLayerBy(1); break
        case Qt.Key_Down: SlicingPreviewBridge.movePreviewLayerBy(-1); break
        case Qt.Key_Left: SlicingPreviewBridge.movePreviewStepBy(-1); break
        case Qt.Key_Right: SlicingPreviewBridge.movePreviewStepBy(1); break
        }
    }
    Keys.onReleased: function(event) {
        event.accepted = event.key === Qt.Key_Up || event.key === Qt.Key_Down
                || event.key === Qt.Key_Left || event.key === Qt.Key_Right
    }

    function displayLayer(layer) {
        return Math.round(layer) + 1
    }

    function rangeText() {
        const language = Qt.uiLanguage
        var startIndex = SlicingPreviewBridge.layerRangeStart
        var endIndex = SlicingPreviewBridge.layerRangeEnd
        var stage = SlicingPreviewBridge.layerInfo(endIndex)
        if (startIndex === endIndex && stage.algorithmAudit)
            return stage.stageName
        var start = displayLayer(startIndex)
        var end = displayLayer(endIndex)
        return start === end ? qsTr("Layer %1").arg(start)
                             : qsTr("Layers %1–%2").arg(start).arg(end)
    }

    function millimeters(value) {
        return Number(value || 0).toFixed(2) + " mm"
    }

    component LayerInfoPopup: Rectangle {
        id: popup

        required property int layerIndex
        required property var layerData
        readonly property bool algorithmAudit: layerData.algorithmAudit === true

        width: algorithmAudit ? 320 : 228
        height: content.implicitHeight + 20
        radius: PrintWorkspaceStyle.controlRadius
        color: PrintWorkspaceStyle.surface(root.SmoothUI.dark)
        border.width: 1
        border.color: root.SmoothUI.theme.res.popupBorderColor
        clip: true

        Column {
            id: content
            anchors.centerIn: parent
            width: parent.width - 24
            spacing: 4

            Label {
                width: parent.width
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                text: popup.algorithmAudit
                      ? popup.layerData.stageName
                      : qsTr("Layer %1 / %2 · Z %3")
                      .arg(root.displayLayer(popup.layerIndex))
                      .arg(SlicingPreviewBridge.totalLayers)
                      .arg(root.millimeters(popup.layerData.printZMm))
                color: root.SmoothUI.theme.res.textFillColorPrimary
                font: Typography.caption
            }

            Label {
                width: parent.width
                wrapMode: Text.Wrap
                maximumLineCount: popup.algorithmAudit ? 6 : 2
                elide: Text.ElideRight
                text: popup.algorithmAudit
                      ? popup.layerData.purpose + "\n" + popup.layerData.expected
                      : qsTr("Layer Height %1").arg(
                            root.millimeters(popup.layerData.layerHeightMm))
                color: root.SmoothUI.theme.res.textFillColorSecondary
                font: Typography.caption
            }
        }
    }

    Rectangle {
        id: rangeBadge
        z: 2
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        width: Math.min(260, layerText.implicitWidth + 18)
        height: 26
        radius: root.SmoothUI.radius
        color: PrintWorkspaceStyle.secondarySurface(root.SmoothUI.dark)
        border.width: 1
        border.color: root.SmoothUI.theme.res.popupBorderColor

        Label {
            id: layerText
            objectName: root.objectName + ".rangeText"
            anchors.centerIn: parent
            text: root.rangeText()
            elide: Text.ElideRight
            color: root.SmoothUI.theme.res.textFillColorPrimary
            font: Typography.caption
        }
    }

    VerticalPushRangeSlider {
        id: slider
        objectName: root.objectName + ".slider"
        z: 1
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: 30
        anchors.bottom: parent.bottom
        minimumValue: 0
        maximumValue: root.maxLayer
        stepSize: 1
        startValue: SlicingPreviewBridge.layerRangeStart
        endValue: SlicingPreviewBridge.layerRangeEnd
        railColor: root.SmoothUI.theme.res.controlStrongFillColorDefault
        rangeColor: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
        rangeGradient: root.rangeGradientEnabled ? layerRangeGradient : null
        rangeBorderColor: root.SmoothUI.theme.accentColor.gradientFocusFor(root.SmoothUI.dark)
        rangeBorderWidth: root.rangeGradientEnabled && !root.SmoothUI.dark ? Theme.borderWidth : 0

        Gradient {
            id: layerRangeGradient
            orientation: Gradient.Vertical
            GradientStop { position: 0; color: root.rangeGradientStops[0] ?? "transparent" }
            GradientStop { position: 0.49; color: root.rangeGradientStops[1] ?? "transparent" }
            GradientStop { position: 1; color: root.rangeGradientStops[2] ?? "transparent" }
        }

        onRangeMoved: function(start, end) {
            SlicingPreviewBridge.setLayerRange(start, end)
        }
        onFirstPressedChanged: if (firstPressed) root.forceActiveFocus()
        onSecondPressedChanged: if (secondPressed) root.forceActiveFocus()

        firstHandleContent: Component {
            Rectangle {
                id: firstHandle
                anchors.fill: parent
                readonly property int layerIndex: slider.startValue
                readonly property var handleStyle: Theme.rangeHandleStyleFor(
                    root, slider.firstHovered, slider.firstPressed)
                readonly property var layerData: {
                    const language = Qt.uiLanguage
                    return SlicingPreviewBridge.layerInfo(layerIndex)
                }
                radius: root.SmoothUI.radius
                color: root.SmoothUI.theme.res.controlSolidFillColorDefault
                border.width: handleStyle.width
                border.color: handleStyle.color

                Label {
                    anchors.centerIn: parent
                    text: root.displayLayer(parent.layerIndex)
                    color: root.SmoothUI.theme.res.textFillColorPrimary
                    font: Typography.caption
                }

                LayerInfoPopup {
                    z: 20
                    anchors.right: parent.left
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    visible: slider.firstPressed || slider.firstHovered
                    layerIndex: firstHandle.layerIndex
                    layerData: firstHandle.layerData
                }
            }
        }

        secondHandleContent: Component {
            Rectangle {
                id: secondHandle
                anchors.fill: parent
                readonly property int layerIndex: slider.endValue
                readonly property var handleStyle: Theme.rangeHandleStyleFor(
                    root, slider.secondHovered, slider.secondPressed)
                readonly property var layerData: {
                    const language = Qt.uiLanguage
                    return SlicingPreviewBridge.layerInfo(layerIndex)
                }
                radius: root.SmoothUI.radius
                color: root.SmoothUI.theme.res.controlSolidFillColorDefault
                border.width: handleStyle.width
                border.color: handleStyle.color

                Label {
                    anchors.centerIn: parent
                    text: root.displayLayer(parent.layerIndex)
                    color: root.SmoothUI.theme.res.textFillColorPrimary
                    font: Typography.caption
                }

                LayerInfoPopup {
                    z: 20
                    anchors.right: parent.left
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    visible: slider.secondPressed || slider.secondHovered
                    layerIndex: secondHandle.layerIndex
                    layerData: secondHandle.layerData
                }
            }
        }
    }
}
