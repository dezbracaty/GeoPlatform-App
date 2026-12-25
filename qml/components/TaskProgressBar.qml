import QtQuick
import SmoothUI
import GeoPlatform

ProgressBar {
    id: bar

    required property real fraction
    required property string progressKey
    readonly property real boundedFraction: Math.max(0, Math.min(1, fraction))
    readonly property bool animateFill: visible && !StartupState.reduceMotion
        && !!Window.window && Window.window.visible
        && Window.window.visibility !== Window.Minimized
        && !Window.window.journalScreenshotFrame

    property string displayedKey: ""
    readonly property var sample: [progressKey, boundedFraction, animateFill]

    function updateFill() {
        fillTransition.stop()
        if (animateFill && displayedKey === progressKey && boundedFraction > value) {
            fillTransition.from = value
            fillTransition.to = boundedFraction
            fillTransition.start()
        } else {
            value = boundedFraction
        }
        displayedKey = progressKey
    }

    onSampleChanged: updateFill()
    Component.onCompleted: updateFill()

    from: 0
    to: 1

    NumberAnimation {
        id: fillTransition
        target: bar
        property: "value"
        duration: 140
        easing.type: Easing.OutCubic
    }
}
