import QtQuick

Item {
    id: motion
    required property bool dark
    required property bool active
    required property bool animate
    property bool waiting: false
    property bool staticFrame: false

    implicitWidth: waiting ? 32 : 44
    implicitHeight: implicitWidth

    readonly property bool canAnimate: active && animate && visible && !!Window.window
        && Window.window.visible && Window.window.visibility !== Window.Minimized
    readonly property bool motionRequested: canAnimate && (waiting || !launchSettled)
    readonly property bool showAnimation: !staticFrame && player.item !== null
        && player.item.status === AnimatedImage.Ready && player.item.frameCount > 1

    property bool launchStarted: false
    property bool launchSettled: false

    onCanAnimateChanged: {
        if (!canAnimate) {
            reveal.elapsed = false
            if (launchStarted)
                launchSettled = true
        }
    }

    // The view starts work as soon as the waiting card has been painted.
    // Delay only the decorative animation and show the static mark meanwhile.
    Timer {
        id: reveal
        interval: 160
        running: motion.waiting && motion.canAnimate && !elapsed
        property bool elapsed: false
        onTriggered: elapsed = true
    }

    Image {
        anchors.fill: parent
        visible: !motion.showAnimation && (!motion.waiting || motion.active)
        fillMode: Image.PreserveAspectFit
        source: "../../res/images/startup-logo" + (motion.dark ? "-dark.png" : ".png")
    }

    Loader {
        id: player
        anchors.fill: parent
        active: motion.motionRequested && (!motion.waiting || reveal.elapsed)
        sourceComponent: AnimatedImage {
            visible: motion.showAnimation
            fillMode: Image.PreserveAspectFit
            paused: motion.staticFrame

            // Cache only the scaled frames for this visible playback.
            cache: true
            sourceSize: {
                const pixels = Math.ceil(motion.implicitWidth * Screen.devicePixelRatio)
                return Qt.size(pixels, pixels)
            }
            source: "../../res/images/loft-motion/" + (motion.dark ? "Dark/" : "Light/")
                    + (motion.waiting ? "Wait-512.webp" : "Launch-512.webp")

            onStatusChanged: {
                if (motion.waiting)
                    return
                if (status === AnimatedImage.Ready && frameCount > 1)
                    motion.launchStarted = true
                else if (status === AnimatedImage.Error)
                    // A synchronous decode failure can be reported while
                    // the Loader is still evaluating its active binding.
                    Qt.callLater(() => { motion.launchSettled = true })
            }
            onPlayingChanged: {
                if (!motion.waiting && motion.launchStarted && !playing)
                    motion.launchSettled = true
            }
        }
    }
}
