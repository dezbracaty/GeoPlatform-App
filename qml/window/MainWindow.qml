import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0
import Render 1.0
import "../components"

FramelessWindow {
    id: window
    objectName: "geoplatform.main"
    property int notificationRestoreVisibility: Window.Windowed
    onVisibilityChanged: {
        if (visibility === Window.Windowed || visibility === Window.Maximized || visibility === Window.FullScreen)
            notificationRestoreVisibility = visibility
    }
    property alias infoBarManager: infobar_manager
    readonly property var journalService: AppInfo.journalService
    readonly property bool journalSessionActive: !!journalService
                                                  && (journalService.recording || journalService.replaying)
    // Set by the shared screenshot grabber only while reading a Journal frame.
    property bool journalScreenshotFrame: false
    visible: false
    framelessHelper.addAppBarHeight: false
    flags: Qt.Window | ((Qt.platform.os === "osx" || StartupState.precomposeMainWindow)
                        && StartupState.backgroundReplay
                        ? Qt.WindowDoesNotAcceptFocus : 0)
    title: qsTr(Application.displayName)
    // On macOS and Windows, reserve the title row above navigation/AI.
    // Keep the native window integration and drag target in the AppBar.
    fitsAppBarWindows: Qt.platform.os !== "windows" && Qt.platform.os !== "osx"
    launchMode: WindowType.SingleInstance
    windowEffect: Global.windowEffect
    autoDestroy: false
    
    appBar: AppBar {
        implicitHeight: window.fitsAppBarWindows ? 48 : 30
        windowIcon: Item {}
        actionsOnLeft: Qt.platform.os === "windows"
        action: RowLayout {
            IconButton {
                id: btn_restart_qml
                implicitWidth: 46
                padding: 0
                radius: 0
                icon.width: 14
                icon.height: 14
                icon.name: FluentIcons.graph_Sync
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Restart QML Engine")
                ToolTip.delay: Theme.tooltipDelay
                onClicked: {
                    // Show confirmation before restarting
                    infobar_manager.showInfo(qsTr("Restarting QML Engine..."))
                    // Add a small delay before restart
                    Qt.callLater(function() {
                        ApplicationHelper.restartQmlEngine()
                    })
                }
            }
            IconButton {
                id: btn_dark
                implicitWidth: 46
                padding: 0
                radius: 0
                icon.width: 14
                icon.height: 14
                icon.name: Theme.dark ? FluentIcons.graph_Brightness : FluentIcons.graph_QuietHours
                ToolTip.visible: hovered
                ToolTip.text: Theme.dark ? qsTr("Light") : qsTr("Dark")
                ToolTip.delay: Theme.tooltipDelay
                onClicked: handleDarkChanged(this)
            }
            IconButton {
                id: btn_stick_on_top
                implicitWidth: 46
                padding: 0
                radius: 0
                icon.width: 14
                icon.height: 14
                icon.name: FluentIcons.graph_Pinned
                icon.color: window.topmost ? Theme.accentColor.defaultBrushFor() : this.SmoothUI.textColor
                ToolTip.visible: hovered
                ToolTip.text: window.topmost ? qsTr("Sticky on Top cancelled") : qsTr("Sticky on Top")
                ToolTip.delay: Theme.tooltipDelay
                onClicked: {
                    window.topmost = !window.topmost
                }
            }
            IconLabel {
                objectName: "journal.status"
                visible: !!window.journalService && window.journalService.recording
                Layout.alignment: Qt.AlignVCenter
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                spacing: 6
                font: Typography.caption
                text: qsTr("Journal recording")
                icon.name: FluentIcons.graph_Record
                icon.color: Theme.res.systemFillColorCritical
            }
        }
        IconLabel {
            objectName: "journal.replayStatus"
            visible: !!window.journalService && window.journalService.replaying
            anchors.horizontalCenter: parent.horizontalCenter
            // AppBar puts its title and window controls in the top 30 pixels.
            y: (30 - height) / 2
            spacing: 6
            font: Typography.caption
            text: TutorialPlayback ? qsTr("Demonstration playing") : qsTr("Journal replaying — please do not interact")
            icon.name: FluentIcons.graph_Play
            icon.color: Theme.accentColor.defaultBrushFor()
        }
    }
    
    initialItem: "qrc:/qt/qml/GeoPlatform/qml/window/MainScreen.qml"
    
    onNewInit: (argument) => {
        if (argument.type === 0) {
            dialog_program_already.argsText = argument.args
            dialog_program_already.open()
        }
    }
    
    onCloseListener: function(event) {
        event.accepted = false
        if (ExternalOpenService.tutorialPlaybackInProgress)
            return
        if (ExternalOpenService.tutorialCompletionScreenEnabled)
            ExternalOpenService.closeTutorialPlayback()
        else if (!StartupState.ready)
            StartupState.requestExit()
        else if (!dialog_close.visible)
            dialog_close.open()
    }

    Shortcut {
        enabled: Qt.platform.os !== "osx" && StartupState.ready
        sequence: "Ctrl+Q"
        context: Qt.ApplicationShortcut
        onActivated: window.close()
    }
    
    Component.onCompleted: {
        StartupState.attachMainWindow(window)
    }
    
    // Platforms using the original visible-window handoff retain its cover.
    Loader {
        parent: window.contentItem
        anchors.fill: parent
        z: 100000
        active: !StartupState.precomposeMainWindow
        focus: active && !StartupState.ready
        sourceComponent: WorkspaceLoadingFrame {
            id: startupCover
            objectName: "geoplatform.startup.mainCover"
            ItemLifecycle { item: startupCover }
            anchors.fill: parent
            visible: !StartupState.ready || startupReveal.running
            armed: !StartupState.ready
            color: startupContent.backgroundColor
            opacity: 0
            state: StartupState.ready ? "ready" : "waiting"
            states: [
                State { name: "waiting"; PropertyChanges { target: startupCover; opacity: 1 } },
                State { name: "ready" }
            ]
            transitions: Transition {
                id: startupReveal
                from: "waiting"
                to: "ready"
                enabled: window.active || StartupState.backgroundReplay
                OpacityAnimator { target: startupCover; duration: 120; easing.type: Easing.OutCubic }
            }
            onFramePresented: StartupState.mainLoadingFramePresented()

            MouseArea {
                anchors.fill: parent
                enabled: !StartupState.ready
                acceptedButtons: Qt.AllButtons
                hoverEnabled: true
                preventStealing: true
                onWheel: function(event) { event.accepted = true }
            }
            StartupLoadingContent {
                id: startupContent
                readonly property rect splash: StartupState.splashGeometry
                readonly property point panelCenter: {
                    if (splash.width <= 0 || splash.height <= 0)
                        return Qt.point(startupCover.width / 2, startupCover.height / 2)
                    // Track main-window movement and map through the client area,
                    // including any native title bar offset.
                    const origin = startupCover.mapFromGlobal(window.x, window.y)
                    return Qt.point(origin.x + splash.x - window.x + splash.width / 2,
                                    origin.y + splash.y - window.y + splash.height / 2)
                }
                width: Math.min(startupCover.width, splash.width > 0 ? splash.width : implicitWidth)
                height: Math.min(startupCover.height, splash.height > 0 ? splash.height : implicitHeight)
                x: Math.round(Math.max(0, Math.min(startupCover.width - width, panelCenter.x - width / 2)))
                y: Math.round(Math.max(0, Math.min(startupCover.height - height, panelCenter.y - height / 2)))
                enabled: !StartupState.ready
                animating: startupCover.visible && StartupState.mainLoadingPresented
                           && (!StartupState.replayMode || window.active || StartupState.backgroundReplay)
                           && window.visibility !== Window.Minimized
            }
        }
    }

    InfoBarManager {
        id: infobar_manager
        target: infobar_layer
        messageMaximumWidth: 380
    }

    Rectangle {
        id: tutorialPlaybackCover
        objectName: "geoplatform.tutorial.parentLock"
        parent: window.contentItem
        anchors.fill: parent
        // The guide stays open beneath this cover so its current page is preserved.
        z: Math.max(100002, (Overlay.overlay?.z ?? 0) + 1)
        visible: ExternalOpenService.tutorialPlaybackInProgress
        color: "#660d1624"
        Component.onCompleted: window.framelessHelper.setHitTestVisible(tutorialPlaybackCover)

        IconLabel {
            anchors.centerIn: parent
            spacing: 8
            font: Typography.subtitle
            color: "white"
            text: qsTr("Tutorial playing")
            icon.name: FluentIcons.graph_Play
            icon.color: "white"
        }
    }

    Binding {
        target: window.framelessHelper
        property: "fixSize"
        value: true
        when: tutorialPlaybackCover.visible
    }

    Binding {
        target: window.framelessHelper
        property: "buttonMaximized"
        value: null
        when: tutorialPlaybackCover.visible
    }

    Loader {
        id: tutorialCompletion
        parent: window.contentItem
        anchors.fill: parent
        z: tutorialPlaybackCover.z
        active: false
        visible: active
        focus: active
        sourceComponent: JournalTutorialCompletion {
            onDismissed: Qt.callLater(function() { ExternalOpenService.closeTutorialPlayback() })
        }
        onLoaded: {
            const mask = item as JournalTutorialCompletion
            // A click on the covered title area must reach the mask as well.
            window.framelessHelper.setHitTestVisible(mask)
            window.framelessHelper.buttonMaximized = null
            window.framelessHelper.fixSize = true
            ExternalOpenService.registerTutorialCompletionInput(mask)
            mask.forceActiveFocus()
        }
    }

    Connections {
        target: ExternalOpenService
        function onTutorialPlaybackCompleted() {
            tutorialCompletion.active = true
        }
    }

    Connections {
        target: window.journalService
        function onRecordingChanged() {
            if (!window.journalService.recording) {
                infobar_manager.showInfo(qsTr("Journal recording stopped"), 3000)
            }
        }
        function onReplayingChanged() {
            if (!window.journalService.replaying && !ExternalOpenService.tutorialCompletionScreenEnabled) {
                infobar_manager.showInfo(TutorialPlayback ? qsTr("Demonstration ended") : qsTr("Journal replay ended"), 3000)
            }
        }
    }

    NotificationOverlay {
        id: notification_overlay
        objectName: "geoplatform.notificationOverlay"
        // Parameter editing uses a modal Popup on the Controls overlay. Keep
        // rejection messages visible above that popup, not behind its content.
        parent: Overlay.overlay
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.rightMargin: 16
        // Keep the notification above the global print command bar.
        anchors.bottomMargin: 96
        z: 1000

        onFiberFillDebugActivated: function(previewToken) {
            if (SlicingPreviewBridge.showFiberFillDiagnostics(previewToken)) {
                ActionManager.triggerAction("environment.switch", { "environment": "preview" })
            } else {
                infobar_manager.showInfo(qsTr("Fiber infill diagnostics"), 3000, qsTr("These slicing results are no longer valid. Please slice again."))
            }
        }

        onSliceConfigurationErrorActivated: function(presetName, message,
                                                     optionKey) {
            dialog_slice_configuration_error.presetName = presetName
            dialog_slice_configuration_error.errorMessage = message
            dialog_slice_configuration_error.optionKey = optionKey
            dialog_slice_configuration_error.open()
        }
    }

    Connections {
        target: SliceSettingsBridge

        function onSettingRejected(key, message) {
            NotificationManager.showWarning(qsTr("Setting not applied"), message)
        }
        function onSelectionSaveFailed(message) {
            NotificationManager.showWarning(qsTr("Slicing selection"), message)
        }
    }

    // Connect to NotificationManager signals
    Connections {
        target: NotificationManager

        function onActivationRequested() {
            if (!StartupState.ready) return
            if (window.visibility === Window.Minimized || window.visibility === Window.Hidden) {
                if (window.notificationRestoreVisibility === Window.Maximized)
                    window.showMaximized()
                else if (window.notificationRestoreVisibility === Window.FullScreen)
                    window.showFullScreen()
                else
                    window.showNormal()
            }
            window.raise()
            window.requestActivate()
        }

        function onFiberFillDebugAvailable(previewToken, rejectedCount) {
            notification_overlay.pushFiberFillDebug(previewToken, rejectedCount)
        }

        function onErrorOccurred(title, message) {
            infobar_manager.showError(title, 5000, message)
        }

        function onWarningOccurred(title, message) {
            notification_overlay.pushWarning(title, message)
        }

        function onInfoOccurred(title, message) {
            infobar_manager.showInfo(title, 3000, message)
        }

        function onSuccessOccurred(title, message) {
            infobar_manager.showSuccess(title, 3000, message)
        }

        function onDialogRequested(title, message, critical) {
            dialog_notification.notificationTitle = title
            dialog_notification.notificationMessage = message
            dialog_notification.isCritical = critical
            dialog_notification.open()
        }

        function onSliceConfigurationErrorRequested(presetName, message, optionKey) {
            notification_overlay.pushSliceConfigurationError(
                        presetName, message, optionKey)
        }

        function onVerificationFailureOccurred(stepNumber, stepDesc, similarity, threshold,
                                              expectedImg, actualImg, diffImg, reportPath) {
            dialog_verification_failure.stepNumber = stepNumber
            dialog_verification_failure.stepDescription = stepDesc
            dialog_verification_failure.similarity = similarity
            dialog_verification_failure.threshold = threshold
            dialog_verification_failure.expectedImage = expectedImg
            dialog_verification_failure.actualImage = actualImg
            dialog_verification_failure.diffImage = diffImg
            dialog_verification_failure.reportPath = reportPath
            dialog_verification_failure.open()
        }
    }
    
    CircularReveal {
        id: reveal
        target: window.contentItem
        anchors.fill: parent
        z: 65535
        onImageChanged: {
            changeDark()
        }
    }
    
    function distance(x1, y1, x2, y2) {
        return Math.sqrt((x1 - x2) * (x1 - x2) + (y1 - y2) * (y1 - y2))
    }
    
    function handleDarkChanged(button) {
        if (reveal.visible === true) {
            return
        }
        var target = window.contentItem
        var pos = button.mapToItem(target, 0, 0)
        var centerX = pos.x + button.width / 2
        var centerY = pos.y + button.height / 2
        var radius = Math.max(
            distance(centerX, centerY, 0, 0),
            distance(centerX, centerY, target.width, 0),
            distance(centerX, centerY, 0, target.height),
            distance(centerX, centerY, target.width, target.height)
        )
        reveal.start(reveal.width, reveal.height, Qt.point(centerX, centerY), radius, Theme.dark)
    }
    
    function changeDark() {
        if (Theme.dark) {
            Theme.darkMode = SmoothUI.Light
        } else {
            Theme.darkMode = SmoothUI.Dark
        }
    }
    
    ContentDialog {
        id: dialog_notification
        property string notificationTitle: ""
        property string notificationMessage: ""
        property bool isCritical: false

        title: notificationTitle
        Column {
            spacing: 20
            anchors.fill: parent
            Label {
                width: 400
                wrapMode: Text.WrapAnywhere
                text: dialog_notification.notificationMessage
            }
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("OK")
                highlighted: dialog_notification.isCritical
                onClicked: {
                    dialog_notification.close()
                }
            }
        }
    }

    ContentDialog {
        id: dialog_close
        title: qsTr("Quit")
        Column {
            spacing: 20
            anchors.fill: parent
            Label {
                width: 300
                wrapMode: Text.WrapAnywhere
                text: qsTr("Are you sure you want to exit the program?")
            }
        }
        footer: DialogButtonBox {
            Button {
                implicitWidth: Math.max(76, implicitContentWidth + leftPadding + rightPadding)
                text: qsTr("Cancel")
                onClicked: {
                    dialog_close.close()
                }
            }
            Button {
                implicitWidth: Math.max(76, implicitContentWidth + leftPadding + rightPadding)
                text: qsTr("Minimize")
                onClicked: {
                    window.hide()
                    dialog_close.close()
                }
            }
            Button {
                implicitWidth: Math.max(76, implicitContentWidth + leftPadding + rightPadding)
                objectName: "window.quit.confirm"
                text: qsTr("Ok")
                highlighted: true
                onClicked: StartupState.requestExit()
            }
        }
    }

    SliceConfigurationErrorDialog {
        id: dialog_slice_configuration_error
    }
    
    ContentDialog {
        id: dialog_program_already
        property string argsText: ""
        title: qsTr("Friendly reminder")
        standardButtons: Dialog.Yes
        Column {
            spacing: 20
            anchors.fill: parent
            Label {
                width: 300
                wrapMode: Text.WrapAnywhere
                text: qsTr("The program is already running. The parameter is ->") + dialog_program_already.argsText
                bottomPadding: 30
            }
        }
    }

    // Load the verification failure dialog component dynamically
    Loader {
        id: dialog_verification_failure_loader
        source: "qrc:/qt/qml/GeoPlatform/qml/dialogs/VerificationFailureDialog.qml"
        active: false
        property int stepNumber: 0
        property string stepDescription: ""
        property real similarity: 0.0
        property real threshold: 0.995
        property string expectedImage: ""
        property string actualImage: ""
        property string diffImage: ""
        property string reportPath: ""

        onLoaded: {
            if (item) {
                item.stepNumber = stepNumber
                item.stepDescription = stepDescription
                item.similarity = similarity
                item.threshold = threshold
                item.expectedImage = expectedImage
                item.actualImage = actualImage
                item.diffImage = diffImage
                item.reportPath = reportPath
            }
        }

        function open() {
            active = true
            if (item) {
                item.open()
            }
        }
    }

    // Create alias for the loader
    property alias dialog_verification_failure: dialog_verification_failure_loader

    Item {
        id: infobar_layer
        objectName: "geoplatform.infoBarOverlay"
        parent: window.contentItem
        anchors.fill: parent
        z: 65535
        visible: children.length > 0
    }
}
