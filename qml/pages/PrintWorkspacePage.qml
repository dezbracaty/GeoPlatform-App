import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform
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
                onViewIdChanged: {
                    plateButtons.clearButtonHover()
                    plateButtons.clearButtonPress()
                }

                // 鼠标控制区域
                ControlMouseArea {
                    id: mouseControl
                    objectName: "print.viewport." + root.workspaceName + ".input"
                    anchors.fill: parent
                    rendererItem: threadRenderer
                }

                MouseArea {
                    id: plateButtons
                    anchors.fill: parent
                    enabled: root.renderActive && threadRenderer.hasPresentedFrame
                    acceptedButtons: Qt.LeftButton
                    property var hoveredViewId: 0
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
                        if (hoveredViewId)
                            PrintBedToolbarInput.clearHover(hoveredViewId)
                        hoveredViewId = 0
                    }

                    Component.onDestruction: clearButtonHover()

                    HoverHandler {
                        enabled: plateButtons.enabled && !plateButtons.pressed
                            && !mouseControl.pressed && !dropArea.isDragging
                        cursorShape: plateButtons.hoveredViewId ? Qt.PointingHandCursor : undefined

                        function updateButtonHover() {
                            const view = threadRenderer.viewId
                            if (!enabled || !hovered || !view) {
                                plateButtons.clearButtonHover()
                                return
                            }
                            plateButtons.hoveredViewId = PrintBedToolbarInput.updateHover(view, point.position)
                                ? view : 0
                        }

                        onHoveredChanged: updateButtonHover()
                        onPointChanged: updateButtonHover()
                        onEnabledChanged: {
                            if (!enabled)
                                plateButtons.clearButtonHover()
                        }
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
                        threadRenderer.activateView()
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
                source: "qrc:/qt/qml/GPlatform/qml/workspaces/" + root.workspaceName + "/centralPart.qml"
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
