import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Templates as T
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform
import Render 1.0
import "../components"
import "../workspaces/normal/components"

Item {
    id: root
    SmoothUI.theme: Theme.of(root)

    // Each concrete page fixes these values once. Separate page instances own
    // separate renderers while sharing this pixel-identical presentation.
    property string workspaceName: "normal"
    property int rendererRole: ThreadRendererQmlItem.Compatibility
    property bool renderActive: true
    property bool initializeScene: false
    property alias renderer: threadRenderer
    readonly property var workspaceContent: centralFragmentLoader.item
    required property QtObject workspaceContext
    signal workspaceRequested(string workspaceName)
    signal plateRenameRequested(string printBedId, var viewId)



    property bool gridVisible: true
    property bool showBedBounds: true
    property string currentSettingsPanel: ""  // 当前打开的设置面板类型

    // 主布局 - 使用 RowLayout
    RowLayout {
        anchors.fill: parent
        spacing: 0

        // 中央视图区域
        Item {
            id: centralArea
            Layout.fillWidth: true
            Layout.fillHeight: true

            // 暴露 ThreadRendererQmlItem 引用
            property alias renderer: threadRenderer

            // VTK emits transparent pixels for the empty part of the view.
            // A DockWidget adds another composition boundary, so without an
            // explicit opaque backing those pixels fall through to the white
            // native window surface. Keep the canvas identical in live output
            // and QQuickWindow::grabWindow screenshots.
            Rectangle {
                anchors.fill: parent
                color: "#FFF4F6F8"
            }

            // Page-role-selected renderer
            ThreadRendererQmlItem {
                id: threadRenderer
                objectName: "print.viewport." + root.workspaceName + ".renderer"
                anchors.fill: parent
                rendererRole: root.rendererRole
                renderActive: root.renderActive
                function activateCameraInput() {
                    RenderViewBindings.activate(renderView)
                    mouseControl.forceActiveFocus(Qt.MouseFocusReason)
                }
                onRenderActiveChanged: {
                    if (!renderActive && plateButtons)
                        plateButtons.leaveButtonHover()
                }
                onViewIdChanged: {
                    plateButtons.leaveButtonHover()
                    plateButtons.clearButtonPress()
                }

                // 鼠标控制区域
                ControlMouseArea {
                    id: mouseControl
                    objectName: "print.viewport." + root.workspaceName + ".input"
                    anchors.fill: parent
                    rendererItem: threadRenderer
                    property point platePressPosition
                    property bool platePressMoved: false
                    Connections {
                        target: mouseControl
                        enabled: root.rendererRole === ThreadRendererQmlItem.Preview
                        function onPressed(mouse) {
                            mouseControl.platePressPosition = Qt.point(mouse.x, mouse.y)
                            mouseControl.platePressMoved = false
                        }
                        function onPositionChanged(mouse) {
                            if (mouseControl.pressed && PrintBedToolbarInput.exceedsDragThreshold(
                                    mouseControl.platePressPosition, Qt.point(mouse.x, mouse.y)))
                                mouseControl.platePressMoved = true
                        }
                    }
                    onClicked: function(mouse) {
                        if (root.rendererRole !== ThreadRendererQmlItem.Preview
                                || CalibrationBridge.previewActive || SlicingHandlerBridge.manualSupportActive
                                || TaskStateNotifier.isBusy || mouse.button !== Qt.LeftButton
                                || mouse.modifiers !== Qt.NoModifier || platePressMoved)
                            return
                        const bedId = PrintBedToolbarInput.plateAt(threadRenderer.viewId, Qt.point(mouse.x, mouse.y))
                        if (bedId && bedId !== SlicingPreviewBridge.currentPrintBedId)
                            ActionManager.triggerAction("plate.activate", {printBedId: bedId})
                    }
                }

                MouseArea {
                    id: plateButtons
                    anchors.fill: parent
                    enabled: root.renderActive && threadRenderer.hasPresentedFrame
                    acceptedButtons: Qt.LeftButton
                    property var hoveredViewId: 0
                    property var entry: null
                    property var lastPosition: null
                    property bool shownForEntry: false
                    property bool hintLocked: false
                    readonly property var viewportWindow: threadRenderer.Window.window
                    readonly property Item overlay: Controls.Overlay.overlay
                    readonly property bool popupOpen: overlay
                        ? overlay.children.some(item => item instanceof T.Page && item.visible)
                        : false
                    readonly property bool canHover: enabled && threadRenderer.visible
                        && !!viewportWindow && viewportWindow.visible && viewportWindow.active
                        && Qt.application.state === Qt.ApplicationActive
                        && !pressed && !mouseControl.pressed && !dropArea.isDragging
                        && !popupOpen && !FilePicker.busy

                    property var pressViewId: 0
                    property string pressBedId: ""
                    property string pressActionCode: ""
                    property point pressPosition

                    function clearButtonPress() {
                        pressViewId = 0
                        pressBedId = ""
                        pressActionCode = ""
                    }

                    function clearButtonHover() {
                        hoverDelay.stop()
                        hintAnimation.stop()
                        if (hoveredViewId)
                            PrintBedToolbarInput.clearHover(hoveredViewId)
                        hoveredViewId = 0
                    }

                    function leaveButtonHover() {
                        clearButtonHover()
                        entry = null
                        shownForEntry = false
                        lastPosition = null
                    }

                    function sameEntry(view, hit) {
                        return hit.hit && entry && entry.view === view
                            && entry.printBedId === hit.printBedId && entry.actionCode === hit.actionCode
                    }

                    function updateButtonHover(position) {
                        const view = threadRenderer.viewId
                        if (!view || (lastPosition && lastPosition.x === position.x
                                     && lastPosition.y === position.y))
                            return
                        lastPosition = position
                        const hit = PrintBedToolbarInput.updateHover(view, position)
                        hoveredViewId = hit.hit ? view : 0
                        if (!sameEntry(view, hit)) {
                            hoverDelay.stop()
                            hintAnimation.stop()
                            entry = hit.hit ? {view: view, printBedId: hit.printBedId,
                                               actionCode: hit.actionCode} : null
                            shownForEntry = false
                        }
                        if (entry && !shownForEntry)
                            hoverDelay.start()
                    }

                    Component.onDestruction: {
                        if (hoveredViewId)
                            PrintBedToolbarInput.clearHover(hoveredViewId)
                    }

                    Connections {
                        target: mouseControl
                        function onWheel() { plateButtons.clearButtonHover() }
                    }

                    Timer {
                        id: hoverDelay
                        interval: Theme.tooltipDelay
                        onTriggered: {
                            if (!plateButtons.canHover || !plateHover.hovered
                                    || !plateButtons.entry || plateButtons.shownForEntry)
                                return
                            const view = threadRenderer.viewId
                            const hit = PrintBedToolbarInput.updateHover(view, plateButtons.lastPosition)
                            if (!plateButtons.sameEntry(view, hit)) {
                                plateButtons.clearButtonHover()
                                plateButtons.entry = null
                                return
                            }
                            plateButtons.hintLocked = hit.locked
                            if (!hint.fits)
                                return
                            plateButtons.shownForEntry = true
                            hintAnimation.start()
                        }
                    }

                    HoverHandler {
                        id: plateHover
                        enabled: plateButtons.canHover
                        // Share the viewport's hover delivery so toolbar observation
                        // does not mask unpressed mouse movement in ControlMouseArea.
                        parent: mouseControl
                        cursorShape: plateButtons.hoveredViewId ? Qt.PointingHandCursor : undefined

                        onPointChanged: if (enabled && hovered) plateButtons.updateButtonHover(point.position)
                        onHoveredChanged: if (enabled && !hovered) plateButtons.leaveButtonHover()
                        onEnabledChanged: if (!enabled) plateButtons.clearButtonHover()
                    }
                    onPressed: function(mouse) {
                        plateButtons.clearButtonHover()
                        clearButtonPress()
                        const view = threadRenderer.viewId
                        const position = Qt.point(mouse.x, mouse.y)
                        const hit = !mouseControl.pressed && view
                            ? PrintBedToolbarInput.buttonAt(view, position) : null
                        mouse.accepted = hit !== null && hit.hit
                        if (!mouse.accepted)
                            return
                        if (hit.actionCode) {
                            pressViewId = view
                            pressBedId = hit.printBedId
                            pressActionCode = hit.actionCode
                            pressPosition = position
                        }
                        RenderViewBindings.activate(threadRenderer.renderView)
                    }
                    onPositionChanged: function(mouse) {
                        if (pressBedId && PrintBedToolbarInput.exceedsDragThreshold(
                                pressPosition, Qt.point(mouse.x, mouse.y)))
                            clearButtonPress()
                    }
                    onReleased: function(mouse) {
                        const view = pressViewId
                        const bedId = pressBedId
                        const action = pressActionCode
                        clearButtonPress()
                        const position = Qt.point(mouse.x, mouse.y)
                        if (!enabled || !action || threadRenderer.viewId !== view
                                || PrintBedToolbarInput.exceedsDragThreshold(pressPosition, position))
                            return
                        const hit = PrintBedToolbarInput.buttonAt(view, position)
                        if (hit.actionCode !== action || hit.printBedId !== bedId)
                            return
                        if (action === "plate.rename")
                            root.plateRenameRequested(bedId, view)
                        else
                            ActionManager.triggerAction(action, {printBedId: bedId})
                    }
                    onExited: clearButtonPress()
                    onCanceled: clearButtonPress()
                    onEnabledChanged: {
                        if (!enabled)
                            clearButtonPress()
                    }
                }
            }

            // UI 层
            Loader {
                id: centralFragmentLoader
                anchors.fill: parent
                z: 50
                source: "qrc:/qt/qml/GeoPlatform/qml/workspaces/" + root.workspaceName + "/centralPart.qml"
            }

            AppSurface {
                id: hint
                objectName: "print.viewport." + root.workspaceName + ".plateTooltip"
                z: 51
                backgroundHoverEnabled: false
                opacity: 0
                readonly property point pointer: plateButtons.lastPosition || Qt.point(0, 0)
                readonly property int gap: PrintWorkspaceStyle.space8
                readonly property int paddingX: PrintWorkspaceStyle.space12
                readonly property bool fitsBelow: pointer.y + gap + height <= centralArea.height - gap
                readonly property bool fits: width > 2 * paddingX && (fitsBelow || y >= gap)
                width: Math.min(caption.implicitWidth + 2 * paddingX,
                                Math.max(0, centralArea.width - 2 * gap))
                height: caption.implicitHeight + 2 * gap
                x: Math.max(gap, Math.min(centralArea.width - width - gap,
                        pointer.x + gap + width <= centralArea.width - gap
                            ? pointer.x + gap : pointer.x - gap - width))
                y: fitsBelow ? pointer.y + gap : pointer.y - gap - height
                visible: hintAnimation.running && fits

                Text {
                    id: caption
                    x: hint.paddingX
                    y: hint.gap
                    width: Math.max(0, hint.width - 2 * x)
                    font: Typography.body
                    color: hint.SmoothUI.theme.res.textFillColorPrimary
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: {
                        switch (plateButtons.entry ? plateButtons.entry.actionCode : "") {
                        case "plate.add": return qsTr("Add Print Plate")
                        case "plate.delete": return qsTr("Delete Print Plate")
                        case "model.autoOrient": return qsTr("Auto Orient Models on This Plate")
                        case "plate.toggle_lock":
                            return plateButtons.hintLocked ? qsTr("Unlock Print Plate") : qsTr("Lock Print Plate")
                        case "plate.rename": return qsTr("Rename Print Plate")
                        case "plate.move_to_front": return qsTr("Move Print Plate to Front")
                        default: return ""
                        }
                    }
                }

                SequentialAnimation {
                    id: hintAnimation
                    NumberAnimation {
                        target: hint
                        property: "opacity"
                        from: 0
                        to: 1
                        duration: Theme.fasterAnimationDuration
                    }
                    PauseAnimation { duration: 3000 }
                    NumberAnimation {
                        target: hint
                        property: "opacity"
                        from: 1
                        to: 0
                        duration: Theme.fasterAnimationDuration
                    }
                }
            }

            // 拖拽文件支持
            DropArea {
                id: dropArea
                anchors.fill: parent
                z: 100

                property bool isDragging: false
                property string dragFileType: ""  // "model" or "gcode"

                // 支持的文件扩展名
                property var modelExtensions: ["stl", "3mf"]
                property var gcodeExtensions: ["gcode"]

                // 检查文件类型
                function getFileType(url) {
                    var path = url.toString()
                    // 移除 file:/// 前缀
                    if (path.startsWith("file:///")) {
                        path = path.substring(7)
                    } else if (path.startsWith("file://")) {
                        path = path.substring(7)
                    }

                    var ext = path.split('.').pop().toLowerCase()

                    if (modelExtensions.indexOf(ext) !== -1) {
                        return "model"
                    } else if (gcodeExtensions.indexOf(ext) !== -1) {
                        return "gcode"
                    }
                    return ""
                }

                onEntered: function(drag) {
                    if (drag.hasUrls) {
                        var urls = drag.urls
                        for (var i = 0; i < urls.length; i++) {
                            var fileType = getFileType(urls[i])
                            if (fileType !== "") {
                                isDragging = true
                                dragFileType = fileType
                                drag.accepted = true
                                return
                            }
                        }
                    }
                    drag.accepted = false
                }

                onExited: {
                    isDragging = false
                    dragFileType = ""
                }

                onDropped: function(drop) {
                    if (drop.hasUrls) {
                        var urls = drop.urls
                        var accepted = false
                        for (var i = 0; i < urls.length; i++) {
                            var fileType = getFileType(urls[i])
                            if (fileType !== "") {
                                if (ActionManager.triggerAction("file.import", {filePath: urls[i]}))
                                    accepted = true
                                else
                                    console.error("File import failed:", JSON.stringify(ActionManager.lastActionOutcome()))
                            }
                        }
                        drop.accepted = accepted
                    } else {
                        drop.accepted = false
                    }
                    isDragging = false
                    dragFileType = ""
                }

                // 拖拽提示覆盖层
                Rectangle {
                    anchors.fill: parent
                    color: root.SmoothUI.theme.res.smokeFillColorDefault
                    visible: dropArea.isDragging
                    z: 1000

                    Rectangle {
                        anchors.centerIn: parent
                        width: 300
                        height: 150
                        radius: Theme.dialogRadius
                        color: root.SmoothUI.theme.res.cardBackgroundColor
                        border.color: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
                        border.width: 2

                        Column {
                            anchors.centerIn: parent
                            spacing: 16

                            // 图标
                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: dropArea.dragFileType === "gcode" ? "\uE8E5" : "\uE8E4"  // 文档或模型图标
                                font.family: "Segoe Fluent Icons"
                                font.pixelSize: 48
                                color: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
                            }

                            // 提示文字
                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: dropArea.dragFileType === "gcode" ?
                                    qsTr("Drop to load a G-code file") :
                                    qsTr("Drop to import a model file")
                                font: Typography.subtitle
                                color: root.SmoothUI.theme.res.textFillColorPrimary
                            }

                            // 文件类型说明
                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: dropArea.dragFileType === "gcode" ?
                                    qsTr("Supports .gcode files") :
                                    qsTr("Supports .stl files")
                                font: Typography.caption
                                color: root.SmoothUI.theme.res.textFillColorSecondary
                            }
                        }
                    }
                }
            }
        }

    }

}
