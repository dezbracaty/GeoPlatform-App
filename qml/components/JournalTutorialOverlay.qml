import QtQuick
import QtQuick.Controls as QuickControls
import QtQuick.Shapes
import QtQuick.Window
import QtQuick.Templates as Controls
import Render 1.0

Item {
    id: root
    anchors.fill: parent
    // Named tutorial targets can live inside a modal Controls popup.
    z: Math.max(100000, (QuickControls.Overlay.overlay?.z ?? 0) + 1)
    enabled: false
    focus: false
    property point point
    property rect highlight
    property bool shown: false
    property bool pressedCue: false
    visible: shown && !(Window.window && Window.window.journalScreenshotFrame === true)
    function isHighlightable(item) {
        return item instanceof Controls.AbstractButton || item instanceof OrcaViewNavigator
    }

    Rectangle {
        x: root.highlight.x - 3
        y: root.highlight.y - 3
        width: root.highlight.width + 6
        height: root.highlight.height + 6
        visible: root.highlight.width > 0 && root.highlight.height > 0
        color: "#224da8ff"
        border.color: "#ffbb35"
        border.width: 3
        radius: 5
    }
    Item {
        x: root.point.x
        y: root.point.y
        Behavior on x { enabled: !root.pressedCue; NumberAnimation { duration: 220 } }
        Behavior on y { enabled: !root.pressedCue; NumberAnimation { duration: 220 } }
        Rectangle {
            x: -15; y: -15
            width: 30; height: 30
            radius: 15
            color: "#44ffb52b"
            border.color: "#ffbb35"
            border.width: 3
            visible: root.pressedCue
        }
        Shape {
            width: 26; height: 34
            ShapePath {
                strokeWidth: 2
                strokeColor: "#202632"
                fillColor: "#ffffff"
                startX: 1; startY: 1
                PathLine { x: 1; y: 27 }
                PathLine { x: 8; y: 20 }
                PathLine { x: 14; y: 32 }
                PathLine { x: 20; y: 29 }
                PathLine { x: 14; y: 17 }
                PathLine { x: 24; y: 17 }
                PathLine { x: 1; y: 1 }
            }
        }
    }
}
