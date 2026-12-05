pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtWebChannel
import QtWebEngine
Window {
    id: loginWindow
    required property var authorization
    property string requestId
    property string loadError
    signal cancellationRequested()

    title: qsTr("Bambu Lab Sign In")
    width: Math.min(650, Screen.desktopAvailableWidth)
    height: Math.min(840, Screen.desktopAvailableHeight)
    flags: Qt.Dialog | Qt.WindowTitleHint | Qt.WindowSystemMenuHint | Qt.WindowCloseButtonHint
    modality: Qt.WindowModal
    readonly property bool requestActive: requestId.length > 0
        && authorization.authorizationRequest === requestId
        && authorization.authorizationUrl.toString().length > 0
    visible: requestActive
    onClosing: {
        if (requestActive)
            cancellationRequested()
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        onActivated: loginWindow.close()
    }

    QtObject {
        id: pageBridge
        WebChannel.id: "bambu"

        function accepts(origin, requestId) {
            return loginWindow.requestActive && requestId === loginWindow.requestId
                && origin === loginWindow.authorization.authorizationOrigin
                && loginWindow.authorization.allowsAuthorizationUrl(browser.url)
        }

        function ready(origin, requestId) {
            if (accepts(origin, requestId))
                console.info("Bambu authorization WebChannel connected to the approved main frame")
        }

        function receive(origin, message, requestId) {
            const authorization = loginWindow.authorization
            if (!accepts(origin, requestId))
                return

            const reply = authorization.receiveMessage(origin, message, requestId)
            if (reply.length > 0) {
                browser.runJavaScript("if (window.location.origin === "
                                      + JSON.stringify(authorization.authorizationOrigin)
                                      + ") { " + reply + "; }")
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 8

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: loginWindow.loadError || loginWindow.authorization.authorizationError
            }
            Button {
                objectName: "bambuAuthorizationCancel"
                text: qsTr("Cancel")
                onClicked: loginWindow.close()
            }
        }

        WebEngineView {
            id: browser
            objectName: "bambuAuthorizationWebView"
            Layout.fillWidth: true
            Layout.fillHeight: true
            profile: WebEngineProfile {
                offTheRecord: true
                httpUserAgent: {
                    const client = loginWindow.authorization.authorizationUserAgent
                    // OrcaSlicer v2.5.3 GUI_App::get_bbl_client_version uses version.inc's
                    // SLIC3R_VERSION for ticket-capable plug-ins, as required by this agent.
                    const version = "02.08.01.55"
                    const base = client.startsWith("Mozilla/") ? client : WebEngine.defaultProfile.httpUserAgent + " " + client
                    const mode = Qt.styleHints.colorScheme === Qt.ColorScheme.Dark ? "dark" : "light"
                    const language = Qt.locale().name.split("_")[0]
                    return `${base} BBL-Slicer/v${version} (${mode}) BBL-Language/${language}`
                }
            }
            webChannel: WebChannel { registeredObjects: [pageBridge] }
            webChannelWorld: WebEngineScript.ApplicationWorld
            settings.javascriptCanOpenWindows: false
            settings.localContentCanAccessRemoteUrls: false
            settings.localContentCanAccessFileUrls: false
            onNavigationRequested: function(request) {
                if (request.isMainFrame && !loginWindow.authorization.allowsAuthorizationUrl(request.url))
                    request.reject()
            }
            onLoadingChanged: function(request) {
                if (request.status === WebEngineView.LoadFailedStatus)
                    loginWindow.loadError = qsTr("Could not load the Bambu Lab sign-in page.")
                else if (request.status === WebEngineView.LoadSucceededStatus)
                    loginWindow.loadError = ""
            }
        }
    }

    Component.onCompleted: {
        requestId = authorization.authorizationRequest
        const origin = JSON.stringify(authorization.authorizationOrigin)
        const request = JSON.stringify(requestId)
        // The pinned wxWebViewWebKit registers wx under messageHandlers and
        // aliases it as window.wx. Both names enter the same isolated bridge.
        const webkitAlias = Qt.platform.os === "osx"
            ? "const webkit = window.webkit || (window.webkit = {});"
                + "const handlers = webkit.messageHandlers || (webkit.messageHandlers = {});"
                + "handlers.wx = window.wx;"
            : ""
        browser.userScripts.collection = [
            {
                name: "BambuPageMessage",
                worldId: WebEngineScript.MainWorld,
                injectionPoint: WebEngineScript.DocumentCreation,
                runsOnSubFrames: false,
                sourceCode: "if (window.location.origin === " + origin + ") {"
                    + "window.wx = { postMessage: function(message) {"
                    + "document.dispatchEvent(new CustomEvent('gplatform-bambu-message', {"
                    + "detail: typeof message === 'string' ? message : JSON.stringify(message)})); } };"
                    + webkitAlias + "}"
            },
            {
                name: "BambuWebChannel",
                worldId: WebEngineScript.ApplicationWorld,
                injectionPoint: WebEngineScript.DocumentCreation,
                runsOnSubFrames: false,
                sourceUrl: "qrc:///qtwebchannel/qwebchannel.js"
            },
            {
                name: "BambuAuthorization",
                worldId: WebEngineScript.ApplicationWorld,
                injectionPoint: WebEngineScript.DocumentCreation,
                runsOnSubFrames: false,
                sourceCode: "(function() {"
                    + "if (window.location.origin !== " + origin + ") return;"
                    + "const request = " + request + "; let bridge; const pending = [];"
                    + "document.addEventListener('gplatform-bambu-message', function(event) {"
                    + "if (event.target !== document || typeof event.detail !== 'string') return;"
                    + "if (bridge) bridge.receive(window.location.origin, event.detail, request);"
                    + "else pending.push(event.detail); });"
                    + "document.addEventListener('DOMContentLoaded', function() {"
                    + "new QWebChannel(qt.webChannelTransport, function(channel) {"
                    + "bridge = channel.objects.bambu;"
                    + "bridge.ready(window.location.origin, request);"
                    + "for (const message of pending) bridge.receive(window.location.origin, message, request);"
                    + "pending.length = 0; }); }, {once: true}); })();"
            }
        ]
        browser.url = authorization.authorizationUrl
    }
}
