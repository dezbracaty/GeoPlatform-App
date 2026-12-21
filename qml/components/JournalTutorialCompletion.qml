import QtQuick
import SmoothUI.Controls

FocusScope {
    id: completion
    objectName: "gplatform.tutorial.completion"
    signal dismissed()
    property int dismissalKey: Qt.Key_unknown

    Keys.priority: Keys.BeforeItem
    Keys.onShortcutOverride: function(event) { event.accepted = true }
    Keys.onPressed: function(event) {
        event.accepted = true
        if (!event.isAutoRepeat && completion.dismissalKey === Qt.Key_unknown)
            completion.dismissalKey = event.key
    }
    Keys.onReleased: function(event) {
        event.accepted = true
        if (!event.isAutoRepeat && completion.dismissalKey !== Qt.Key_unknown
            && event.key === completion.dismissalKey)
            completion.dismissed()
    }
    onActiveFocusChanged: {
        if (!activeFocus)
            dismissalKey = Qt.Key_unknown
    }

    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0; color: "#e60d1624" }
            GradientStop { position: 0.20; color: "#b80d1624" }
            GradientStop { position: 0.49; color: "#970d1624" }
            GradientStop { position: 1; color: "#920d1624" }
        }
    }

    Column {
        anchors.centerIn: parent
        spacing: 10

        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 52
            height: width
            radius: width / 2
            color: "#4095ceff"
            border.color: "#c4c6e5ff"
            Icon {
                anchors.centerIn: parent
                width: 24
                height: width
                source: FluentIcons.graph_CheckMark
                color: "#f0f8ff"
            }
        }

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Demonstration complete")
            font: Typography.titleLarge
            color: "white"
            Accessible.role: Accessible.Heading
        }

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Press any key or click anywhere to return")
            font: Typography.bodyLarge
            color: "#f5f9ff"
        }
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        preventStealing: true
        onClicked: completion.dismissed()
        onWheel: function(event) { event.accepted = true }
    }
}
