pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform

PanelSurface {
    id: root

    SmoothUI.theme: Theme.of(root)

    property string workspaceName: "normal"
    property Item popupHost: null
    property int objectCount: 0
    property bool hasMultiplePrintBeds: false
    property string activePlateName: ""
    property string activePlateId: ""
    property int activePlatePrintableCount: 0
    property bool deviceMode: false
    property var printerPanel: null
    property bool exporting: false
    property string exportResult: ""
    property bool printerControlOpen: false
    property int previewPlateNumber: 0
    property string previewPlateState: ""
    property bool canSlicePreviewPlate: false

    property alias printerAnchor: deviceStatus

    readonly property int jobState: PrinterService.jobState
    readonly property bool previewMode: workspaceName === "slicing"
    readonly property bool printingMode: PrinterService.printing
    readonly property bool transferringMode: PrinterService.transferState === PrinterService.TransferUploading
    readonly property bool startingMode: PrinterService.transferState === PrinterService.TransferStarting
    readonly property bool pausingMode: jobState === PrinterService.Pausing
    readonly property bool pausedMode: jobState === PrinterService.Paused
    readonly property bool resumingMode: jobState === PrinterService.Resuming
    readonly property bool stoppingMode: jobState === PrinterService.Stopping
    readonly property bool jobCompleted: jobState === PrinterService.Completed
    readonly property bool jobCancelled: jobState === PrinterService.Cancelled
    readonly property bool transferCancelled: PrinterService.transferState === PrinterService.TransferCancelled
    readonly property bool jobFailed: jobState === PrinterService.JobError
    readonly property bool transferUnknown: PrinterService.commandOutcomeUnknown
        || PrinterService.transferState === PrinterService.TransferUnknown
    readonly property bool transferUploaded: PrinterService.transferState === PrinterService.TransferUploaded
    readonly property bool transferFailed: PrinterService.transferState === PrinterService.TransferFailed
    readonly property bool submissionTerminal: PrinterService.jobNoticeIsSubmission
        && (transferFailed || transferUploaded || transferCancelled)
    readonly property bool terminalFailure: submissionTerminal ? transferFailed : jobFailed
    readonly property bool terminalJobVisible:
        !PrinterService.jobNoticeDismissed && (transferUnknown || (!printingMode && !transferringMode && !startingMode
                            && (submissionTerminal || jobCompleted || jobCancelled || jobFailed)))
    readonly property real workflowProgress: transferringMode
        ? PrinterService.transferProgress : PrinterService.printProgress / 100
    readonly property real availableWidth: popupHost ? popupHost.width : width
    readonly property bool narrow: availableWidth < 1360
    readonly property bool splitActions: availableWidth < 960 || (availableWidth < 1120 && modes.width > 150)
    readonly property bool splitSelector: availableWidth < 580
    readonly property bool splitFeedback: availableWidth < 600
    readonly property real startInset: Math.max(16, Math.round((availableWidth - 920) / 2))
    readonly property real contentLimit: availableWidth - startInset - 16 - 20
    readonly property real rowHeight: PrintWorkspaceStyle.controlHeight
    readonly property real rowStep: rowHeight + Theme.space8
    readonly property var candidate: !deviceConnected && printerPanel ? printerPanel.candidate : null
    readonly property bool connecting: connectionState === PrinterService.Connecting
    readonly property bool canChangeDevice: !connecting && !PrinterService.transferBusy && !printingMode
    readonly property bool processing: taskBusy || exporting || SlicingPreviewBridge.isLoading
    // Never attach a retained preview to a different plate in Prepare.
    readonly property bool currentOutputReady: previewReady && !previewDirty && !processing
        && (previewMode || (activePlateId.length > 0 && activePlateId === SlicingPreviewBridge.currentPrintBedId
                           && (previewPlateState === "sliced" || previewPlateState === "file")))
    readonly property bool canExport: previewMode && currentOutputReady
    readonly property bool plateBusy: !deviceMode && processing
    readonly property bool deviceBusy: deviceMode && (transferringMode || startingMode || printingMode)
    readonly property bool addModelMode: !hasMultiplePrintBeds && objectCount === 0
    readonly property string prepareActionText: addModelMode ? qsTr("Add Model")
        : previewDirty ? qsTr("Reslice") : qsTr("Slice Current Plate")
    readonly property bool previewReady: SlicingPreviewBridge.printOutputReady
    readonly property bool previewDirty:
        previewPlateState === "expired"
        || (previewReady && !SlicingPreviewBridge.nativePlateOutput && SliceSettingsBridge.hasPendingReslice)
    readonly property bool sendReady: currentOutputReady && !configurationInvalid
        && PrinterService.canReceiveJob && supportedPreviewFormat.length > 0
    readonly property string supportedPreviewFormat: {
        // Read notify-backed readiness as canExportPrintOutput is an invokable.
        const ready = SlicingPreviewBridge.printOutputReady
        const packageReady = SlicingPreviewBridge.printPackageExportAvailable
        const formats = PrinterService.supportedPrintFormats
        for (let i = 0; i < formats.length; ++i) {
            if ((formats[i] === "gcode" || formats[i] === "gcode-3mf")
                    && ready && SlicingPreviewBridge.canExportPrintOutput(formats[i]))
                return formats[i]
        }
        return ""
    }
    readonly property bool canReslice: !processing && !configurationInvalid && (SlicingPreviewBridge.resliceAvailable || canSlicePreviewPlate)
    readonly property string configurationError: SliceSettingsBridge.configurationError
    readonly property bool configurationInvalid: configurationError.length > 0
    readonly property bool taskBusy: TaskStateNotifier.isBusy
    readonly property real taskProgress: TaskStateNotifier.currentProgress
    readonly property bool playWait: !StartupState.reduceMotion && !!Window.window
        && (Window.window.active || StartupState.backgroundReplay)
    readonly property string taskDescription: TaskStateNotifier.currentDescription
    readonly property int connectionState: PrinterService.connectionState
    readonly property bool deviceConnected: PrinterService.connected
    readonly property bool jobControllable: PrinterService.jobControllable
    readonly property bool submissionNameMode: transferringMode || startingMode
        || (terminalJobVisible && PrinterService.jobNoticeIsSubmission)
    readonly property string currentJobName:
        (submissionNameMode ? PrinterService.submissionDisplayName : PrinterService.jobFileName)
        || qsTr("Print Job")
    signal machinePopupOpening()
    signal printerControlRequested()
    signal addModelRequested()
    signal sliceRequested()
    signal exportRequested(string formatId)
    signal resliceRequested()
    signal printRequested()
    signal pausePrintRequested()
    signal resumePrintRequested()
    signal cancelSubmissionRequested()
    signal checkStatusRequested()
    signal stopPrintRequested()

    function closeMachinePopup() {
        machineSelector.closePopup()
    }

    function openMachineSettings(params) {
        return machineSelector.openSliceSettings(params || {})
    }

    function workflowTitle() {
        if (transferringMode)
            return qsTr("Transferring print job")
        if (startingMode)
            return qsTr("Starting print")
        if (pausingMode)
            return qsTr("Pausing print")
        if (pausedMode)
            return qsTr("Print paused")
        if (resumingMode)
            return qsTr("Resuming print")
        if (stoppingMode)
            return qsTr("Stopping print")
        return qsTr("Printing")
    }

    function selectMode(device, keyboard = false) {
        deviceMode = device
        const target = device ? deviceTab : plateTab
        target.forceActiveFocus(keyboard ? Qt.TabFocusReason : Qt.OtherFocusReason)
    }

    // macOS may skip push buttons when tabbing. Route focus before each
    // control handles Tab, and leave both ends open to the workspace.
    readonly property var actionStops: {
        const stops = []
        if (actions.item) {
            for (const button of actions.item.children) {
                if (button.visible && button.enabled) stops.push(button)
            }
        }
        return stops
    }

    function adjacentAction(button, step) {
        const index = actionStops.indexOf(button)
        if (index < 0) return null
        return index + step < 0 ? deviceStatus : actionStops[index + step] || null
    }

    readonly property string plateTitle: {
        if (taskBusy) return taskDescription.split("\n")[0] || qsTr("Processing…")
        if (exporting) return qsTr("Exporting…")
        if (SlicingPreviewBridge.isLoading) return qsTr("Loading")
        if (previewDirty) return qsTr("G-code is out of date")
        if (currentOutputReady)
            return exportResult || (previewPlateNumber > 0 ? qsTr("Plate %1 · G-code is ready").arg(previewPlateNumber)
                                                          : qsTr("G-code is ready"))
        if (configurationInvalid) return qsTr("Check settings")
        if (previewPlateState === "failed") return qsTr("Slice failed")
        if (activePlatePrintableCount > 0) return qsTr("Pending slice")
        return addModelMode ? qsTr("No models on the build plate") : qsTr("No printable models on the current plate")
    }
    readonly property string deviceTitle: {
        if (transferUnknown) return qsTr("Printer operation unconfirmed")
        if (connecting) return qsTr("Connecting")
        if (!deviceConnected)
            return PrinterService.deviceAccessRequired ? qsTr("Access required")
                 : connectionState === PrinterService.ConnectionError ? qsTr("Connection failed") : qsTr("No printer connected")
        if (transferringMode || startingMode || printingMode) return workflowTitle()
        if (terminalJobVisible) {
            if (submissionTerminal)
                return transferCancelled ? qsTr("Upload cancelled") : transferFailed ? qsTr("Transfer failed") : qsTr("Upload completed")
            return jobCancelled ? qsTr("Print cancelled") : jobFailed ? qsTr("Print failed") : qsTr("Print completed")
        }
        if (!PrinterService.statusFresh) return qsTr("Waiting for printer state")
        if (jobFailed) return qsTr("Print failed")
        return qsTr("Idle")
    }
    readonly property string feedbackDetail: {
        if (deviceMode) {
            if (!deviceConnected) return PrinterService.connectionError || PrinterService.agentError
            if (PrinterService.jobError && !PrinterService.jobNoticeDismissed) return PrinterService.jobError
            if (deviceBusy || terminalJobVisible) return currentJobName
            return PrinterService.selectedDeviceName
        }
        if (taskBusy) return taskDescription.split("\n").slice(1).join(" ")
        if (configurationInvalid) return configurationError
        if (!previewMode && activePlatePrintableCount > 0)
            return [activePlateName, qsTr("%1 model(s)").arg(activePlatePrintableCount)].filter(v => v).join(" · ")
        return activePlateName
    }
    readonly property real progress: deviceMode
        ? (transferringMode || (printingMode && !startingMode) ? workflowProgress : 0)
        : taskBusy ? taskProgress : 0
    readonly property bool showProgress: progress > 0 && progress <= 1
    readonly property bool showMotion: plateBusy || (deviceMode && (transferringMode || startingMode))
    readonly property bool showInspection: !deviceMode && canExport && SlicingPreviewBridge.geometryAvailable
                                           && !exportResult && !configurationInvalid

    // Anchor the shared controls independently of the active action group's width.
    implicitWidth: Math.ceil(20 + Math.max(shared.width, deviceStatus.x - 10 + deviceStatus.width,
                                          actions.x - 10 + actions.width, feedback.x - 10 + feedback.width))
    readonly property real anchorHeight: PrintWorkspaceStyle.globalCommandBarHeight
        + (splitSelector ? rowStep : 0) + (splitActions ? rowStep : 0) + (splitFeedback ? rowStep : 0)
    implicitHeight: anchorHeight + Math.max(0, actions.height - rowHeight)
                    - (splitFeedback && !actions.width ? rowStep : 0)
    height: implicitHeight
    surfaceRadius: PrintWorkspaceStyle.toolbarRadius
    elevation: 2

    component ModeButton: Button {
        id: mode
        required property bool device
        readonly property bool selected: root.deviceMode === device
        height: root.rowHeight - 6
        padding: 0
        horizontalPadding: root.availableWidth < 400 ? 6 : 10
        font: root.narrow ? Typography.caption : Typography.bodyStrong
        KeyNavigation.priority: KeyNavigation.BeforeItem
        KeyNavigation.tab: device ? deviceStatus : deviceTab
        KeyNavigation.backtab: device ? plateTab : machineSelector
        Accessible.checkable: true
        Accessible.checked: selected
        onClicked: root.selectMode(device)
        Keys.onLeftPressed: root.selectMode(false, true)
        Keys.onRightPressed: root.selectMode(true, true)
        Keys.onPressed: event => {
            if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                root.selectMode(event.key === Qt.Key_End, true)
                event.accepted = true
            }
        }
        Keys.onReturnPressed: root.selectMode(device, true)
        Keys.onEnterPressed: root.selectMode(device, true)
        background: FocusItem {
            target: mode.visualFocus ? mode : null
            Rectangle {
                anchors.fill: parent
                radius: Theme.controlRadius
                color: mode.selected
                       ? Colors.withOpacity(root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark),
                                            root.SmoothUI.dark ? 0.32 : 0.17)
                       : mode.hovered ? root.SmoothUI.theme.res.subtleFillColorSecondary : "transparent"
                border.width: mode.selected ? 1 : 0
                border.color: Colors.withOpacity(root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark), 0.35)
            }
        }
    }

    Row {
        id: shared
        x: 10
        y: (PrintWorkspaceStyle.globalCommandBarHeight - root.rowHeight) / 2
        spacing: PrintWorkspaceStyle.printContextSpacing
        MachineSelectionBar {
            id: machineSelector
            KeyNavigation.priority: KeyNavigation.BeforeItem
            KeyNavigation.tab: plateTab
            height: root.rowHeight
            width: Math.min(implicitWidth, root.narrow ? 112 : 218,
                            root.contentLimit - modes.width - shared.spacing)
            modelOnly: root.narrow
            condensedPresetSummary: true
            compact: true
            embedded: true
            popupAbove: true
            popupHost: root.popupHost
            popupAnchor: machineSelector
            popupVerticalAnchor: root
            onPopupOpening: root.machinePopupOpening()
        }
        Rectangle {
            id: modes
            objectName: "printCommandModes"
            width: modeRow.implicitWidth + 6
            height: root.rowHeight
            radius: Theme.controlRadius
            color: root.SmoothUI.theme.res.controlAltFillColorSecondary
            border.color: PrintWorkspaceStyle.divider(root.SmoothUI.dark)
            Row {
                id: modeRow
                anchors.centerIn: parent
                ModeButton {
                    id: plateTab
                    objectName: "printPlateMode"
                    device: false
                    text: qsTr("Current Plate")
                }
                ModeButton {
                    id: deviceTab
                    objectName: "printDeviceMode"
                    device: true
                    text: qsTr("Device")
                }
            }
        }
    }

    PrinterStatusBar {
        id: deviceStatus
        KeyNavigation.priority: KeyNavigation.BeforeItem
        KeyNavigation.backtab: deviceTab
        KeyNavigation.tab: root.actionStops[0] || null
        x: root.splitSelector ? shared.x : shared.x + shared.width + PrintWorkspaceStyle.printContextSpacing
        y: shared.y + (root.splitSelector ? root.rowStep : 0)
        width: Math.min(implicitWidth, root.narrow ? 226 : 244, root.contentLimit - x + 10)
        height: root.rowHeight
        compact: true
        embedded: true
        connected: root.deviceConnected
        agentAvailable: PrinterService.agentAvailable
        deviceId: root.candidate ? root.candidate.id : PrinterService.selectedDeviceId
        hasSelectedDevice: deviceId.length > 0
        selectedDeviceOnline: root.candidate ? root.candidate.online : PrinterService.selectedDeviceOnline
        loading: root.connecting
        serviceError: !root.candidate && root.connectionState === PrinterService.ConnectionError
        accessRequired: !root.candidate && PrinterService.deviceAccessRequired
        printerName: root.candidate ? root.candidate.name : PrinterService.selectedDeviceName
        printerModel: root.candidate ? root.candidate.model : PrinterService.selectedDeviceModel
        printerIP: root.candidate ? root.candidate.ip : PrinterService.selectedDeviceIp
        controlPanelOpen: root.printerControlOpen
        emphasizeSelection: root.deviceMode && !hasSelectedDevice
        onControlPanelRequested: root.printerControlRequested()
    }

    Rectangle {
        visible: !root.splitActions
        x: deviceStatus.x + deviceStatus.width + 5
        y: shared.y + 3
        width: 1
        height: root.rowHeight - 6
        color: PrintWorkspaceStyle.divider(root.SmoothUI.dark)
    }

    Loader {
        id: actions
        x: root.splitActions ? shared.x : deviceStatus.x + deviceStatus.width + 10
        y: deviceStatus.y + (root.splitActions ? root.rowStep : 0)
        sourceComponent: root.deviceMode ? deviceActions : plateActions
    }

    component ActionGroup: Flow {
        spacing: PrintWorkspaceStyle.space4
        readonly property real naturalWidth: {
            let total = 0
            for (const child of children) {
                if (child.visible) total += child.width + spacing
            }
            return Math.max(0, total - spacing)
        }
        width: Math.min(naturalWidth, root.contentLimit - actions.x + 10)
    }

    component Command: Button {
        id: command
        KeyNavigation.priority: KeyNavigation.BeforeItem
        KeyNavigation.tab: root.adjacentAction(command, 1)
        KeyNavigation.backtab: root.adjacentAction(command, -1)
        height: root.rowHeight
        horizontalPadding: root.splitFeedback ? 6 : 10
        font: root.narrow ? Typography.caption : Typography.bodyStrong
    }

    Component {
        id: plateActions
        ActionGroup {
            Command {
                objectName: "printNormalPrimaryButton"
                visible: !root.previewMode
                text: root.prepareActionText
                highlighted: true
                enabled: !root.processing && (root.addModelMode || (!root.configurationInvalid && root.activePlatePrintableCount > 0))
                onClicked: root.addModelMode ? root.addModelRequested() : root.sliceRequested()
            }
            Command {
                objectName: "printResliceButton"
                visible: root.previewMode
                text: qsTr("Reslice")
                highlighted: !root.canExport
                enabled: root.canReslice
                onClicked: root.resliceRequested()
            }
            DropDownButton {
                id: exportButton
                KeyNavigation.priority: KeyNavigation.BeforeItem
                KeyNavigation.tab: root.adjacentAction(exportButton, 1)
                KeyNavigation.backtab: root.adjacentAction(exportButton, -1)
                objectName: "printOutputExportButton"
                visible: root.previewMode && root.previewReady
                height: root.rowHeight
                horizontalPadding: root.splitFeedback ? 6 : 10
                font: root.narrow ? Typography.caption : Typography.bodyStrong
                text: qsTr("Export Current Plate")
                enabled: root.canExport
                highlighted: enabled
                menu.width: 224
                menu.objectName: "printOutputExportMenu"
                MenuItem {
                    objectName: "printOutputExportGCode"
                    text: qsTr("G-code Files")
                    icon.name: FluentIcons.graph_Document
                    enabled: root.canExport && SlicingPreviewBridge.canExportPrintOutput("gcode")
                    onTriggered: root.exportRequested("gcode")
                }
                MenuItem {
                    objectName: "printOutputExportPackage"
                    text: qsTr("Slicing Job (Gcode.3MF)")
                    icon.name: FluentIcons.graph_ZipFolder
                    enabled: root.canExport && SlicingPreviewBridge.printPackageExportAvailable
                    onTriggered: root.exportRequested("gcode-3mf")
                }
            }
        }
    }

    Component {
        id: deviceActions
        ActionGroup {
            Command {
                objectName: "printerConnectButton"
                visible: !root.deviceConnected && deviceStatus.hasSelectedDevice
                text: root.connecting ? qsTr("Connecting") : deviceStatus.accessRequired
                      ? qsTr("Enter access code") : qsTr("Connect Device")
                enabled: root.candidate ? root.printerPanel.canConnectCandidate : PrinterService.canReconnect
                highlighted: enabled
                onClicked: {
                    if (root.candidate) root.printerPanel.connectCandidate()
                    else if (deviceStatus.accessRequired) root.printerControlRequested()
                    else PrinterService.reconnectDevice()
                }
            }
            Command {
                objectName: "printerSendButton"
                visible: root.sendReady
                text: qsTr("Send to Printer")
                highlighted: true
                enabled: visible
                onClicked: root.printRequested()
            }
            Command {
                objectName: "printerSwitchButton"
                visible: root.deviceConnected && !root.printingMode && !PrinterService.canCancelSubmission
                text: root.splitFeedback ? qsTr("Change") : qsTr("Switch Printer")
                enabled: root.canChangeDevice
                onClicked: root.printerControlRequested()
            }
            Command {
                objectName: "printerBarDisconnectButton"
                visible: root.deviceConnected && !root.printingMode && !PrinterService.canCancelSubmission
                text: root.splitFeedback ? qsTr("Disconnect") : qsTr("Disconnect Printer")
                enabled: root.canChangeDevice && PrinterService.canDisconnect
                onClicked: PrinterService.disconnectDevice()
            }
            Command {
                objectName: "printerCancelSubmissionButton"
                visible: root.transferringMode && PrinterService.canCancelSubmission
                text: qsTr("Cancel upload")
                onClicked: root.cancelSubmissionRequested()
            }
            Command {
                objectName: "printerPauseResumeButton"
                visible: root.printingMode && PrinterService.supportsPauseResume
                text: root.pausedMode || root.resumingMode ? qsTr("Continue") : qsTr("Pause")
                highlighted: true
                enabled: root.jobControllable && !PrinterService.transferBusy
                onClicked: root.pausedMode ? root.resumePrintRequested() : root.pausePrintRequested()
            }
            Command {
                objectName: "printerCancelButton"
                visible: root.printingMode && PrinterService.supportsCancel
                text: qsTr("Cancel Print")
                enabled: root.jobControllable && !PrinterService.transferBusy
                onClicked: root.stopPrintRequested()
            }
            Command {
                visible: root.transferUnknown && PrinterService.canRefreshStatus
                text: qsTr("Retry status")
                onClicked: root.checkStatusRequested()
            }
        }
    }

    RowLayout {
        id: feedback
        x: root.splitFeedback ? shared.x : actions.x + actions.width + (actions.width > 0 ? 10 : 0)
        y: actions.y + (root.splitFeedback && actions.width ? Math.max(root.rowHeight, actions.height) + Theme.space8 : 0)
           + (root.rowHeight - height) / 2
        width: Math.min(implicitWidth, root.contentLimit - x + 10, root.narrow ? 216 : 286)
        spacing: 6
        LoftMotion {
            objectName: root.deviceMode ? "printerStartMotion" : "printTaskMotion"
            visible: root.showMotion
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            waiting: true
            dark: root.SmoothUI.dark
            active: visible
            animate: root.playWait
            staticFrame: !!Window.window && Window.window.journalScreenshotFrame
        }
        Icon {
            visible: !root.showMotion
            Layout.preferredWidth: 16
            Layout.preferredHeight: 16
            readonly property bool warning: root.deviceMode
                ? root.transferUnknown || root.terminalFailure || root.connectionState === PrinterService.ConnectionError
                : root.previewDirty || root.configurationInvalid || root.previewPlateState === "failed"
            source: warning ? FluentIcons.graph_Warning : root.deviceMode ? FluentIcons.graph_Print
                    : root.canExport ? FluentIcons.graph_Completed : FluentIcons.graph_Page
            color: warning ? root.SmoothUI.theme.res.systemFillColorCaution
                   : root.canExport && !root.deviceMode ? root.SmoothUI.theme.res.systemFillColorSuccess
                   : root.SmoothUI.theme.res.textFillColorSecondary
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: 0
            Label {
                id: title
                objectName: root.deviceMode ? "printerJobTerminalTitle" : "printTaskProgressDescription"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: root.deviceMode ? root.deviceTitle : root.plateTitle
                textFormat: Text.PlainText
                font: Typography.bodyStrong
                elide: Text.ElideRight
            }
            Label {
                objectName: "printTaskProgressDetails"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                visible: !root.showInspection && root.feedbackDetail.length > 0
                text: root.feedbackDetail
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                font: Typography.caption
                color: root.SmoothUI.theme.res.textFillColorSecondary
            }
            PreviewInspectionHint {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                visible: root.showInspection
                compact: true
            }
            TaskProgressBar {
                objectName: "printTaskProgress"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.preferredHeight: 5
                visible: root.showProgress
                fraction: root.progress
                progressKey: root.deviceMode ? PrinterService.selectedDeviceId + "/" + root.currentJobName
                                              + "/" + PrinterService.transferState : TaskStateNotifier.currentTask
            }
        }
        Label {
            visible: root.showProgress
            text: Math.round(root.progress * 100) + "%"
            font: Typography.caption
        }
        HoverHandler { id: feedbackHover }
        ToolTip.visible: feedbackHover.hovered
        ToolTip.delay: Theme.tooltipDelay
        ToolTip.text: [title.text, root.feedbackDetail].filter(value => value).join("\n")
    }
}
