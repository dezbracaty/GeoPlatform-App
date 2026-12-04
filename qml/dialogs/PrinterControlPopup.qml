pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform

AppPopup {
    id: control
    objectName: "printerDevicePopup"
    closePolicy: QQC.Popup.NoAutoClose
    closeOnEscape: !showBack
    expandable: true
    SmoothUI.theme: Theme.of(control)

    property Item popupHost: null
    property string browsedDeviceId: ""
    property var knownDevice: ({})
    readonly property bool hasDevices: deviceList.count > 0
    readonly property bool scanning: PrinterService.discoveryState === PrinterService.DiscoveryScanning
        || PrinterService.printingAccounts.some(account => account.state === PrinterService.SignedIn
            && account.cloudState === PrinterService.DiscoveryScanning)
    readonly property bool searching: scanning
        || (!hasDevices && PrinterService.discoveryState === PrinterService.DiscoveryIdle)
    readonly property bool discoveryFailed: PrinterService.discoveryState === PrinterService.DiscoveryError
        || PrinterService.printingAccounts.some(account => account.state === PrinterService.SignedIn
            && account.cloudState === PrinterService.DiscoveryError)
    onSearchingChanged: restoreRefreshFocus()
    readonly property var device: {
        const discovery = PrinterService.discoveryState
        const accounts = PrinterService.printingAccounts
        const current = PrinterService.selectedDeviceId
        const info = PrinterService.deviceInfo(browsedDeviceId)
        if (info.name)
            return info
        const owner = accounts.find(account => account.source === knownDevice.sourceKey)
        return Object.assign({}, knownDevice, {
            online: false,
            authorizationRequired: knownDevice.route === PrinterService.Cloud
                                   && owner && owner.state !== PrinterService.SignedIn,
        })
    }
    readonly property color secondaryText: control.SmoothUI.theme.res.textFillColorSecondary

    showBack: browsedDeviceId.length > 0
    backText: qsTr("Return to device list")
    onBackRequested: showDeviceList()
    onEscapeRequested: showDeviceList()

    parent: popupHost
    preferredWidth: expanded ? 920 : 760
    preferredHeight: expanded ? 660 : showBack ? 584 : 535
    title: qsTr("Printing Devices")
    headerAction: !showBack && hasDevices ? refreshAction : null

    Component {
        id: refreshAction
        Button {
            objectName: "printerRefreshButton"
            text: control.scanning ? qsTr("Scanning") : qsTr("Refresh")
            icon.name: FluentIcons.graph_Refresh
            font: Typography.caption
            implicitHeight: PrintWorkspaceStyle.controlHeight
            enabled: !control.scanning
            onClicked: PrinterService.refreshDevices()
        }
    }

    function focusListStart() {
        if (headerActionItem && headerActionItem.enabled)
            headerActionItem.forceActiveFocus(Qt.PopupFocusReason)
        else if (emptyRefresh.visible && emptyRefresh.enabled)
            emptyRefresh.forceActiveFocus(Qt.PopupFocusReason)
        else
            (hasDevices ? deviceList : deviceResults).forceActiveFocus(Qt.PopupFocusReason)
    }

    function restoreRefreshFocus() {
        Qt.callLater(function() {
            if (control.opened && !control.showBack && !control.searching && deviceResults.activeFocus)
                control.focusListStart()
        })
    }

    function browse(id) {
        knownDevice = PrinterService.deviceInfo(id)
        browsedDeviceId = id
        detailPane.currentTab = 0
        detailPane.resetScroll()
        detailPane.focusOverview()
    }

    function showDeviceList() {
        const previous = browsedDeviceId
        if (PrinterService.connectionTargetId === previous && PrinterService.deviceAccessRequired)
            PrinterService.cancelConnection()
        PrinterService.stopCameraStream()
        browsedDeviceId = ""
        knownDevice = ({})
        Qt.callLater(function() {
            if (!control.opened || control.showBack)
                return
            const index = PrinterService.devices.indexOf(previous)
            if (index >= 0) {
                deviceList.positionViewAtIndex(index, ListView.Contain)
                deviceList.currentIndex = index
                if (deviceList.currentItem) {
                    deviceList.currentItem.forceActiveFocus(Qt.PopupFocusReason)
                    return
                }
            }
            control.focusListStart()
        })
    }

    function openAccounts(origin) {
        origin.forceActiveFocus(Qt.PopupFocusReason)
        AIAccountBridge.openAccountCenter("overview")
    }

    function routeName(route) {
        return route === PrinterService.Cloud ? qsTr("Cloud") : qsTr("Local network")
    }

    // This popup is parented to the workspace, so clamp in workspace coordinates.
    // Ancestor layout changes are not dependencies of mapToItem(). Refresh after resize.
    x: {
        const revision = positionRevision
        if (!parent) return 0
        const margin = PrintWorkspaceStyle.space16
        const anchorX = !centerHorizontally && popupAnchor
            ? popupAnchor.mapToItem(parent, popupAnchor.width / 2, 0).x
            : parent.width / 2
        return Math.round(Math.max(margin, Math.min(anchorX - width / 2, parent.width - width - margin)))
    }
    y: {
        const revision = positionRevision
        if (!parent) return 0
        const margin = PrintWorkspaceStyle.space16
        const anchor = popupVerticalAnchor ? popupVerticalAnchor : popupAnchor
        let preferredY = (parent.height - height) / 2
        if (anchor) {
            const position = anchor.mapToItem(parent, 0, popupAbove ? 0 : anchor.height)
            preferredY = popupAbove
                ? position.y - height - PrintWorkspaceStyle.machinePopoverOffset
                : position.y + PrintWorkspaceStyle.machinePopoverOffset
        }
        return Math.round(Math.max(margin, Math.min(preferredY, parent.height - height - margin)))
    }
    Connections {
        target: control.popupHost
        function onWidthChanged() { Qt.callLater(control.reposition) }
        function onHeightChanged() { Qt.callLater(control.reposition) }
        function onXChanged() { Qt.callLater(control.reposition) }
        function onYChanged() { Qt.callLater(control.reposition) }
    }
    Connections {
        target: control.popupAnchor
        function onXChanged() { Qt.callLater(control.reposition) }
        function onYChanged() { Qt.callLater(control.reposition) }
        function onWidthChanged() { Qt.callLater(control.reposition) }
        function onHeightChanged() { Qt.callLater(control.reposition) }
    }
    Connections {
        target: control.popupVerticalAnchor
        function onXChanged() { Qt.callLater(control.reposition) }
        function onYChanged() { Qt.callLater(control.reposition) }
        function onWidthChanged() { Qt.callLater(control.reposition) }
        function onHeightChanged() { Qt.callLater(control.reposition) }
    }


    onOpened: {
        browsedDeviceId = ""
        knownDevice = ({})
        PrinterService.startDiscovery(true)
        focusListStart()
        Qt.callLater(control.reposition)
    }
    onClosed: {
        if (PrinterService.deviceAccessRequired)
            PrinterService.cancelConnection()
        PrinterService.stopCameraStream()
        if (popupAnchor)
            popupAnchor.forceActiveFocus(Qt.PopupFocusReason)
    }

    ContentDialog {
        id: moonrakerConnection
        objectName: "moonrakerConnectionDialog"
        title: qsTr("Connect to Moonraker")
        width: Math.min(460, Math.max(0, parent ? parent.width - 24 : 460))
        onOpened: moonrakerAddress.forceActiveFocus()
        onClosed: moonrakerKey.text = ""
        ColumnLayout {
            width: moonrakerConnection.availableWidth
            spacing: 12
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTr("Enter a printer IP address or HTTP(S) URL, with an optional port. HTTP is added if omitted. Use HTTPS on untrusted networks.")
                wrapMode: Text.Wrap
            }
            TextField {
                id: moonrakerAddress
                objectName: "moonrakerEndpoint"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: "http://printer.local:7125"
                inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
            }
            TextField {
                id: moonrakerKey
                objectName: "moonrakerApiKey"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: qsTr("API key (optional on trusted networks)")
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTr("The address and API key are kept only for this session. They are not saved to disk.")
                wrapMode: Text.Wrap
            }
            Label {
                id: moonrakerConfigError
                color: moonrakerConnection.SmoothUI.theme.res.systemFillColorCritical
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                visible: text.length > 0
                wrapMode: Text.Wrap
            }
        }
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            Button {
                implicitWidth: Math.max(96, implicitContentWidth + leftPadding + rightPadding)
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                text: qsTr("Cancel")
                onClicked: moonrakerConnection.close()
            }
            Button {
                implicitWidth: Math.max(96, implicitContentWidth + leftPadding + rightPadding)
                objectName: "moonrakerConnectButton"
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                text: qsTr("Connect")
                highlighted: true
                enabled: PrinterService.canConfigureBackend && moonrakerAddress.text.trim().length > 0
                onClicked: {
                    if (PrinterService.connectMoonraker(moonrakerAddress.text, moonrakerKey.text))
                        moonrakerConnection.close()
                    else
                        moonrakerConfigError.text = PrinterService.connectionError
                }
            }
        }
    }


    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        visible: !control.showBack
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            visible: control.hasDevices
            spacing: 6
            ListHeading { text: qsTr("Device"); Layout.preferredWidth: 4 }
            ListHeading { text: qsTr("Connection"); Layout.preferredWidth: 3 }
            ListHeading { text: qsTr("Status"); Layout.preferredWidth: 3 }
            Item { Layout.preferredWidth: 12 }
        }

        Item {
            id: deviceResults
            Layout.fillWidth: true
            Layout.fillHeight: true
            ListView {
                id: deviceList
                objectName: "printerDeviceList"
                anchors.fill: parent
                visible: control.hasDevices
                model: PrinterService.devices
                section.property: "availabilitySection"
                section.delegate: Label {
                    required property string section
                    height: 22
                    leftPadding: 12
                    text: section === "online" ? qsTr("Online") : qsTr("Offline")
                    font: Typography.caption
                    color: control.secondaryText
                    verticalAlignment: Text.AlignVCenter
                }
                spacing: 6
                clip: true
                keyNavigationEnabled: true
                boundsBehavior: Flickable.StopAtBounds
                QQC.ScrollBar.vertical: QQC.ScrollBar { }
                delegate: Button {
                    id: row
                    required property string deviceId
                    required property string name
                    required property string model
                    required property string source
                    required property int route
                    required property bool online
                    readonly property var details: {
                        const accounts = PrinterService.printingAccounts
                        return PrinterService.deviceInfo(deviceId)
                    }
                    readonly property bool current: PrinterService.selectedDeviceId === deviceId
                    readonly property bool attempt: PrinterService.connectionTargetId === deviceId
                    readonly property bool connecting: attempt && PrinterService.connectionPending
                    readonly property bool job: current && PrinterService.jobStatusFresh && PrinterService.printing
                    objectName: "printerDevice." + deviceId
                    width: deviceList.width
                    implicitHeight: job ? 69 : 49
                    horizontalPadding: 12
                    Accessible.name: name
                    onClicked: control.browse(deviceId)
                    contentItem: RowLayout {
                        spacing: 6
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 4
                            Layout.minimumWidth: 0
                            spacing: 8
                            Icon {
                                Layout.preferredWidth: 18
                                Layout.preferredHeight: 18
                                source: FluentIcons.graph_Printer3D
                                color: control.secondaryText
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 3
                                Label { Layout.fillWidth: true; text: row.name; elide: Text.ElideRight; font: Typography.bodyStrong }
                                Label { Layout.fillWidth: true; text: row.model; elide: Text.ElideRight; font: Typography.caption; color: control.secondaryText }
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 3
                            Layout.minimumWidth: 0
                            spacing: 3
                            Label { Layout.fillWidth: true; text: control.routeName(row.route); elide: Text.ElideRight }
                            Label {
                                Layout.fillWidth: true
                                text: [row.details.source, row.details.account].filter(v => v).join(" · ")
                                elide: Text.ElideRight
                                font: Typography.caption
                                color: control.secondaryText
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 3
                            Layout.minimumWidth: 0
                            spacing: 3
                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: row.connecting ? qsTr("Connecting")
                                      : row.attempt && PrinterService.deviceAccessRequired ? qsTr("Access required")
                                      : row.attempt && PrinterService.connectionError ? qsTr("Connection interrupted")
                                      : row.job ? (PrinterService.paused ? qsTr("Paused") : qsTr("Printing"))
                                      : row.current && PrinterService.connected
                                        ? (PrinterService.statusFresh ? qsTr("Current device") : qsTr("Updating status"))
                                        : row.online ? qsTr("Online · Not connected") : qsTr("Offline")
                                color: row.job ? control.SmoothUI.theme.accentColor.defaultBrushFor(control.SmoothUI.dark)
                                       : row.online ? control.SmoothUI.theme.res.systemFillColorSuccess : control.secondaryText
                            }
                            Label {
                                Layout.fillWidth: true
                                visible: row.job
                                elide: Text.ElideRight
                                font: Typography.caption
                                text: qsTr("%1% · %2").arg(Math.round(PrinterService.printProgress)).arg(PrinterService.jobFileName)
                            }
                            ProgressBar {
                                Layout.fillWidth: true
                                visible: row.job
                                value: PrinterService.printProgress / 100
                            }
                        }
                        Icon {
                            source: FluentIcons.graph_ChevronRight
                            Layout.preferredWidth: 12
                            Layout.preferredHeight: 12
                            color: control.secondaryText
                        }
                    }
                }
            }
            ColumnLayout {
                objectName: "printerDiscoveryPanel"
                anchors.centerIn: parent
                width: Math.min(parent.width, 380)
                spacing: PrintWorkspaceStyle.space12
                visible: !control.hasDevices

                Rectangle {
                    Layout.alignment: Qt.AlignHCenter
                    implicitWidth: 64
                    implicitHeight: 64
                    radius: width / 2
                    color: control.SmoothUI.theme.res.subtleFillColorSecondary
                    Icon {
                        anchors.centerIn: parent
                        width: 32
                        height: 32
                        visible: !control.searching
                        source: control.discoveryFailed ? FluentIcons.graph_Warning : FluentIcons.graph_Printer3D
                        color: control.discoveryFailed
                               ? control.SmoothUI.theme.res.systemFillColorCaution : control.secondaryText
                    }
                    ProgressRing {
                        anchors.centerIn: parent
                        width: 28
                        height: 28
                        strokeWidth: 3
                        visible: control.opened && control.searching
                        indeterminate: visible
                    }
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: control.searching ? qsTr("Searching for devices")
                          : control.discoveryFailed ? qsTr("Could not finish searching for devices")
                          : qsTr("No devices found")
                    font: Typography.subtitle
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: control.searching ? qsTr("Checking your local network and signed-in printing accounts.")
                          : control.discoveryFailed
                            ? (PrinterService.discoveryError || qsTr("Check your connection and try refreshing."))
                            : qsTr("Make sure the printer is on and connected to the same network.")
                    color: control.secondaryText
                }
                Item {
                    Layout.fillWidth: true
                    implicitHeight: PrintWorkspaceStyle.controlHeight
                    Button {
                        id: emptyRefresh
                        objectName: "printerEmptyRefreshButton"
                        anchors.centerIn: parent
                        visible: !control.searching
                        text: qsTr("Refresh")
                        highlighted: true
                        icon.name: FluentIcons.graph_Refresh
                        onClicked: {
                            deviceResults.forceActiveFocus(Qt.PopupFocusReason)
                            PrinterService.refreshDevices()
                            control.restoreRefreshFocus()
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: control.hasDevices && !control.scanning && text.length > 0
            text: PrinterService.discoveryError
            font: Typography.caption
            color: control.SmoothUI.theme.res.systemFillColorCaution
        }
        Label {
            objectName: "printerMoonrakerConnectionError"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: (PrinterService.connectionTargetId.indexOf("moonraker-") === 0
                      || PrinterService.connectionTargetId.length === 0)
                     && PrinterService.connectionError.length > 0
            text: PrinterService.connectionError
            color: control.SmoothUI.theme.res.systemFillColorCaution
        }
        Repeater {
            model: PrinterService.printingAccounts
            delegate: Label {
                required property var modelData
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font: Typography.caption
                color: control.secondaryText
                visible: message.length > 0
                text: visible ? qsTr("%1 · %2").arg(modelData.label).arg(message) : ""
                readonly property string message: {
                    if (modelData.state === PrinterService.AuthExpired)
                        return qsTr("Session expired")
                    if (modelData.state !== PrinterService.SignedIn)
                        return ""
                    switch (modelData.cloudState) {
                    case PrinterService.DiscoveryScanning: return qsTr("Refreshing cloud devices…")
                    case PrinterService.DiscoveryEmpty: return qsTr("No cloud devices")
                    case PrinterService.DiscoveryError: return qsTr("Could not read cloud devices")
                    default: return ""
                    }
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: control.SmoothUI.theme.res.dividerStrokeColorDefault
        }
        RowLayout {
            Layout.fillWidth: true
            Button {
                objectName: "printerConfigureMoonrakerButton"
                text: qsTr("Connect to Moonraker")
                enabled: PrinterService.canConfigureBackend
                onClicked: {
                    moonrakerConfigError.text = ""
                    moonrakerConnection.open()
                }
            }
            Button {
                id: accountButton
                objectName: "printerManageAccountsButton"
                text: qsTr("Manage printing accounts")
                onClicked: control.openAccounts(accountButton)
            }
            Item { Layout.fillWidth: true }
        }
    }

    PrinterDeviceDetails {
        id: detailPane
        visible: control.showBack
        anchors.fill: parent
        anchors.margins: 16
        deviceId: control.browsedDeviceId
        device: control.device
        onDiagnosticsRequested: diagnostics.open()
        onAccountRequested: origin => control.openAccounts(origin)
    }

    ContentDialog {
        id: diagnostics
        objectName: "printerDiagnosticsDialog"
        title: qsTr("Connection diagnostics")
        ColumnLayout {
            width: diagnostics.availableWidth
            spacing: 10
            Label { Layout.fillWidth: true; text: qsTr("Connection: %1").arg(PrinterService.backendName); wrapMode: Text.Wrap }
            Label { Layout.fillWidth: true; text: PrinterService.agentAvailable ? qsTr("Connection component available") : qsTr("Connection component unavailable"); wrapMode: Text.Wrap }
            Label { Layout.fillWidth: true; text: [PrinterService.agentError, PrinterService.discoveryError, PrinterService.connectionError, PrinterService.deviceControlError].filter(v => v.length > 0).join("\n"); wrapMode: Text.Wrap; font: Typography.caption }
            Label { Layout.fillWidth: true; visible: !PrinterService.agentAvailable; text: qsTr("Install the Flashforge connection component matching this application, then restart GPlatform. Other connection types remain available."); wrapMode: Text.Wrap }
        }
        footer: DialogButtonBox { Button { objectName: "printerDiagnosticsCloseButton"; text: qsTr("Close"); onClicked: diagnostics.close() } }
    }


    component ListHeading: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        font: Typography.caption
        color: control.secondaryText
    }
}
