import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform

Item {
    id: root
    SmoothUI.theme: Theme.of(root)

    // 公共属性
    property alias icon: mainButton.icon
    property alias checked: mainButton.checked
    property alias buttonObjectName: mainButton.objectName
    signal clicked()
    property string tooltip: ""
    property string groupLabel: ""
    property bool compactPresentation: false
    property bool showGroupLabel: !compactPresentation
    readonly property bool menuVisible: expandPopup.visible
    property var disclosureGroup: null
    readonly property bool connectedMenu: disclosureGroup !== null && expandDirection === 0
    readonly property bool disclosureOpen: connectedMenu ? popupRequested : menuVisible

    // While exiting, the popup remains visible but its actions are no longer available.
    property bool popupRequested: false
    property bool hoverClosing: false
    property real revealProgress: 0

    // 展开窗口的配置
    property var expandItems: []  // 展开项列表: [{icon, text, action, enabled, shortcut}]
    property int expandDirection: 0  // 0=右, 1=下, 2=左, 3=上
    property int hoverDelay: 300     // hover延迟毫秒
    property int hideDelay: 500      // 隐藏延迟毫秒
    function guideState() {
        return { opened: connectedMenu ? popupRequested : expandPopup.visible }
    }
    function restoreGuideState(state) {
        if (state.opened)
            openMenu(false)
        else
            closeMenu()
    }

    function openMenu(takeFocus) {
        if (!enabled || !visible || expandItems.length === 0
                || (connectedMenu && disclosureGroup.densityChanging))
            return
        if (connectedMenu) {
            disclosureGroup.activateDisclosure(root)
            hoverClosing = false
            popupRequested = true
            hideTimer.stop()
            showTimer.stop()
        }
        expandPopup.open()
        if (takeFocus)
            expandPopup.forceActiveFocus()
    }

    function closeMenu(fromHover) {
        if (connectedMenu) {
            showTimer.stop()
            hideTimer.stop()
            hoverClosing = fromHover === true
        }
        expandPopup.close()
    }

    onVisibleChanged: {
        if (connectedMenu && !visible && expandPopup)
            closeMenu()
    }

    implicitWidth: groupLabel.length > 0
        ? Math.ceil(groupLabelMetrics.advanceWidth) + mainButton.icon.width
          + mainButton.spacing + Theme.space8 * 2 + indicator.width + Theme.space4
        : PrintWorkspaceStyle.toolbarButtonSize
    implicitHeight: PrintWorkspaceStyle.toolbarButtonSize

    TextMetrics {
        id: groupLabelMetrics
        text: root.groupLabel
        font: Typography.bodyLarge
    }

    // 主按钮
    IconButton {
        id: mainButton
        readonly property real groupSidePadding: Math.max(text.length > 0 ? Theme.space8 : 0,
            (width - icon.width - (text.length > 0
                ? spacing + Math.ceil(groupLabelMetrics.advanceWidth) : 0)
                - (indicator.visible ? indicator.width + Theme.space4 : 0)) / 2)
        objectName: root.objectName.length > 0 ? root.objectName + ".button" : ""
        anchors.fill: parent
        implicitWidth: root.groupLabel.length > 0 ? root.implicitWidth
            : Math.max(implicitBackgroundWidth + leftInset + rightInset,
                       implicitContentWidth + leftPadding + rightPadding)
        hoverEnabled: true
        highlighted: enabled && checked
        readonly property bool disclosureEmphasis: enabled && !highlighted && root.expandItems.length > 0
            && (root.isButtonHovered || root.disclosureOpen || down)
        readonly property bool disclosureGradient: disclosureEmphasis && Theme.gradientEnabledFor(mainButton)
        readonly property var disclosureStops: disclosureGradient
            ? accentColor.gradientStopsFor(SmoothUI.dark, true, down) : []
        backgroundColor: !enabled ? "transparent"
            : disclosureEmphasis ? (down ? accentColor.tertiaryBrushFor(SmoothUI.dark)
                                        : accentColor.secondaryBrushFor(SmoothUI.dark))
            : down ? SmoothUI.theme.res.subtleFillColorTertiary
            : root.isButtonHovered ? SmoothUI.theme.res.subtleFillColorSecondary : "transparent"
        readonly property color disclosureForeground: {
            if (disclosureGradient)
                return accentColor.gradientTextColor
            const fill = Qt.tint(SmoothUI.theme.res.cardBackgroundColor, backgroundColor)
            const luminance = Colors.calculateLuminance(fill) + 0.05
            return Theme.ofDark(luminance / 0.05 >= 1.05 / luminance).textOnAccentFillColorPrimary
        }
        SmoothUI.textColor: !enabled ? SmoothUI.theme.res.textFillColorDisabled
                            : highlighted ? toolSelection.foreground
                            : disclosureEmphasis ? disclosureForeground
                            : SmoothUI.theme.res.textFillColorPrimary
        Accessible.name: root.tooltip
        icon.width: 20
        icon.height: 20
        text: root.showGroupLabel ? root.groupLabel : ""
        font: root.groupLabel.length > 0 ? Typography.bodyLarge : Typography.body
        spacing: root.groupLabel.length > 0 ? Theme.space8 : Theme.contentSpacing
        leftPadding: root.groupLabel.length > 0 ? groupSidePadding : horizontalPadding
        rightPadding: indicator.visible ? indicator.anchors.rightMargin + indicator.width + Theme.space4
            : leftPadding

        contentItem: IconLabel {
            id: buttonLabel
            spacing: mainButton.spacing
            mirrored: mainButton.iconMirrored
            alignment: Qt.AlignVCenter | (root.groupLabel.length > 0 ? Qt.AlignLeft : Qt.AlignHCenter)
            display: mainButton.display
            icon: mainButton.icon
            text: mainButton.text
            font: mainButton.font
            color: mainButton.SmoothUI.textColor
            iconFamily: mainButton.SmoothUI.iconFamily
            elideWidth: root.groupLabel.length > 0
                ? Math.max(1, width - mainButton.icon.width - spacing) : 0
        }

        background: FocusItem {
            implicitWidth: Theme.iconButtonSize
            implicitHeight: Theme.iconButtonSize
            target: mainButton
            radius: mainButton.radius

            Rectangle {
                anchors.fill: parent
                radius: mainButton.radius
                visible: !mainButton.highlighted
                color: mainButton.backgroundColor
                gradient: mainButton.disclosureGradient ? disclosureFill : null
                Gradient {
                    id: disclosureFill
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: mainButton.disclosureStops[0] ?? "transparent" }
                    GradientStop { position: 0.4; color: mainButton.disclosureStops[1] ?? "transparent" }
                    GradientStop { position: 1; color: mainButton.disclosureStops[2] ?? "transparent" }
                }
            }
            ToolSelection {
                id: toolSelection
                anchors.fill: parent
                target: mainButton
                indicatorBounds: {
                    const content = buttonLabel.displayedContentBounds
                    return Qt.rect(buttonLabel.x + content.x, 0, content.width, 0)
                }
            }
        }

        // Keep explicit activation available for keyboard and touch input.
        onClicked: {
            if (root.expandItems.length > 0)
                root.openMenu(true)
            else
                root.clicked()
        }

        Icon {
            id: indicator
            objectName: root.objectName.length > 0 ? root.objectName + ".indicator" : ""
            anchors.right: parent.right
            anchors.rightMargin: root.groupLabel.length > 0 ? mainButton.groupSidePadding : 3
            anchors.verticalCenter: parent.verticalCenter
            width: 8
            height: 8
            visible: root.expandItems.length > 0
            // Keep the disclosure glyph stationary while the popup animates.
            source: {
                switch (root.expandDirection) {
                    case 1: return FluentIcons.graph_ChevronDownSmall
                    case 2: return FluentIcons.graph_ChevronLeftSmall
                    case 3: return FluentIcons.graph_ChevronUpSmall
                    default: return FluentIcons.graph_ChevronRightSmall
                }
            }
            color: !mainButton.enabled
                ? mainButton.SmoothUI.theme.res.textFillColorDisabled
                : mainButton.highlighted || mainButton.disclosureEmphasis ? mainButton.SmoothUI.textColor
                : mainButton.SmoothUI.theme.res.textFillColorSecondary
        }

        HoverHandler {
            id: buttonHover
            enabled: root.connectedMenu && root.enabled
            blocking: false
        }

        // 工具提示
        ToolTip {
            visible: (root.expandItems.length === 0 ? mainButton.hovered : root.isButtonHovered)
                     && root.tooltip !== ""
                     && (root.compactPresentation || !expandPopup.visible)
            text: root.tooltip
            x: root.compactPresentation ? mainButton.width + 6 : (mainButton.width - implicitWidth) / 2
            delay: root.compactPresentation ? 130 : 1000
        }
    }

    component ToolSelection: AccentDecoration {
        required property var target
        SmoothUI.dark: target.SmoothUI.dark
        accentColor: target.SmoothUI.theme.accentColor
        // UnderlinedTab supplies the short solid mark when the gradient is off.
        role: AccentDecoration.UnderlinedTab
        selected: target.enabled && target.highlighted
        visible: selected
        radius: target.SmoothUI.radius
        selectedFill: Qt.alpha(solidSelectedForeground, 0.14)

        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            color: target.SmoothUI.theme.res.subtleFillColorTertiary
            visible: target.enabled && target.down
        }
    }

    // 状态标记
    function containsPointer(item) {
        const position = disclosureGroup ? disclosureGroup.disclosurePointer : null
        if (!position || !item || !item.visible)
            return false
        const local = item.mapFromItem(null, position.x, position.y)
        return local.x >= 0 && local.y >= 0 && local.x < item.width && local.y < item.height
    }

    readonly property bool isButtonHovered: enabled && (connectedMenu
        ? !disclosureGroup.densityChanging && buttonHover.hovered && containsPointer(mainButton)
        : mainButton.hovered)
    readonly property bool isPanelHovered: connectedMenu && expandPopup.visible
        && containsPointer(expandPopup.contentItem ? expandPopup.contentItem.parent : null)

    // Reversing a popup transition changes the popup item itself. Defer the
    // reversal until the current hover binding has finished evaluating.
    function reopenAfterHoverExit() {
        if (connectedMenu && hoverClosing && !disclosureGroup.activeDisclosure
                && (isButtonHovered || isPanelHovered))
            openMenu(false)
    }

    onIsButtonHoveredChanged: {
        if (!enabled || expandItems.length === 0)
            return
        if (isButtonHovered) {
            hideTimer.stop()
            if (connectedMenu && hoverClosing && !disclosureGroup.activeDisclosure)
                Qt.callLater(root.reopenAfterHoverExit)
            else if (!connectedMenu || !popupRequested)
                showTimer.restart()
        } else {
            showTimer.stop()
            if (!connectedMenu || (popupRequested && !isPanelHovered))
                hideTimer.restart()
        }
    }

    onIsPanelHoveredChanged: {
        if (isPanelHovered) {
            if (popupRequested)
                hideTimer.stop()
            else if (hoverClosing && !disclosureGroup.activeDisclosure)
                Qt.callLater(root.reopenAfterHoverExit)
        } else if (popupRequested && !isButtonHovered) {
            hideTimer.restart()
        }
    }

    property bool isPopupHovered: false
    property int hoverCount: 0  // 记录有多少个按钮正在被 hover

    onEnabledChanged: {
        if (!enabled) {
            if (showTimer) showTimer.stop()
            if (hideTimer) hideTimer.stop()
            isPopupHovered = false
            hoverCount = 0
            if (expandPopup) root.closeMenu()
        }
    }

    // 显示计时器
    Timer {
        id: showTimer
        interval: root.hoverDelay
        onTriggered: {
            if (root.isButtonHovered)
                root.openMenu(false)
        }
    }

    // 隐藏计时器
    Timer {
        id: hideTimer
        interval: root.hideDelay
        onTriggered: {
            // 只有在两个区域都不悬停时才关闭
            if (!root.isButtonHovered
                    && !(root.connectedMenu ? root.isPanelHovered : root.isPopupHovered))
                root.closeMenu(true)
        }
    }

    // 展开弹窗
    Popup {
        id: expandPopup
        objectName: root.objectName ? root.objectName + ".popup" : ""

        parent: root
        SmoothUI.dark: root.SmoothUI.dark
        SmoothUI.primaryColor: root.SmoothUI.primaryColor
        padding: PrintWorkspaceStyle.space4
        // Keep the six-pixel gap transparent but inside the popup hit area.
        // The button and panel retain their own rounded backgrounds.
        leftPadding: padding + (root.connectedMenu ? 6 : 0)
        leftInset: root.connectedMenu ? 6 : 0
        modal: false
        focus: false
        // The connected disclosure button is the popup parent. A press on it
        // must reach the button without dismissing the popup before release.
        closePolicy: Popup.CloseOnEscape | (root.connectedMenu
            ? Popup.CloseOnPressOutsideParent : Popup.CloseOnPressOutside)

        onAboutToHide: {
            if (root.connectedMenu) {
                root.popupRequested = false
                showTimer.stop()
                hideTimer.stop()
                if (!root.hoverClosing && root.disclosureGroup.activeDisclosure === root)
                    root.disclosureGroup.disclosurePointer = null
                root.disclosureGroup.releaseDisclosure(root)
            }
        }

        onClosed: {
            root.isPopupHovered = false
            root.hoverCount = 0
            root.hoverClosing = false
        }

        // 根据方向计算位置
        x: {
            switch (root.expandDirection) {
                case 0: return root.width + (root.connectedMenu ? 0 : 6)
                case 2: return -width - 6
                default: return 0                // 上下
            }
        }

        y: {
            switch (root.expandDirection) {
                case 1: return root.height + 6
                case 3: return -height - 6
                default: return 0                // 左右
            }
        }

        background: PopoverSurface {
            opacity: root.connectedMenu ? root.revealProgress : 1
            transform: Translate {
                x: root.connectedMenu ? -8 * (1 - root.revealProgress) : 0
            }

            // Legacy callers retain their original hover behaviour.
            MouseArea {
                anchors.fill: parent
                enabled: !root.connectedMenu
                hoverEnabled: enabled
                onEntered: {
                    if (!root.enabled) return
                    root.isPopupHovered = true
                    hideTimer.stop()
                }
                onExited: {
                    if (!root.enabled) return
                    // 只有在所有区域都不 hover 时才关闭
                    if (root.hoverCount <= 0 && !root.isButtonHovered) {
                        root.isPopupHovered = false
                        hideTimer.start()
                    }
                }
            }
        }

        // 内容区域
        contentItem: Item {
            objectName: root.objectName.length > 0 ? root.objectName + ".menu" : ""
            implicitWidth: column.implicitWidth
            implicitHeight: column.implicitHeight
            enabled: !root.connectedMenu || root.popupRequested
            opacity: root.connectedMenu ? root.revealProgress : 1
            transform: Translate {
                x: root.connectedMenu ? -8 * (1 - root.revealProgress) : 0
            }

            ColumnLayout {
                id: column
                anchors.fill: parent
                spacing: 2

                Repeater {
                    model: root.expandItems

                    delegate: ItemDelegate {
                        id: expandItemButton
                        objectName: itemData.targetName || ""
                        Layout.fillWidth: true
                        Layout.preferredHeight: itemData.rowHeight || PrintWorkspaceStyle.popoverRowHeight
                        Layout.minimumWidth: 136
                        Layout.maximumWidth: 232

                        property var itemData: modelData

                        enabled: root.enabled && (itemData.enabled !== undefined ? itemData.enabled : true)
                        highlighted: enabled && itemData.active === true
                        hoverEnabled: true
                        readonly property color foreground: highlighted ? rowSelection.foreground : SmoothUI.textColor

                        background: FocusItem {
                            implicitWidth: Theme.controlHeight
                            implicitHeight: Theme.controlHeight
                            target: expandItemButton

                            Rectangle {
                                anchors.fill: parent
                                radius: expandItemButton.SmoothUI.radius
                                visible: !expandItemButton.highlighted
                                color: Theme.uncheckedInputColor(expandItemButton, true, true,
                                                                 expandItemButton.SmoothUI.dark)
                            }
                            ToolSelection {
                                id: rowSelection
                                anchors.fill: parent
                                target: expandItemButton
                                indicatorBounds: {
                                    const width = Math.min(rowLabel.width, rowLabel.contentWidth)
                                    const offset = rowLabel.effectiveHorizontalAlignment === Text.AlignRight
                                        ? rowLabel.width - width : 0
                                    return Qt.rect(rowContent.x + rowLabel.x + offset, 0, width, 0)
                                }
                            }
                        }

                        // 使用计数器来跟踪 hover 状态
                        onHoveredChanged: {
                            if (!root.enabled || root.connectedMenu) return
                            if (hovered) {
                                root.hoverCount++
                                root.isPopupHovered = true
                                hideTimer.stop()
                            } else {
                                root.hoverCount--
                                // 只有当所有按钮都不被 hover 时，才启动隐藏计时器
                                if (root.hoverCount <= 0) {
                                    root.hoverCount = 0
                                    root.isPopupHovered = false
                                    if (!root.isButtonHovered) {
                                        hideTimer.start()
                                    }
                                }
                            }
                        }

                        contentItem: RowLayout {
                            id: rowContent
                            spacing: 8

                            // 图标
                            Icon {
                                Layout.preferredWidth: itemData.iconSize || 16
                                Layout.preferredHeight: itemData.iconSize || 16
                                source: itemData.icon || ""
                                color: expandItemButton.foreground
                            }

                            // 文字
                            Label {
                                id: rowLabel
                                Layout.fillWidth: true
                                text: itemData.text || ""
                                font: Typography.body
                                color: expandItemButton.foreground
                                elide: Text.ElideRight
                            }

                            // 快捷键
                            Label {
                                visible: itemData.shortcut !== undefined
                                text: itemData.shortcut || ""
                                font: Typography.caption
                                color: expandItemButton.enabled
                                       ? expandItemButton.SmoothUI.theme.res.textFillColorSecondary
                                       : expandItemButton.SmoothUI.theme.res.textFillColorDisabled
                            }
                        }

                        onClicked: {
                            root.closeMenu()
                            if (itemData.action && typeof itemData.action === "function") {
                                itemData.action()
                            }
                        }

                        // 工具提示
                        ToolTip {
                            visible: parent.hovered && !!itemData.tooltip
                            text: itemData.tooltip || ""
                            delay: 1000
                        }
                    }
                }
            }
        }

        // 进入/退出动画
        enter: Transition {
            ParallelAnimation {
                NumberAnimation {
                    property: "opacity"
                    from: root.connectedMenu ? 1 : 0
                    to: 1
                    duration: root.connectedMenu ? 0 : 120
                    easing.type: Easing.OutQuart
                }
                NumberAnimation {
                    target: root
                    property: "revealProgress"
                    to: 1
                    duration: root.connectedMenu ? 160 : 0
                    easing.type: Easing.OutCubic
                }
            }
        }

        exit: Transition {
            ParallelAnimation {
                NumberAnimation {
                    property: "opacity"
                    from: 1
                    to: root.connectedMenu ? 1 : 0
                    duration: root.connectedMenu ? 0 : 100
                    easing.type: Easing.InQuart
                }
                NumberAnimation {
                    target: root
                    property: "revealProgress"
                    to: 0
                    duration: root.connectedMenu ? 120 : 0
                    easing.type: Easing.InCubic
                }
            }
        }

    }
}
