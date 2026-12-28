import QtQuick
import GeoPlatform 1.0

AppPopup {
    id: popup

    property string detailTitle: ""
    property bool detailModal: false
    property bool singleColumnLayout: true
    property Item focusReturnTarget: null
    readonly property alias settingsPage: detailLoader.item
    readonly property alias showingDetails: body.showingDetails
    readonly property alias closing: body.closing

    // Optional companion page supplied by the caller. It keeps its own model,
    // actions and focus target when the shared popup changes pages.
    property alias quickContent: quickPage.data
    property string quickTitle: ""
    property real quickWidth: 0
    property real quickHeight: 0
    property bool returnToQuickEnabled: false
    signal returnToQuickRequested()

    readonly property bool motionDetails: showingDetails && singleColumnLayout
    readonly property bool animateGeometry: visible && !body.stableDetailGeometry

    centerHorizontally: showingDetails || !popupAnchor
    modal: showingDetails && detailModal
    accentHeader: showingDetails
    preferredWidth: showingDetails ? PrintWorkspaceStyle.slicingSettingsPopoverWidth : quickWidth
    preferredHeight: showingDetails ? PrintWorkspaceStyle.slicingSettingsPopoverHeight : quickHeight
    title: showingDetails ? detailTitle : quickTitle
    showBack: showingDetails
    windowEscapeEnabled: true
    windowEscapeOnlyOutsideFocus: true

    function prepareDetails() {
        detailLoader.active = true
        return detailLoader.item
    }

    function showDetails(restoreFocus, settingKey) {
        const page = prepareDetails()
        if (!page)
            return false
        const openingPopup = !visible || closing
        body.restoreFocus = restoreFocus || null
        if (singleColumnLayout) {
            body.stableDetailGeometry = true
            detailReveal.stop()
            detailLoader.revealOpacity = openingPopup ? 1 : 0
            detailOffset.y = -8
        }
        body.showingDetails = true
        if (singleColumnLayout)
            reposition()
        if (openingPopup)
            open()
        if (singleColumnLayout)
            detailReveal.restart()
        Qt.callLater(function() {
            if (popup.visible && !popup.closing && popup.showingDetails && popup.settingsPage === page) {
                page.forceActiveFocus()
                if (settingKey)
                    page.focusSetting(settingKey)
            }
        })
        return true
    }

    function showQuick() {
        detailReveal.stop()
        detailOffset.y = 0
        body.showingDetails = false
        if (!visible)
            open()
    }

    onBackRequested: {
        if (returnToQuickEnabled)
            returnToQuickRequested()
        else
            close()
    }
    enter: Transition {
        enabled: popup.motionDetails
        NumberAnimation {
            property: "opacity"
            from: 0
            to: 1
            duration: body.enterDuration
            easing.type: Easing.OutCubic
        }
    }
    exit: Transition {
        enabled: popup.motionDetails
        NumberAnimation { property: "opacity"; to: 0; duration: 120; easing.type: Easing.InCubic }
    }
    onAboutToShow: body.closing = false
    onAboutToHide: body.closing = true
    onOpened: Qt.callLater(function() {
        if (popup.opened && !popup.showingDetails)
            body.forceActiveFocus(Qt.PopupFocusReason)
    })
    onClosed: {
        body.closing = false
        detailReveal.stop()
        detailOffset.y = 0
        if (body.stableDetailGeometry)
            opacity = 1
        body.showingDetails = false
        body.stableDetailGeometry = false
        const restore = body.restoreFocus
        body.restoreFocus = null
        if (focusReturnTarget)
            focusReturnTarget.forceActiveFocus()
        if (restore)
            Qt.callLater(restore)
    }

    Behavior on width {
        enabled: popup.animateGeometry
        NumberAnimation { duration: PrintWorkspaceStyle.settingsTransitionDuration; easing.type: Easing.OutCubic }
    }
    Behavior on height {
        enabled: popup.animateGeometry
        NumberAnimation { duration: PrintWorkspaceStyle.settingsTransitionDuration; easing.type: Easing.OutCubic }
    }
    Behavior on x {
        enabled: popup.animateGeometry
        NumberAnimation { duration: PrintWorkspaceStyle.settingsTransitionDuration; easing.type: Easing.OutCubic }
    }
    Behavior on y {
        enabled: popup.animateGeometry
        NumberAnimation { duration: PrintWorkspaceStyle.settingsTransitionDuration; easing.type: Easing.OutCubic }
    }

    Item {
        id: body
        anchors.fill: parent
        focus: true

        readonly property int enterDuration: 170
        property bool showingDetails: false
        property bool closing: false
        // Keep the anchored rectangle stable until the detail session closes,
        // including a return to the already open companion page.
        property bool stableDetailGeometry: false
        property var restoreFocus: null

        Item {
            id: quickPage
            x: popup.showingDetails ? -24 : 0
            width: parent.width
            height: parent.height
            opacity: popup.showingDetails ? 0 : 1
            visible: (!body.stableDetailGeometry || !popup.showingDetails) && opacity > 0.001
            enabled: !popup.showingDetails

            Behavior on x {
                enabled: !body.stableDetailGeometry
                NumberAnimation { duration: PrintWorkspaceStyle.settingsTransitionDuration; easing.type: Easing.OutCubic }
            }
            Behavior on opacity {
                enabled: !body.stableDetailGeometry
                NumberAnimation {
                    duration: PrintWorkspaceStyle.settingsTransitionDuration - 40
                    easing.type: Easing.OutCubic
                }
            }
        }

        Loader {
            id: detailLoader
            property real revealOpacity: 1
            active: false
            x: body.stableDetailGeometry || popup.showingDetails ? 0 : 24
            width: parent.width
            height: parent.height
            opacity: popup.showingDetails ? (popup.motionDetails ? revealOpacity : 1) : 0
            visible: opacity > 0.001
            enabled: popup.showingDetails
            transform: Translate { id: detailOffset }

            sourceComponent: SlicingSettingsContent {
                embedded: true
                singleColumnDetail: popup.singleColumnLayout
                onCloseRequested: popup.close()
            }

            Behavior on x {
                enabled: !body.stableDetailGeometry
                NumberAnimation { duration: PrintWorkspaceStyle.settingsTransitionDuration; easing.type: Easing.OutCubic }
            }
            Behavior on opacity {
                enabled: !body.stableDetailGeometry
                NumberAnimation {
                    duration: PrintWorkspaceStyle.settingsTransitionDuration - 40
                    easing.type: Easing.OutCubic
                }
            }
        }

        ParallelAnimation {
            id: detailReveal
            NumberAnimation {
                target: detailOffset
                property: "y"
                to: 0
                duration: body.enterDuration
                easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: detailLoader
                property: "revealOpacity"
                to: 1
                duration: body.enterDuration
                easing.type: Easing.OutCubic
            }
        }
    }
}
