import QtQuick
import QtTest
import "../../../App/qml/components" as Components

Item {
    width: 76
    height: 430

    Components.VerticalPushRangeSlider {
        id: slider
        anchors.fill: parent
        minimumValue: 0
        maximumValue: 100
        startValue: 20
        endValue: 80

        onRangeMoved: function(start, end) {
            startValue = start
            endValue = end
            console.info("rangeMoved start=" + start + " end=" + end)
        }
    }

    TestCase {
        name: "VerticalPushRangeSlider"
        when: windowShown

        function init() {
            slider.startValue = 20
            slider.endValue = 80
            wait(0)
        }

        function handlePoint(handle) {
            return slider.mapFromItem(handle,
                                      handle.width / 2,
                                      handle.height / 2)
        }

        function valueDeltaInPixels(valueDelta) {
            return valueDelta * slider.travelLength
                    / (slider.maximumValue - slider.minimumValue)
        }

        function test_start_pushes_end_upward_and_reverse_reopens() {
            slider.startValue = 20
            slider.endValue = 50
            wait(0)
            var point = handlePoint(slider.firstHandleItem)

            mousePress(slider, point.x, point.y, Qt.LeftButton)
            mouseMove(slider,
                      point.x,
                      point.y - valueDeltaInPixels(50))
            compare(slider.startValue, 70)
            compare(slider.endValue, 70)
            console.info("start pushed end upward to 70")

            mouseMove(slider,
                      point.x,
                      point.y - valueDeltaInPixels(20))
            compare(slider.startValue, 40)
            compare(slider.endValue, 70)
            console.info("start reversed and reopened range 40..70")
            mouseRelease(slider,
                         point.x,
                         point.y - valueDeltaInPixels(20),
                         Qt.LeftButton)
        }

        function test_end_pushes_start_downward_and_reverse_reopens() {
            slider.startValue = 50
            slider.endValue = 80
            wait(0)
            var point = handlePoint(slider.secondHandleItem)

            mousePress(slider, point.x, point.y, Qt.LeftButton)
            mouseMove(slider,
                      point.x,
                      point.y + valueDeltaInPixels(50))
            compare(slider.startValue, 30)
            compare(slider.endValue, 30)
            console.info("end pushed start downward to 30")

            mouseMove(slider,
                      point.x,
                      point.y + valueDeltaInPixels(20))
            compare(slider.startValue, 30)
            compare(slider.endValue, 60)
            console.info("end reversed and reopened range 30..60")
            mouseRelease(slider,
                         point.x,
                         point.y + valueDeltaInPixels(20),
                         Qt.LeftButton)
        }

        function test_boundaries_and_order_are_preserved() {
            slider.startValue = 10
            slider.endValue = 20
            wait(0)
            var startPoint = handlePoint(slider.firstHandleItem)
            mousePress(slider, startPoint.x, startPoint.y, Qt.LeftButton)
            mouseMove(slider, startPoint.x, -1000)
            compare(slider.startValue, 100)
            compare(slider.endValue, 100)
            mouseRelease(slider, startPoint.x, -1000, Qt.LeftButton)

            slider.startValue = 80
            slider.endValue = 90
            wait(0)
            var endPoint = handlePoint(slider.secondHandleItem)
            mousePress(slider, endPoint.x, endPoint.y, Qt.LeftButton)
            mouseMove(slider, endPoint.x, 1000)
            compare(slider.startValue, 0)
            compare(slider.endValue, 0)
            mouseRelease(slider, endPoint.x, 1000, Qt.LeftButton)
            console.info("boundary pushes preserved ordered ranges 100..100 and 0..0")
        }

        function test_equal_handles_remain_independently_draggable() {
            slider.startValue = 50
            slider.endValue = 50
            wait(0)

            var startPoint = handlePoint(slider.firstHandleItem)
            mousePress(slider, startPoint.x, startPoint.y, Qt.LeftButton)
            mouseMove(slider,
                      startPoint.x,
                      startPoint.y + valueDeltaInPixels(10))
            compare(slider.startValue, 40)
            compare(slider.endValue, 50)
            mouseRelease(slider,
                         startPoint.x,
                         startPoint.y + valueDeltaInPixels(10),
                         Qt.LeftButton)

            slider.startValue = 50
            slider.endValue = 50
            wait(0)
            var endPoint = handlePoint(slider.secondHandleItem)
            mousePress(slider, endPoint.x, endPoint.y, Qt.LeftButton)
            mouseMove(slider,
                      endPoint.x,
                      endPoint.y - valueDeltaInPixels(10))
            compare(slider.startValue, 50)
            compare(slider.endValue, 60)
            mouseRelease(slider,
                         endPoint.x,
                         endPoint.y - valueDeltaInPixels(10),
                         Qt.LeftButton)
            console.info("equal handles separated independently to 40..50 and 50..60")
        }
    }
}
