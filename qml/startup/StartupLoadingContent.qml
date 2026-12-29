import QtQuick
import QtQuick.Controls as QQC
import "../components"

FocusScope {
    id: content
    objectName: "geoplatform.startup.content"
    focus: enabled
    required property bool animating
    readonly property bool dark: StartupState.loadingDark
    readonly property bool failed: StartupState.errorMessage.length > 0
    readonly property color backgroundColor: dark ? "#181b20" : "#f4f6f8"
    readonly property color foregroundColor: dark ? "#f3f5f8" : "#20242a"
    readonly property color mutedColor: dark ? "#b5bfce" : "#606975"
    readonly property color borderColor: dark ? "#414955" : "#d9dee7"
    readonly property color accentColor: dark ? "#6bb7f0" : "#0078d4"
    readonly property color errorColor: dark ? "#ff9b9b" : "#c43131"
    readonly property bool narrow: width < 384
    readonly property int inset: narrow ? 20 : 28
    readonly property bool shortWindow: height - actions.height < 185
    readonly property int verticalInset: shortWindow ? 8 : (narrow ? 20 : 24)
    // Recorded startup sessions still use the legacy glyph and its events.
    readonly property bool showLoadingGlyph: StartupState.replayMode
    readonly property int errorTextInset: 56
    readonly property int statusTop: separator.y + (shortWindow ? 7 : 14)
    implicitWidth: 420
    implicitHeight: (narrow ? 260 : 252) + (failed ? 52 : 0)

    onFailedChanged: {
        viewport.contentY = 0
        if (failed && enabled)
            errorText.forceActiveFocus(Qt.OtherFocusReason)
    }
    // Child controls handle navigation and activation before this scope
    // consumes remaining keys above the workspace.
    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) { event.accepted = true }
    Keys.onReleased: function(event) { event.accepted = true }

    component StartupButton: Rectangle {
        id: button
        required property string text
        property bool primary: false
        signal clicked()
        width: Math.min(actions.width, title.implicitWidth + (primary ? 26 : 12))
        height: 36
        radius: 5
        color: primary ? (content.dark ? "#282d36" : "#ffffff") : "transparent"
        border.color: button.activeFocus ? content.accentColor : content.borderColor
        border.width: primary || button.activeFocus ? 1 : 0
        opacity: pointer.containsMouse ? 0.8 : 1
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: button.text
        Accessible.onPressAction: button.clicked()
        Keys.onSpacePressed: button.clicked()
        Keys.onReturnPressed: button.clicked()
        Keys.onEnterPressed: button.clicked()
        Text {
            id: title
            anchors.centerIn: parent
            text: button.text
            color: button.primary ? content.foregroundColor : content.mutedColor
            font.pixelSize: 14
            font.weight: Font.Medium
        }
        MouseArea {
            id: pointer
            anchors.fill: parent
            hoverEnabled: true
            onClicked: button.clicked()
        }
    }

    Column {
        id: brand
        objectName: "geoplatform.startup.brand"
        x: content.inset
        y: content.verticalInset
        width: parent.width - 2 * content.inset
        height: 44
        Text {
            width: parent.width
            text: Application.displayName
            elide: Text.ElideRight
            font.pixelSize: 28
            font.weight: Font.DemiBold
            color: content.foregroundColor
            height: 30
        }
        Text {
            text: StartupState.version
            font.pixelSize: 12
            color: content.mutedColor
            height: 14
        }
    }

    Rectangle {
        id: separator
        objectName: "geoplatform.startup.separator"
        x: content.inset
        y: brand.y + brand.height + (content.shortWindow ? 6 : (content.narrow ? 12 : 16))
        width: parent.width - 2 * content.inset
        height: 1
        color: content.borderColor
    }

    Flickable {
        id: viewport
        objectName: "geoplatform.startup.statusViewport"
        x: content.inset
        y: content.statusTop + (content.failed ? status.height + 6 : 0)
        width: parent.width - 2 * content.inset
        height: Math.max(0, actions.y - y - 12)
        contentWidth: width
        contentHeight: message.height
        flickableDirection: Flickable.VerticalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        readonly property int scrollGutter: contentHeight > height ? 8 : 0
        QQC.ScrollBar.vertical: QQC.ScrollBar {
            width: 8
            policy: viewport.scrollGutter ? QQC.ScrollBar.AlwaysOn : QQC.ScrollBar.AlwaysOff
        }

        Column {
            id: message
            y: content.failed ? 0 : Math.max(0, Math.round((viewport.height - height) / 2))
            width: viewport.width
            spacing: 6

            onPositioningComplete: {
                if (slowHint.visible && height > viewport.height)
                    viewport.contentY = Math.min(slowHint.y, height - viewport.height)
            }

            Item {
                id: status
                readonly property int indicatorSpacing: indicator.width > 0 ? 8 : 0
                objectName: "geoplatform.startup.status"
                // Keep the failure heading above the scrolling details.
                parent: content.failed ? content : message
                x: content.failed ? content.inset : 0
                y: content.failed ? content.statusTop : 0
                width: viewport.width
                height: content.failed ? Math.max(32, stage.implicitHeight)
                                       : indicator.height + indicatorSpacing + stage.implicitHeight

                Item {
                    id: indicator
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: {
                        const preferred = content.shortWindow ? 32 : 44
                        if (!slowHint.visible)
                            return preferred
                        const textHeight = stage.implicitHeight + message.spacing + slowHint.implicitHeight
                        return Math.max(0, Math.min(preferred, viewport.width, viewport.height - textHeight - 8))
                    }
                    height: width
                    visible: !content.failed && width > 0

                    LoftMotion {
                        objectName: "geoplatform.startup.brandMotion"
                        anchors.fill: parent
                        implicitWidth: indicator.width
                        visible: !content.showLoadingGlyph
                        waiting: true
                        dark: content.dark
                        active: true
                        animate: content.animating && !StartupState.ready && !StartupState.stopped
                                 && !StartupState.replayMode
                    }
                    LoadingGlyph {
                        anchors.centerIn: parent
                        scale: Math.min(1, indicator.width / width)
                        visible: content.showLoadingGlyph
                        animating: content.animating && !content.failed && !StartupState.stopped
                                   && (!StartupState.reduceMotion || StartupState.replayMode)
                        accentColor: content.accentColor
                        mutedColor: content.mutedColor
                    }
                }
                Text {
                    width: 44
                    anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: Text.AlignHCenter
                    visible: content.failed
                    text: "!"
                    font.pixelSize: 22
                    font.weight: Font.DemiBold
                    color: content.errorColor
                }
                Text {
                    id: stage
                    objectName: "geoplatform.startup.stageText"
                    x: content.failed ? content.errorTextInset : 8
                    y: content.failed ? Math.round((parent.height - height) / 2)
                                      : indicator.height + status.indicatorSpacing
                    width: Math.max(0, parent.width - x - (content.failed ? 0 : 8))
                    horizontalAlignment: content.failed ? Text.AlignLeft : Text.AlignHCenter
                    text: StartupState.stageText
                    wrapMode: Text.Wrap
                    lineHeightMode: Text.FixedHeight
                    lineHeight: 20
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    color: content.foregroundColor
                }
            }

            Text {
                id: slowHint
                objectName: "geoplatform.startup.slowHint"
                x: 8
                width: Math.max(0, parent.width - 2 * x)
                horizontalAlignment: Text.AlignHCenter
                visible: StartupState.elapsedMs > 10000 && !content.failed
                text: qsTr("Startup is taking longer. See logs for details.")
                color: content.mutedColor
                font.pixelSize: 13
                wrapMode: Text.Wrap
                lineHeightMode: Text.FixedHeight
                lineHeight: 18
            }

            TextEdit {
                id: errorText
                objectName: "geoplatform.startup.errorText"
                x: content.errorTextInset
                width: parent.width - x - 8
                visible: content.failed
                text: StartupState.errorMessage
                textFormat: TextEdit.PlainText
                color: content.foregroundColor
                font.pixelSize: 13
                readOnly: true
                selectByMouse: true
                selectByKeyboard: true
                wrapMode: TextEdit.Wrap
                activeFocusOnTab: true
                KeyNavigation.priority: KeyNavigation.BeforeItem
                KeyNavigation.tab: logs
                KeyNavigation.backtab: exit
                Keys.onPressed: function(event) {
                    if (event.modifiers !== Qt.NoModifier) {
                        event.accepted = false
                        return
                    }
                    const end = Math.max(0, viewport.contentHeight - viewport.height)
                    let position = viewport.contentY
                    switch (event.key) {
                    case Qt.Key_Up: position -= 18; break
                    case Qt.Key_Down: position += 18; break
                    case Qt.Key_PageUp: position -= viewport.height; break
                    case Qt.Key_PageDown: position += viewport.height; break
                    case Qt.Key_Home: position = 0; break
                    case Qt.Key_End: position = end; break
                    default: event.accepted = false; return
                    }
                    viewport.contentY = Math.max(0, Math.min(end, position))
                    event.accepted = true
                }
            }
        }
    }

    Flow {
        id: actions
        objectName: "geoplatform.startup.actions"
        x: content.inset
        y: content.height - content.verticalInset - height
        width: parent.width - 2 * content.inset
        height: implicitHeight
        spacing: 8
        StartupButton {
            id: logs
            objectName: "geoplatform.startup.logs"
            focus: true
            text: qsTr("Logs")
            KeyNavigation.priority: KeyNavigation.BeforeItem
            KeyNavigation.tab: content.failed ? restart : exit
            KeyNavigation.backtab: content.failed ? errorText : exit
            onClicked: StartupState.showLogs()
        }
        Item {
            readonly property real spare: actions.width - logs.width - exit.width - 2 * actions.spacing
                                         - (restart.visible ? restart.width + actions.spacing : 0)
            width: Math.max(0, spare)
            height: 1
            visible: spare >= 0
        }
        StartupButton {
            id: restart
            objectName: "geoplatform.startup.restart"
            visible: content.failed
            text: qsTr("Restart")
            KeyNavigation.priority: KeyNavigation.BeforeItem
            KeyNavigation.tab: exit
            KeyNavigation.backtab: logs
            onClicked: StartupState.requestRestart()
        }
        StartupButton {
            id: exit
            objectName: "geoplatform.startup.exit"
            text: qsTr("Exit")
            primary: true
            KeyNavigation.priority: KeyNavigation.BeforeItem
            KeyNavigation.tab: content.failed ? errorText : logs
            KeyNavigation.backtab: content.failed ? restart : logs
            onClicked: StartupState.requestExit()
        }
    }
}
