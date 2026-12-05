pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform
import "../components"

AppPopup {
    id: control
    objectName: "accountCenterPopup"
    SmoothUI.theme: Theme.of(control)
    SmoothUI.radius: PrintWorkspaceStyle.dialogRadius
    preferredWidth: 640
    preferredHeight: Math.min(560, Math.max(showingAi ? 320 : 220,
                           cards.implicitHeight + PrintWorkspaceStyle.titleBarHeight + 32))
    title: qsTr("Accounts and Services")
    modal: true
    dim: !returnFocus || returnFocus.objectName === "printerManageAccountsButton"
         || returnFocus.objectName === "printerDetailManageAccountsButton"
    closePolicy: QQC.Popup.NoAutoClose
    showBack: provider.length > 0
    backText: qsTr("Back to printing services")
    closeOnEscape: !showBack
    onBackRequested: leaveProvider()
    onEscapeRequested: leaveProvider()

    property string selectedSection: "overview"
    property string provider: ""
    property Item returnFocus: null
    readonly property bool showingAi: selectedSection === "ai"
    readonly property var account: PrinterService.printingAccounts.find(value => value.source === provider) || ({})
    readonly property bool signingIn: account.state === PrinterService.SigningIn
    readonly property bool signedIn: account.state === PrinterService.SignedIn

    function openSection(section, origin) {
        leaveProvider()
        returnFocus = origin
        selectedSection = section === "ai" ? "ai" : "overview"
        content.contentY = 0
        open()
    }

    function leaveProvider() {
        const previous = provider
        if (previous)
            PrinterService.cancelAccountLogin(previous)
        provider = ""
        userName.clear()
        password.clear()
        content.contentY = 0
        if (previous && opened) {
            const index = PrinterService.printingAccounts.findIndex(value => value.source === previous)
            const row = providers.itemAt(index)
            if (row)
                row.forceActiveFocus(Qt.PopupFocusReason)
        }
    }

    function submitLogin() {
        if (!signInButton.enabled)
            return
        const secret = account.webAuthorization ? "" : password.text
        password.clear()
        PrinterService.loginAccount(provider, account.webAuthorization ? "" : userName.text, secret)
    }

    Loader {
        id: bambuLogin
        readonly property var authorization: PrinterService.bambuAuthorization
        readonly property bool requested: control.opened && control.provider === "bambu" && !!authorization
                && authorization.authorizationUrl.toString().length > 0
        onRequestedChanged: {
            if (requested)
                setSource("BambuLoginWindow.qml", { authorization: authorization,
                              transientParent: content.Window.window })
            else
                source = ""
        }
        onStatusChanged: {
            if (status === Loader.Error)
                PrinterService.cancelAccountLogin(control.provider)
        }
    }

    Connections {
        target: bambuLogin.item
        function onCancellationRequested() { PrinterService.cancelAccountLogin(control.provider) }
    }

    function statusText(account) {
        switch (account.state) {
        case PrinterService.SignedIn: return qsTr("Signed In")
        case PrinterService.SigningIn: return qsTr("Signing in…")
        case PrinterService.AuthExpired: return qsTr("Session expired")
        case PrinterService.AuthCancelled: return qsTr("Sign-in cancelled")
        case PrinterService.AuthError: return qsTr("Sign-in failed")
        default: return qsTr("Not Signed In")
        }
    }

    onOpened: {
        if (showingAi)
            AIAccountBridge.refreshAccount()
        content.forceActiveFocus(Qt.PopupFocusReason)
    }
    onClosed: {
        leaveProvider()
        const origin = returnFocus
        returnFocus = null
        if (origin && origin.visible)
            origin.forceActiveFocus(Qt.PopupFocusReason)
    }
    onSignedInChanged: {
        if (signedIn)
            userName.clear()
    }

    Flickable {
        id: content
        anchors.fill: parent
        contentWidth: width
        contentHeight: cards.implicitHeight + 32
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: cards
            x: 16
            y: 16
            width: Math.max(0, content.width - 32)
            spacing: 16

            RowLayout {
                Layout.fillWidth: true
                visible: control.provider.length === 0
                Button {
                    objectName: "accountPrintingSection"
                    text: qsTr("Printing Service")
                    highlighted: !control.showingAi
                    onClicked: control.selectedSection = "overview"
                }
                Button {
                    objectName: "accountAiSection"
                    text: qsTr("AI Service")
                    highlighted: control.showingAi
                    onClicked: {
                        control.selectedSection = "ai"
                        AIAccountBridge.refreshAccount()
                    }
                }
                Item { Layout.fillWidth: true }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: !control.showingAi && control.provider.length === 0
                spacing: 8

                Repeater {
                    id: providers
                    model: PrinterService.printingAccounts
                    delegate: Button {
                        id: providerRow
                        required property var modelData
                        objectName: "printingAccount." + modelData.source
                        Layout.fillWidth: true
                        Layout.minimumHeight: 58
                        padding: 12
                        Accessible.name: modelData.label + " · " + control.statusText(modelData)
                        contentItem: RowLayout {
                            spacing: 12
                            FeatureHeaderLogo {
                                Layout.preferredWidth: 36
                                Layout.preferredHeight: 36
                                markSize: 36
                                mainIcon: FluentIcons.graph_Printer3D
                                badgeIcon: FluentIcons.graph_Link
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 3
                                Label {
                                    Layout.fillWidth: true
                                    text: providerRow.modelData.label
                                    font: Typography.bodyStrong
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: providerRow.modelData.name || qsTr("Sign in to access cloud devices")
                                    font: Typography.caption
                                    elide: Text.ElideRight
                                    color: control.SmoothUI.theme.res.textFillColorSecondary
                                }
                            }
                            Label {
                                text: control.statusText(providerRow.modelData)
                                font: Typography.caption
                                color: providerRow.modelData.state === PrinterService.SignedIn
                                       ? control.SmoothUI.theme.res.systemFillColorSuccess
                                       : control.SmoothUI.theme.res.textFillColorSecondary
                            }
                            Icon {
                                source: FluentIcons.graph_ChevronRight
                                Layout.preferredWidth: 12
                                Layout.preferredHeight: 12
                                color: control.SmoothUI.theme.res.textFillColorSecondary
                            }
                        }
                        onClicked: {
                            control.provider = modelData.source
                            if (control.account.available && !control.signedIn && !control.account.webAuthorization)
                                userName.forceActiveFocus(Qt.PopupFocusReason)
                            else
                                content.forceActiveFocus(Qt.PopupFocusReason)
                        }
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: control.provider.length > 0
                spacing: 12

                Label { text: control.account.label || ""; font: Typography.subtitle }
                Label {
                    Layout.fillWidth: true
                    visible: !control.account.available
                    text: control.account.componentError
                          || qsTr("The connection component is unavailable. Install the matching component and restart GPlatform.")
                    wrapMode: Text.Wrap
                    color: control.SmoothUI.theme.res.systemFillColorCaution
                }

                RowLayout {
                    visible: control.provider === "bambu" && !!control.account.available
                    Label { text: qsTr("Login region"); font: Typography.caption }
                    ComboBox {
                        objectName: "bambuLoginRegion"
                        model: [qsTr("Global"), qsTr("Mainland China")]
                        currentIndex: control.account.loginRegion === "china" ? 1 : 0
                        enabled: !control.account.logoutPending && (!PrinterService.transferBusy
                                 || PrinterService.currentCloudAccountSource !== control.provider)
                        onActivated: function(index) {
                            PrinterService.setBambuLoginRegion(index === 1 ? "china" : "global")
                            currentIndex = Qt.binding(() => control.account.loginRegion === "china" ? 1 : 0)
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: control.signedIn
                        text: control.account.error || qsTr("Changing regions signs you out of Bambu Lab.")
                        font: Typography.caption
                        wrapMode: Text.Wrap
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: !!control.account.available && !control.signedIn
                    spacing: 8
                    Label { text: qsTr("Phone number or email"); font: Typography.caption; visible: userName.visible }
                    TextField {
                        id: userName
                        objectName: "printingAccountUsername"
                        Layout.fillWidth: true
                        visible: !control.account.webAuthorization
                        enabled: visible && !control.signingIn && !control.account.logoutPending
                        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                        onAccepted: password.forceActiveFocus()
                    }
                    Label { text: qsTr("Password"); font: Typography.caption; visible: password.visible }
                    PasswordBox {
                        id: password
                        objectName: "printingAccountPassword"
                        Layout.fillWidth: true
                        visible: userName.visible
                        enabled: userName.enabled
                        inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                        onAccepted: control.submitLogin()
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            objectName: "printingAccountAuthorizationStatus"
                            Layout.fillWidth: true
                            text: control.account.error || control.statusText(control.account)
                            font: Typography.caption
                            wrapMode: Text.Wrap
                        }
                        Button {
                            objectName: "printingAccountCancelLogin"
                            text: qsTr("Cancel")
                            visible: control.signingIn
                            onClicked: PrinterService.cancelAccountLogin(control.provider)
                        }
                        Button {
                            id: signInButton
                            objectName: "printingAccountSignIn"
                            text: control.account.state === PrinterService.SignedOut ? qsTr("Sign In") : qsTr("Retry sign-in")
                            visible: !control.signingIn
                            highlighted: true
                            enabled: !!control.account.available && !control.account.logoutPending
                                     && (control.account.webAuthorization || (userName.enabled
                                         && userName.text.trim().length > 0 && password.text.length > 0))
                            onClicked: control.submitLogin()
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: control.signedIn
                    Label {
                        Layout.fillWidth: true
                        text: control.account.name || qsTr("Signed In")
                    }
                    Button {
                        objectName: "printingAccountSignOut"
                        text: qsTr("Sign Out")
                        enabled: !control.account.logoutPending && (!PrinterService.transferBusy
                                 || PrinterService.currentCloudAccountSource !== control.provider)
                        onClicked: PrinterService.logoutAccount(control.provider)
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: control.signedIn
                    Label {
                        objectName: "printingAccountCloudStatus"
                        Layout.fillWidth: true
                        text: {
                            switch (control.account.cloudState) {
                            case PrinterService.DiscoveryScanning: return qsTr("Refreshing cloud devices…")
                            case PrinterService.DiscoveryEmpty: return qsTr("No cloud devices")
                            case PrinterService.DiscoveryError: return qsTr("Could not read cloud devices")
                            default: return qsTr("Cloud devices")
                            }
                        }
                        font: Typography.caption
                    }
                    Button {
                        objectName: "printingAccountRefresh"
                        text: qsTr("Refresh")
                        enabled: !control.account.logoutPending && control.account.cloudState !== PrinterService.DiscoveryScanning
                        onClicked: PrinterService.refreshAccountDevices(control.provider)
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: control.showingAi
                spacing: 12
                Item {
                    id: aiCard
                    Layout.fillWidth: true
                    Layout.preferredHeight: aiCardContent.implicitHeight

                    ColumnLayout {
                        id: aiCardContent
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        spacing: 12

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            FeatureHeaderLogo {
                                Layout.preferredWidth: 44
                                Layout.preferredHeight: 44
                                markSize: 44
                                mainIcon: FluentIcons.graph_ChatBubbles
                                badgeIcon: FluentIcons.graph_FavoriteStarFill
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Label {
                                    text: qsTr("ChatGPT / Codex")
                                    font: Typography.bodyStrong
                                    color: control.SmoothUI.theme.res.textFillColorPrimary
                                }
                                Label {
                                    text: AIAccountBridge.signedIn
                                          ? (AIAccountBridge.email.length > 0
                                             ? AIAccountBridge.email : qsTr("ChatGPT account connected"))
                                          : qsTr("Use your Codex subscription without storing an API key in the project")
                                    font: Typography.caption
                                    color: control.SmoothUI.theme.res.textFillColorSecondary
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                            }

                            Rectangle {
                                Layout.preferredWidth: aiStatus.implicitWidth + 16
                                Layout.preferredHeight: 24
                                radius: 12
                                color: AIAccountBridge.signedIn
                                       ? control.SmoothUI.theme.res.systemFillColorSuccessBackground
                                       : control.SmoothUI.theme.res.subtleFillColorSecondary
                                Label {
                                    id: aiStatus
                                    anchors.centerIn: parent
                                    text: AIAccountBridge.signedIn
                                          ? qsTr("Signed In")
                                          : (AIAccountBridge.authState === AIAccountBridge.Authorizing
                                             ? qsTr("Waiting for Verification") : qsTr("Not Signed In"))
                                    font: Typography.caption
                                    color: AIAccountBridge.signedIn
                                           ? control.SmoothUI.theme.res.systemFillColorSuccess
                                           : control.SmoothUI.theme.res.textFillColorSecondary
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 1
                            color: control.SmoothUI.theme.res.dividerStrokeColorDefault
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 56
                            spacing: 12
                            visible: AIAccountBridge.authState === AIAccountBridge.Checking

                            ProgressRing {
                                Layout.preferredWidth: 24
                                Layout.preferredHeight: 24
                                indeterminate: true
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Label {
                                    text: qsTr("Checking Codex sign-in status")
                                    font: Typography.bodyStrong
                                }
                                Label {
                                    text: qsTr("Credentials are managed by Codex App Server")
                                    font: Typography.caption
                                    color: control.SmoothUI.theme.res.textFillColorSecondary
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            visible: AIAccountBridge.authState === AIAccountBridge.SignedOut

                            Label {
                                Layout.fillWidth: true
                                text: qsTr("After sign-in, AI chat uses your ChatGPT/Codex subscription through the local Codex App Server.")
                                wrapMode: Text.WordWrap
                                font: Typography.caption
                                color: control.SmoothUI.theme.res.textFillColorSecondary
                            }
                            Button {
                                text: qsTr("Sign in with ChatGPT/Codex")
                                icon.name: FluentIcons.graph_OpenInNewWindow
                                highlighted: true
                                onClicked: AIAccountBridge.startDeviceCodeLogin()
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            visible: AIAccountBridge.authState === AIAccountBridge.Authorizing

                            Label {
                                Layout.fillWidth: true
                                text: AIAccountBridge.userCode.length > 0
                                      ? qsTr("Enter the following code on the verification page")
                                      : qsTr("Requesting device code…")
                                font: Typography.caption
                                color: control.SmoothUI.theme.res.textFillColorSecondary
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 54
                                radius: control.SmoothUI.radius
                                visible: AIAccountBridge.userCode.length > 0
                                color: control.SmoothUI.theme.res.subtleFillColorSecondary
                                border.width: 1
                                border.color: control.SmoothUI.theme.res.cardStrokeColorDefault
                                Label {
                                    anchors.centerIn: parent
                                    text: AIAccountBridge.userCode
                                    font.pixelSize: 23
                                    font.bold: true
                                    font.letterSpacing: 2
                                    color: control.SmoothUI.theme.res.textFillColorPrimary
                                }
                            }

                            Label {
                                Layout.fillWidth: true
                                visible: AIAccountBridge.verificationUrl.length > 0
                                text: AIAccountBridge.verificationUrl
                                elide: Text.ElideMiddle
                                font: Typography.caption
                                color: control.SmoothUI.theme.accentColor.defaultBrushFor(control.SmoothUI.dark)
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Button {
                                    text: qsTr("Open Verification Page")
                                    highlighted: true
                                    enabled: AIAccountBridge.verificationUrl.length > 0
                                    onClicked: Qt.openUrlExternally(AIAccountBridge.verificationUrl)
                                }
                                Button {
                                    text: qsTr("Copy Verification Code")
                                    enabled: AIAccountBridge.userCode.length > 0
                                    onClicked: Tools.clipText(AIAccountBridge.userCode)
                                }
                                Item { Layout.fillWidth: true }
                                Button {
                                    text: qsTr("Cancel")
                                    onClicked: AIAccountBridge.cancelDeviceCodeLogin()
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            visible: AIAccountBridge.authState === AIAccountBridge.SignedIn

                            RowLayout {
                                Layout.fillWidth: true
                                Label {
                                    Layout.fillWidth: true
                                    text: AIAccountBridge.planType.length > 0
                                          ? qsTr("Subscription type: %1").arg(AIAccountBridge.planType)
                                          : qsTr("ChatGPT/Codex account connected")
                                    font: Typography.caption
                                    color: control.SmoothUI.theme.res.textFillColorSecondary
                                }
                                Button {
                                    text: qsTr("Sign Out of AI Account")
                                    onClicked: AIAccountBridge.logout()
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            visible: AIAccountBridge.authState === AIAccountBridge.Error

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: errorText.implicitHeight + 20
                                radius: control.SmoothUI.radius
                                color: control.SmoothUI.theme.res.systemFillColorCriticalBackground
                                Label {
                                    id: errorText
                                    anchors.fill: parent
                                    anchors.margins: 10
                                    text: AIAccountBridge.errorMessage
                                    wrapMode: Text.WordWrap
                                    font: Typography.caption
                                    color: control.SmoothUI.theme.res.systemFillColorCritical
                                }
                            }
                            Button {
                                text: qsTr("Check Again")
                                onClicked: AIAccountBridge.refreshAccount()
                            }
                        }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("ChatGPT/Codex sign-in and OpenAI Platform API billing are separate.")
                    horizontalAlignment: Text.AlignHCenter
                    font: Typography.caption
                    color: control.SmoothUI.theme.res.textFillColorTertiary
                }
            }
        }
    }
}
