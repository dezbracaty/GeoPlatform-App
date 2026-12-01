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
    readonly property var cadPointEditor: cadLayer.item ? cadLayer.item.editor : null
    required property QtObject workspaceContext
    signal workspaceRequested(string workspaceName)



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

                // 鼠标控制区域
                ControlMouseArea {
                    id: mouseControl
                    objectName: "print.viewport." + root.workspaceName + ".input"
                    anchors.fill: parent
                    rendererItem: threadRenderer
                }
            }

            Loader {
                id: cadLayer
                anchors.fill: threadRenderer
                z: 1
                active: root.renderActive && root.workspaceName !== "slicing"
                sourceComponent: Item {
                    clip: true
                    readonly property alias editor: cadPoints

                    CadPointOverlay {
                        id: cadPoints
                        viewId: threadRenderer.viewId
                    }

                    PanelSurface {
                        id: cadHover
                        objectName: "print.viewport.cadPoint.hover"
                        blocksPointerInput: false
                        readonly property var point: cadPoints.hover
                        visible: point.active === true
                        width: Math.min(276, parent.width)
                        height: hoverText.implicitHeight + 16
                        x: point.anchor ? Math.max(0, Math.min(parent.width - width, point.anchor.x + 13)) : 0
                        y: point.anchor ? Math.max(0, Math.min(parent.height - height, point.anchor.y - height - 10)) : 0
                        z: 3
                        surfaceRadius: 6
                        radius: surfaceRadius
                        color: root.SmoothUI.theme.res.cardBackgroundColor
                        border.width: 1
                        border.color: root.SmoothUI.theme.res.surfaceStrokeColorDefault
                        Label {
                            id: hoverText
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 8
                            text: cadHover.visible ? qsTr("%1 · STEP #%2").arg(cadHover.point.partName)
                                .arg(cadHover.point.sourceVertex) + "\n" + qsTr("Local XYZ (mm)  %1").arg(
                                    [cadHover.point.position.x, cadHover.point.position.y, cadHover.point.position.z].map(
                                        value => Number(value).toLocaleString(Qt.locale(), "f", 2)).join(" / ")) : ""
                            wrapMode: Text.Wrap
                            font: Typography.caption
                        }
                    }

                    Repeater {
                        model: cadPoints.markers
                        delegate: Rectangle {
                            required property var modelData
                            objectName: "print.viewport.cadPoint." + modelData.occurrenceId + "." + modelData.sourceVertex
                            x: modelData.position.x - width / 2
                            y: modelData.position.y - height / 2
                            width: cadPoints.markerDiameter
                            height: width
                            radius: width / 2
                            color: root.SmoothUI.theme.accentColor.defaultBrushFor(root.SmoothUI.dark)
                            scale: modelData.selected ? 1.45 : modelData.hovered ? 1.2 : 1
                            z: modelData.selected ? 2 : modelData.hovered ? 1 : 0
                            border.color: "white"
                            border.width: modelData.selected ? 2 : modelData.hovered ? 1.5 : 1
                        }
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
                property var modelExtensions: ["stl", "3mf", "step", "stp"]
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
                                var outcome = ModelFileController.importFromUi("file.import", {filePath: urls[i]})
                                if (outcome.accepted && outcome.success)
                                    accepted = true
                                else
                                    NotificationManager.showWarning(qsTr("Cannot import file"), outcome.error || qsTr("Import could not start."))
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
