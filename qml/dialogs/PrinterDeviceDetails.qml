pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform

ColumnLayout {
    id: root
    objectName: "printerDeviceDetails"
    SmoothUI.theme: Theme.of(root)
    required property string deviceId
    required property var device
    readonly property bool current: deviceId.length > 0 && deviceId === PrinterService.selectedDeviceId
    readonly property bool attempt: deviceId.length > 0 && deviceId === PrinterService.connectionTargetId
    readonly property bool accessRequired: attempt && PrinterService.deviceAccessRequired
    readonly property bool connecting: attempt && PrinterService.connectionPending
    readonly property bool live: current && PrinterService.statusFresh
    readonly property bool liveJob: current && PrinterService.jobStatusFresh
    readonly property bool cameraUsable: visible && live && currentTab === 0 && PrinterService.cameraAvailable
    onCameraUsableChanged: {
        if (!cameraUsable && videoDialog.visible)
            videoDialog.close()
    }
    signal accountRequested(Item origin)

    function resetScroll() {
        if (scroll.contentItem)
            scroll.contentItem.contentY = scroll.contentItem.originY
    }
    onCurrentTabChanged: Qt.callLater(root.resetScroll)
    function focusOverview() {
        Qt.callLater(function() {
            if (root.visible && mainTabs.itemAt(0))
                mainTabs.itemAt(0).forceActiveFocus(Qt.PopupFocusReason)
        })
    }

    readonly property string nozzleTitle: {
        const name = PrinterService.deviceCapabilities.nozzleName || "";
        if (name === "extruder")
            return qsTr("Nozzle %1").arg(1);
        if (/^extruder[0-9]+$/.test(name))
            return qsTr("Nozzle %1").arg(Number(name.slice(8)) + 1);
        return qsTr("Nozzle");
    }
    spacing: 8
    readonly property bool dialogOpen: disconnectDialog.opened || stopDialog.opened || accessDialog.opened || verifyDialog.opened || videoDialog.opened
    property int currentTab: 0
    readonly property bool activeJob: current && (PrinterService.jobState === PrinterService.Printing
        || PrinterService.jobState === PrinterService.Paused || PrinterService.jobState === PrinterService.Pausing
        || PrinterService.jobState === PrinterService.Resuming || PrinterService.jobState === PrinterService.Stopping)
    readonly property bool submissionNameMode: {
        if (activeJob)
            return false;
        const state = PrinterService.transferState;
        if (state === PrinterService.TransferUploading || state === PrinterService.TransferStarting)
            return true;
        return !PrinterService.jobNoticeDismissed && PrinterService.jobNoticeIsSubmission
            && (state === PrinterService.TransferUploaded || state === PrinterService.TransferFailed
                || state === PrinterService.TransferCancelled || state === PrinterService.TransferUnknown);
    }
    readonly property string connectionDescription:
        [device.route === PrinterService.Cloud ? qsTr("Cloud") : qsTr("Local network"),
         device.source, device.account].filter(v => v).join(" · ")
    readonly property string availableControls: {
        if (!live)
            return "—";
        const caps = PrinterService.deviceCapabilities;
        const controls = [];
        if (caps.nozzle || caps.bed)
            controls.push(qsTr("Temperature control"));
        if (caps.motion || caps.homing)
            controls.push(qsTr("Motion"));
        if (caps.extrusion)
            controls.push(qsTr("Filament controls"));
        if (caps.light)
            controls.push(qsTr("Chamber light"));
        if (caps.fan)
            controls.push(qsTr("Cooling fan"));
        if (PrinterService.cameraAvailable)
            controls.push(qsTr("Camera"));
        return controls.length ? controls.join(qsTr(", ")) : qsTr("None");
    }
    signal diagnosticsRequested
    readonly property string stateLabel: {
        if (connecting) return qsTr("Connecting")
        if (accessRequired) return qsTr("Access required")
        if (device.authorizationRequired) return qsTr("Session expired")
        if (current && (PrinterService.commandOutcomeUnknown || PrinterService.transferState === PrinterService.TransferUnknown))
            return qsTr("Result unknown")
        if (current && PrinterService.connected) {
            if (!live) return qsTr("Updating status")
            if (PrinterService.paused) return qsTr("Paused")
            if (PrinterService.jobState === PrinterService.Cancelled) return qsTr("Cancelled")
            return activeJob && liveJob ? qsTr("Printing") : qsTr("Current device")
        }
        return device.online ? qsTr("Online") : qsTr("Offline")
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: 4
            Label {
                Layout.fillWidth: true
                text: root.device.name || ""
                elide: Text.ElideRight
                font: Typography.subtitle
            }
            Label {
                Layout.fillWidth: true
                text: [root.device.model, root.connectionDescription].filter(v => v).join(" · ")
                elide: Text.ElideRight
                font: Typography.caption
                color: root.SmoothUI.theme.res.textFillColorSecondary
            }
        }
        Label {
            objectName: "printerDetailState"
            text: root.stateLabel
            font: Typography.caption
            color: root.device.online ? root.SmoothUI.theme.res.systemFillColorSuccess
                                      : root.SmoothUI.theme.res.textFillColorSecondary
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        Button {
            objectName: "printerDisconnectButton"
            icon.name: FluentIcons.graph_DisconnectDisplay
            text: qsTr("Disconnect device")
            visible: root.current && PrinterService.connected
            enabled: PrinterService.canDisconnect
            onClicked: disconnectDialog.open()
        }
        Button {
            objectName: "printerCancelConnectionButton"
            text: qsTr("Cancel")
            visible: root.connecting || root.accessRequired
            onClicked: PrinterService.cancelConnection()
        }
        Button {
            objectName: "printerConnectDeviceButton"
            text: root.accessRequired ? qsTr("Enter access code")
                                      : qsTr("Connect and set as current device")
            visible: !root.connecting && !!root.device.online
                     && !(root.current && PrinterService.connected)
            enabled: root.accessRequired || PrinterService.canSwitchDevice
                     || (root.current && PrinterService.canReconnect)
            highlighted: true
            onClicked: {
                if (root.accessRequired)
                    accessDialog.open()
                else
                    PrinterService.connectDevice(root.deviceId)
            }
        }
        Button {
            id: accountButton
            objectName: "printerDetailManageAccountsButton"
            text: qsTr("Manage printing accounts")
            visible: !!root.device.authorizationRequired
            onClicked: root.accountRequested(accountButton)
        }
        Item { Layout.fillWidth: true }
        IconButton {
            objectName: "printerConnectionDiagnosticsButton"
            visible: root.current
            icon.name: FluentIcons.graph_Info
            flat: true
            implicitWidth: PrintWorkspaceStyle.controlHeight
            implicitHeight: PrintWorkspaceStyle.controlHeight
            Accessible.name: qsTr("Connection diagnostics")
            onClicked: root.diagnosticsRequested()
        }
    }
    Label {
        objectName: "printerDetailConnectionError"
        Layout.fillWidth: true
        visible: root.attempt && !root.connecting && !root.accessRequired && text.length > 0
        text: PrinterService.connectionError
        wrapMode: Text.Wrap
        color: root.SmoothUI.theme.res.systemFillColorCaution
    }
    Item {
        objectName: "printerDetailsTabs"
        Layout.fillWidth: true
        implicitHeight: 32
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: root.SmoothUI.theme.res.dividerStrokeColorDefault
        }
        RowLayout {
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            spacing: 18
            Repeater {
                id: mainTabs
                model: [qsTr("Overview"), qsTr("Device controls"), qsTr("Device information")]
                delegate: Button {
                    id: mainTab
                    required property int index
                    required property string modelData
                    objectName: ["printerOverviewTab", "printerControlsTab", "printerInformationTab"][index]
                    Layout.fillHeight: true
                    padding: 0
                    leftPadding: 0
                    rightPadding: 0
                    implicitWidth: contentItem.implicitWidth
                    Accessible.role: Accessible.PageTab
                    Accessible.name: modelData
                    Accessible.focusable: true
                    Accessible.onPressAction: clicked()
                    contentItem: Label {
                        text: mainTab.modelData
                        font.pixelSize: 12
                        font.weight: root.currentTab === mainTab.index ? Font.DemiBold : Font.Normal
                        color: root.currentTab === mainTab.index ? root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark) : root.SmoothUI.theme.res.textFillColorSecondary
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Item {
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 2
                            radius: 1
                            color: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
                            visible: root.currentTab === mainTab.index
                        }
                        Rectangle {
                            anchors.fill: parent
                            color: "transparent"
                            border.width: mainTab.visualFocus ? 1 : 0
                            border.color: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
                        }
                    }
                    onClicked: root.currentTab = index
                    Keys.onRightPressed: {
                        root.currentTab = (index + 1) % 3;
                        mainTabs.itemAt(root.currentTab).forceActiveFocus();
                    }
                    Keys.onLeftPressed: {
                        root.currentTab = (index + 2) % 3;
                        mainTabs.itemAt(root.currentTab).forceActiveFocus();
                    }
                    Keys.onPressed: event => {
                        if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                            root.currentTab = event.key === Qt.Key_Home ? 0 : 2;
                            mainTabs.itemAt(root.currentTab).forceActiveFocus();
                            event.accepted = true;
                        }
                    }
                }
            }
        }
    }
    ScrollView {
        id: scroll
        objectName: "printerDetailScroll"
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumWidth: 0
        clip: true
        contentWidth: availableWidth
        contentHeight: content.implicitHeight
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ColumnLayout {
            id: content
            width: scroll.availableWidth
            spacing: 8
            Label {
                Layout.fillWidth: true
                visible: !root.live && root.currentTab !== 2
                text: root.device.authorizationRequired ? qsTr("Sign in again to access this cloud device.")
                      : root.connecting ? qsTr("Waiting for the device to respond…")
                      : root.accessRequired ? qsTr("Enter the access code shown on your printer.")
                      : !root.device.online ? qsTr("The device is offline. Known details are available under Device information.")
                      : !root.current && PrinterService.printing ? qsTr("The current device is printing. Wait for its job to finish before switching.")
                      : qsTr("Connect to read the current device status.")
                wrapMode: Text.Wrap
                font: Typography.caption
                color: root.SmoothUI.theme.res.textFillColorSecondary
            }
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.current && root.currentTab === 0
                spacing: 8
                GridLayout {
                    id: overview
                    readonly property bool sideBySide: width >= 584
                    Layout.fillWidth: true
                    columnSpacing: PrintWorkspaceStyle.space12
                    rowSpacing: PrintWorkspaceStyle.space12

                    ColumnLayout {
                        Layout.row: 0
                        Layout.column: overview.sideBySide ? 1 : 0
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignTop
                        Layout.minimumWidth: 0
                        Layout.preferredWidth: 224
                        Layout.maximumWidth: overview.sideBySide ? 224 : Number.POSITIVE_INFINITY
                        spacing: PrintWorkspaceStyle.space8
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: job.implicitHeight + PrintWorkspaceStyle.space24
                            radius: 6
                            color: root.SmoothUI.theme.res.subtleFillColorSecondary
                            border.color: root.SmoothUI.theme.res.dividerStrokeColorDefault
                            ColumnLayout {
                                id: job
                                anchors.fill: parent
                                anchors.margins: PrintWorkspaceStyle.space12
                                spacing: PrintWorkspaceStyle.space8
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Icon {
                                        visible: !root.activeJob && PrinterService.transferState === PrinterService.TransferIdle
                                        Layout.preferredWidth: 16
                                        Layout.preferredHeight: 16
                                        source: FluentIcons.graph_StatusCircleCheckmark
                                        color: root.SmoothUI.theme.res.systemFillColorSuccess
                                    }
                                    Label {
                                        objectName: "printerControlJobFileName"
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: {
                                            if (root.submissionNameMode)
                                                return PrinterService.submissionDisplayName || qsTr("Print Job");
                                            if (root.activeJob || PrinterService.transferState !== PrinterService.TransferIdle)
                                                return PrinterService.jobFileName || qsTr("Printing");
                                            return qsTr("No active print job");
                                        }
                                        elide: Text.ElideRight
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                }
                                ProgressBar {
                                    Layout.fillWidth: true
                                    visible: (root.activeJob && root.liveJob) || PrinterService.transferBusy
                                    value: PrinterService.transferState === PrinterService.TransferUploading ? PrinterService.transferProgress : PrinterService.printProgress / 100
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    visible: root.activeJob
                                    Label {
                                        text: root.liveJob ? qsTr("%1% · %2").arg(Math.round(PrinterService.printProgress)).arg(root.stateLabel) : qsTr("Last known job · Status is stale")
                                        font: Typography.caption
                                        Layout.fillWidth: true
                                    }
                                    Label {
                                        text: root.liveJob ? qsTr("Remaining %1").arg(PrinterService.remainingTime) : "—"
                                        font: Typography.caption
                                    }
                                }
                                RowLayout {
                                    Layout.alignment: Qt.AlignRight
                                    visible: root.activeJob
                                    Button {
                                        objectName: "printerControlCancelButton"
                                        text: qsTr("Stop")
                                        implicitHeight: PrintWorkspaceStyle.controlHeight
                                        font: Typography.caption
                                        visible: PrinterService.supportsCancel
                                        enabled: PrinterService.jobControllable
                                        onClicked: stopDialog.ask(root.deviceId)
                                    }
                                    Button {
                                        objectName: "printerControlPauseResumeButton"
                                        text: PrinterService.jobState === PrinterService.Paused ? qsTr("Continue") : qsTr("Pause")
                                        highlighted: true
                                        implicitHeight: PrintWorkspaceStyle.controlHeight
                                        font: Typography.caption
                                        visible: PrinterService.supportsPauseResume
                                        enabled: PrinterService.jobControllable
                                        onClicked: PrinterService.paused ? PrinterService.resumePrint() : PrinterService.pausePrint()
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    visible: !root.activeJob
                                    text: qsTr("Send a sliced file from the bottom command bar.")
                                    font.pixelSize: 11
                                    color: root.SmoothUI.theme.res.textFillColorSecondary
                                    wrapMode: Text.Wrap
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: !PrinterService.jobNoticeDismissed && PrinterService.jobError.length > 0
                            text: PrinterService.jobError
                            wrapMode: Text.Wrap
                            font: Typography.caption
                            color: root.SmoothUI.theme.res.systemFillColorCaution
                        }
                        Button {
                            objectName: "printerDeviceCancelSubmissionButton"
                            visible: PrinterService.canCancelSubmission
                            text: qsTr("Cancel upload")
                            onClicked: PrinterService.cancelSubmission()
                        }
                        Button {
                            objectName: "printerTransferAcknowledgeButton"
                            visible: PrinterService.deviceControlResultUnknown || (!PrinterService.jobNoticeDismissed && (PrinterService.commandOutcomeUnknown || PrinterService.transferState === PrinterService.TransferUnknown || PrinterService.transferState === PrinterService.TransferUploaded || PrinterService.transferState === PrinterService.TransferFailed || PrinterService.transferState === PrinterService.TransferCancelled))
                            text: PrinterService.deviceControlResultUnknown ? qsTr("Verify printer status") : PrinterService.commandOutcomeUnknown || PrinterService.transferState === PrinterService.TransferUnknown ? qsTr("Retry status") : qsTr("Dismiss")
                            enabled: PrinterService.deviceControlResultUnknown || !(PrinterService.commandOutcomeUnknown || PrinterService.transferState === PrinterService.TransferUnknown) || PrinterService.canRefreshStatus
                            onClicked: {
                                if (PrinterService.deviceControlResultUnknown)
                                    verifyDialog.open();
                                else if (PrinterService.commandOutcomeUnknown || PrinterService.transferState === PrinterService.TransferUnknown)
                                    PrinterService.refreshPrinterStatus();
                                else
                                    PrinterService.dismissJobStatus();
                            }
                        }
                    }

                    Rectangle {
                        id: camera
                        objectName: "printerOverviewCamera"
                        Layout.row: overview.sideBySide ? 0 : 1
                        Layout.column: 0
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignTop
                        Layout.minimumWidth: 0
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: root.cameraUsable ? Math.round(width * 9 / 16) : 78
                        visible: root.live
                        color: root.cameraUsable ? "#22262b" : root.SmoothUI.theme.res.subtleFillColorSecondary
                        radius: 6
                        border.width: root.cameraUsable ? 0 : 1
                        border.color: root.SmoothUI.theme.res.dividerStrokeColorDefault
                        clip: true

                        Loader {
                            anchors.fill: parent
                            active: root.cameraUsable && !videoDialog.visible
                            sourceComponent: Component {
                                PrinterVideoPlayer {
                                    expandable: true
                                    onExpandRequested: videoDialog.open()
                                }
                            }
                        }
                        ColumnLayout {
                            anchors.centerIn: parent
                            width: parent.width - 20
                            spacing: 5
                            visible: !root.cameraUsable
                            Icon {
                                Layout.alignment: Qt.AlignHCenter
                                Layout.preferredWidth: 20
                                Layout.preferredHeight: 20
                                source: FluentIcons.graph_Camera
                                color: root.SmoothUI.theme.res.textFillColorSecondary
                            }
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("Live video is unavailable with this connection.")
                                font.pixelSize: 12
                                color: root.SmoothUI.theme.res.textFillColorSecondary
                            }
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Metric {
                        bedIcon: false
                        title: root.nozzleTitle
                        value: PrinterService.statusFresh ? qsTr("%1°C / %2°C").arg(Math.round(PrinterService.nozzleTemperature)).arg(Math.round(PrinterService.targetNozzleTemperature)) : "— / —"
                    }
                    Metric {
                        bedIcon: true
                        title: qsTr("Bed")
                        value: PrinterService.statusFresh ? qsTr("%1°C / %2°C").arg(Math.round(PrinterService.bedTemperature)).arg(Math.round(PrinterService.targetBedTemperature)) : "— / —"
                    }
                }
            }
            Loader {
                Layout.fillWidth: true
                visible: active
                active: root.visible && root.live && root.currentTab === 1
                sourceComponent: Component { PrinterDeviceControls {} }
            }
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.currentTab === 2
                spacing: 9
                Repeater {
                    model: [[qsTr("Device name"), root.device.name || "—"], [qsTr("Model"), root.device.model || "—"], [qsTr("Connection"), root.connectionDescription], [qsTr("IP address"), root.device.ip || "—"], [qsTr("Firmware"), (root.live && PrinterService.deviceDetails.firmware) || "—"], [qsTr("Available controls"), root.availableControls]]
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        Label {
                            Layout.preferredWidth: 80
                            text: modelData[0]
                            font: Typography.caption
                            color: root.SmoothUI.theme.res.textFillColorSecondary
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: modelData[1]
                            font: Typography.caption
                            wrapMode: Text.Wrap
                        }
                    }
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 1
                    color: root.SmoothUI.theme.res.dividerStrokeColorDefault
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Controls are shown only when supported by the connected device.")
                    wrapMode: Text.Wrap
                    font.pixelSize: 11
                    color: root.SmoothUI.theme.res.textFillColorSecondary
                }
                Button {
                    objectName: "printerInfoDiagnosticsButton"
                    visible: root.current
                    Layout.fillWidth: true
                    implicitHeight: 27
                    font.pixelSize: 12
                    icon.name: FluentIcons.graph_Info
                    icon.width: 16
                    icon.height: 16
                    text: qsTr("Connection diagnostics")
                    onClicked: root.diagnosticsRequested()
                }
            }
        }
    }
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: 1
        color: root.SmoothUI.theme.res.dividerStrokeColorDefault
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Icon {
            Layout.preferredWidth: 12
            Layout.preferredHeight: 12
            source: FluentIcons.graph_Info
            color: root.SmoothUI.theme.res.textFillColorTertiary
        }
        Label {
            Layout.fillWidth: true
            text: root.live ? qsTr("Live device status") : qsTr("Live status unavailable")
            font.pixelSize: 10
            color: root.SmoothUI.theme.res.textFillColorTertiary
        }
    }

    ContentDialog {
        id: videoDialog
        objectName: "printerLiveVideoDialog"
        title: qsTr("Live video")
        width: Math.min(840, parent ? Math.max(0, parent.width - PrintWorkspaceStyle.space16 * 2) : 840)
        contentItem: Rectangle {
            objectName: "printerExpandedCamera"
            implicitHeight: {
                const controls = videoDialog.implicitHeaderHeight + videoDialog.implicitFooterHeight
                    + videoDialog.topPadding + videoDialog.bottomPadding + videoDialog.spacing * 2
                const availableHeight = videoDialog.parent
                    ? videoDialog.parent.height - controls - PrintWorkspaceStyle.space16 * 2 : 420
                return Math.max(0, Math.min(videoDialog.availableWidth * 9 / 16, 420, availableHeight))
            }
            color: "#22262b"
            clip: true
            Loader {
                anchors.fill: parent
                active: videoDialog.opened && root.cameraUsable
                sourceComponent: Component {
                    PrinterVideoPlayer {}
                }
            }
        }
        footer: DialogButtonBox {
            Button {
                objectName: "printerLiveVideoCloseButton"
                text: qsTr("Close")
                onClicked: videoDialog.close()
            }
        }
    }
    ContentDialog {
        id: disconnectDialog
        objectName: "printerDisconnectDialog"
        title: qsTr("Disconnect from this device?")
        Label {
            width: disconnectDialog.availableWidth
            text: qsTr("Only GPlatform will disconnect. Printing and heating on the printer will continue.")
            wrapMode: Text.Wrap
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                onClicked: disconnectDialog.close()
            }
            Button {
                objectName: "printerConfirmDisconnectButton"
                text: qsTr("Disconnect")
                highlighted: true
                enabled: root.current && PrinterService.canDisconnect
                onClicked: {
                    PrinterService.disconnectDevice();
                    disconnectDialog.close();
                }
            }
        }
    }
    PrinterStopConfirmation { id: stopDialog }
    ContentDialog {
        id: accessDialog
        title: qsTr("Device access code")
        onClosed: accessCode.text = ""
        ColumnLayout {
            width: accessDialog.availableWidth
            Label {
                Layout.fillWidth: true
                text: qsTr("Enter the access code shown on your printer.")
                wrapMode: Text.Wrap
            }
            TextField {
                id: accessCode
                objectName: "printerAccessCode"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
            }
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                onClicked: {
                    accessDialog.close()
                    PrinterService.cancelConnection()
                }
            }
            Button {
                objectName: "printerConfirmAccessButton"
                text: qsTr("Connect")
                enabled: root.accessRequired && accessCode.text.trim().length > 0
                onClicked: {
                    PrinterService.provideDeviceAccess(accessCode.text);
                    accessDialog.close();
                }
            }
        }
    }
    ContentDialog {
        id: verifyDialog
        title: qsTr("Verify printer status")
        onOpened: checkedPrinter.checked = false
        ColumnLayout {
            width: verifyDialog.availableWidth
            Label {
                Layout.fillWidth: true
                text: qsTr("Check the printer before acknowledging an unknown operation outcome. Acknowledging will not resend the operation.")
                wrapMode: Text.Wrap
            }
            CheckBox {
                id: checkedPrinter
                objectName: "printerVerifiedCheck"
                text: qsTr("I checked the printer status")
            }
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                onClicked: verifyDialog.close()
            }
            Button {
                objectName: "printerConfirmVerifiedButton"
                text: qsTr("Acknowledge")
                enabled: checkedPrinter.checked
                onClicked: {
                    PrinterService.acknowledgeDeviceControlOutcome();
                    verifyDialog.close();
                }
            }
        }
    }
    component Metric: Rectangle {
        id: metric
        property string title
        property string value
        property bool bedIcon: false
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        implicitHeight: 52
        radius: 6
        color: root.SmoothUI.theme.res.cardBackgroundFillColorDefault
        border.color: root.SmoothUI.theme.res.cardStrokeColorDefault
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            spacing: 8
            Canvas {
                Layout.preferredWidth: 18
                Layout.preferredHeight: 18
                property color stroke: root.SmoothUI.theme.res.textFillColorSecondary
                onStrokeChanged: requestPaint()
                onPaint: {
                    const ctx = getContext("2d");
                    ctx.reset();
                    ctx.strokeStyle = stroke;
                    ctx.lineWidth = 1.3;
                    ctx.lineCap = "round";
                    ctx.lineJoin = "round";
                    if (metric.bedIcon) {
                        ctx.beginPath();
                        ctx.moveTo(2, 12);
                        ctx.lineTo(16, 12);
                        ctx.lineTo(16, 16);
                        ctx.lineTo(2, 16);
                        ctx.closePath();
                        ctx.stroke();
                        for (let x = 4; x <= 14; x += 5) {
                            ctx.beginPath();
                            ctx.moveTo(x, 9);
                            ctx.bezierCurveTo(x - 3, 7, x + 2, 5, x, 2);
                            ctx.stroke();
                        }
                    } else {
                        ctx.beginPath();
                        ctx.moveTo(7, 10);
                        ctx.lineTo(7, 4);
                        ctx.bezierCurveTo(7, 1, 11, 1, 11, 4);
                        ctx.lineTo(11, 10);
                        ctx.arc(9, 13, 3.6, -0.98, 4.12);
                        ctx.closePath();
                        ctx.stroke();
                        ctx.beginPath();
                        ctx.moveTo(9, 6);
                        ctx.lineTo(9, 13);
                        ctx.stroke();
                    }
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                Label {
                    text: metric.title
                    font.pixelSize: 11
                    color: root.SmoothUI.theme.res.textFillColorSecondary
                }
                Label {
                    text: metric.value
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
            }
        }
    }
}
