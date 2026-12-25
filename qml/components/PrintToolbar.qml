import QtQuick
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0

ToolbarSurface {
    id: leftPrintToolbar
    default property alias tools: toolbarColumn.data
    property var disclosureGroups: []
    property string densityButtonName: objectName + ".density.button"
    readonly property int compactWidth: 52
    readonly property int wideWidth: Math.max(128,
        Math.ceil(switchLabelMetrics.advanceWidth) + 20 + Theme.space8 * 4)
    readonly property bool compact: PrintWorkspaceStyle.toolbarCompact
    property bool densityChanging: false
    property bool pendingCompact: compact
    readonly property real wideFraction: Math.max(0, Math.min(1, (width - compactWidth) / (wideWidth - compactWidth)))
    readonly property bool hasVisibleDisclosure: disclosureGroups.some(group => group && group.menuVisible)
    width: compact ? compactWidth : wideWidth
    height: contentColumn.implicitHeight + Theme.space8
    x: PrintWorkspaceStyle.space12
    y: parent ? Math.max(70, (parent.height - height) / 2) : 70
    z: 10

    Behavior on width {
        NumberAnimation {
            duration: 170
            easing.type: Easing.OutCubic
            onRunningChanged: {
                if (!running && leftPrintToolbar.densityChanging
                        && leftPrintToolbar.compact === leftPrintToolbar.pendingCompact)
                    leftPrintToolbar.densityChanging = false
            }
        }
    }

    function toggleDensity() {
        if (densityChanging)
            return
        pendingCompact = !compact
        ignoredPointer = disclosurePointer
        densityChanging = true
        disclosurePointer = null
        for (const group of disclosureGroups)
            group.closeMenu()
        applyPendingDensity()
    }

    function applyPendingDensity() {
        if (!densityChanging || hasVisibleDisclosure || compact === pendingCompact)
            return
        PrintWorkspaceStyle.setToolbarCompact(pendingCompact)
    }

    onHasVisibleDisclosureChanged: Qt.callLater(leftPrintToolbar.applyPendingDensity)

    component Tool: HoverExpandableButton {
        required property PrintToolbar toolbar

        width: parent.width
        height: 44
        compactPresentation: toolbar.compact
        showGroupLabel: !toolbar.compact && !toolbar.densityChanging
        emphasizeExpanded: true
        disclosureGroup: expandItems.length > 0 ? toolbar : null
        expandDirection: 0
        hoverDelay: 110
        hideDelay: 140
    }

    component Divider: Rectangle {
        x: Theme.space8
        width: parent.width - Theme.space16
        height: 1
        color: Theme.res.dividerStrokeColorDefault
    }

    property var activeDisclosure: null
    property var disclosurePointer: null
    property var ignoredPointer: null

    function updateDisclosurePointer(position) {
        if (densityChanging) {
            ignoredPointer = position
            return
        }
        if (ignoredPointer && position
                && ignoredPointer.x === position.x && ignoredPointer.y === position.y)
            return
        ignoredPointer = null
        disclosurePointer = position
    }

    function activateDisclosure(group) {
        const previous = activeDisclosure
        activeDisclosure = group
        if (previous && previous !== group)
            previous.closeMenu()
    }
    function releaseDisclosure(group) {
        if (activeDisclosure === group)
            activeDisclosure = null
    }

    data: [
        TextMetrics {
            id: switchLabelMetrics
            text: qsTr("Compact")
            font: Typography.body
        },
        // A window-level hover observer sees moves both inside the workspace and
        // on the popup overlay, without taking pointer grabs from either.
        HoverHandler {
            parent: leftPrintToolbar.Window.window ? leftPrintToolbar.Window.window.contentItem : null
            enabled: leftPrintToolbar.visible && leftPrintToolbar.enabled
            blocking: false
            onPointChanged: if (hovered) leftPrintToolbar.updateDisclosurePointer(point.scenePosition)
            onHoveredChanged: leftPrintToolbar.updateDisclosurePointer(hovered ? point.scenePosition : null)
            onEnabledChanged: if (!enabled) leftPrintToolbar.updateDisclosurePointer(null)
        },
        ScrollView {
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            anchors.fill: parent
            anchors.margins: Theme.space4

            Column {
                id: contentColumn
                width: leftPrintToolbar.width - Theme.space8
                spacing: 1

                Column {
                    id: toolbarColumn
                    width: parent.width
                    spacing: 1
                }

                Item {
                    width: contentColumn.width
                    height: 50

                    Divider {
                        y: Theme.space4
                    }

                    IconButton {
                        id: densityButton
                        objectName: leftPrintToolbar.densityButtonName
                        readonly property string hint: leftPrintToolbar.compact
                            ? qsTr("Expand wide toolbar") : qsTr("Collapse to compact toolbar")
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 11
                        width: 38 + (leftPrintToolbar.wideWidth - Theme.space8 - 38) * leftPrintToolbar.wideFraction
                        height: 38
                        focusPolicy: Qt.StrongFocus
                        Accessible.name: hint
                        icon.name: leftPrintToolbar.compact ? FluentIcons.graph_OpenPaneMirrored : FluentIcons.graph_ClosePaneMirrored
                        icon.width: 20
                        icon.height: 20
                        icon.color: SmoothUI.textColor
                        text: !leftPrintToolbar.compact && !leftPrintToolbar.densityChanging ? switchLabelMetrics.text : ""
                        font: Typography.body
                        spacing: Theme.space8
                        padding: Theme.space8
                        SmoothUI.textColor: SmoothUI.theme.res.textFillColorSecondary
                        backgroundColor: hovered ? SmoothUI.theme.res.controlFillColorTertiary
                                                 : SmoothUI.theme.res.controlFillColorSecondary
                        contentItem: IconLabel {
                            alignment: Qt.AlignHCenter | Qt.AlignVCenter
                            icon: densityButton.icon
                            text: densityButton.text
                            font: densityButton.font
                            spacing: densityButton.spacing
                            color: densityButton.SmoothUI.textColor
                            elideWidth: Math.max(1, width - densityButton.icon.width - spacing)
                        }
                        Rectangle {
                            parent: densityButton.background
                            anchors.fill: parent
                            radius: densityButton.radius
                            color: "transparent"
                            border.color: densityButton.SmoothUI.theme.res.controlStrokeColorDefault
                            opacity: 1 - leftPrintToolbar.wideFraction
                            z: 1
                        }
                        onClicked: leftPrintToolbar.toggleDensity()
                        ToolTip {
                            visible: densityButton.hovered && !leftPrintToolbar.densityChanging
                            text: densityButton.hint
                            delay: 300
                        }
                    }
                }
            }
        }
    ]
}
