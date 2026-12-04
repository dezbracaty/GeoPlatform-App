import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform 1.0
import Render 1.0
import "../../../components"

ToolbarSurface {
    id: leftPrintToolbar
    width: PrintWorkspaceStyle.toolbarWidth
    height: toolbarColumn.implicitHeight + PrintWorkspaceStyle.space8 * 2

    // 属性声明 - 从父组件传递
    property bool gridVisible: true
    property bool showBedBounds: true
    readonly property var guideGroups: [fileGroupButton, viewGroupButton, transformGroupButton,
                                       editGroupButton, sliceGroupButton]

    signal analyzeMeshRequested()

    ScrollView {
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        anchors.fill: parent
        anchors.leftMargin: PrintWorkspaceStyle.space8
        anchors.rightMargin: PrintWorkspaceStyle.space8
        anchors.topMargin: PrintWorkspaceStyle.space8
        anchors.bottomMargin: PrintWorkspaceStyle.space8

        Column {
            id: toolbarColumn
            width: leftPrintToolbar.width - PrintWorkspaceStyle.space8 * 2
            spacing: PrintWorkspaceStyle.space8

            // ==================== File 分组 ====================
            HoverExpandableButton {
                id: fileGroupButton
                objectName: "print.toolbar.file"
                icon.name: FluentIcons.graph_Document
                tooltip: qsTr("File")
                expandItems: [
                    {
                        targetName: "print.toolbar.file.import",
                        icon: FluentIcons.graph_Import,
                        text: qsTr("Import…"),
                        tooltip: qsTr("Import model or GCode file"),
                        enabled: true,
                        action: function() {
                            Global.starter.chooseModel({});
                        }
                    },
                    {
                        targetName: "print.toolbar.file.exportSelectedStl",
                        icon: FluentIcons.graph_Export,
                        text: qsTr("Export STL"),
                        tooltip: qsTr("Export selected model as STL"),
                        enabled: ModelFileController.canExportSelection,
                        action: function() {
                            Global.starter.exportModels("selection", "stl", false, false);
                        }
                    },
                    {
                        targetName: "print.toolbar.file.saveProject",
                        icon: FluentIcons.graph_Save,
                        text: qsTr("Save Project"),
                        tooltip: qsTr("Save current project"),
                        enabled: ModelFileController.canSaveProject,
                        action: function() {
                            Global.starter.exportModels("project", "3mf", false, false);
                        }
                    },
                    {
                        targetName: "print.toolbar.file.openProject",
                        icon: FluentIcons.graph_FolderOpen,
                        text: qsTr("Open 3MF"),
                        tooltip: qsTr("Open 3MF"),
                        enabled: true,
                        action: function() {
                            Global.starter.chooseThreeMf({});
                        }
                    }
                ]
                expandDirection: 0
                hoverDelay: 300
                hideDelay: 100
            }

            // 分隔线
            Rectangle {
                width: parent.width
                height: 1
                color: Theme.res.dividerStrokeColorDefault
            }

            // ==================== View 分组 ====================
            HoverExpandableButton {
                id: viewGroupButton
                objectName: "print.toolbar.view"
                icon.name: FluentIcons.graph_View
                tooltip: qsTr("View")
                expandItems: [
                    {
                        icon: FluentIcons.graph_Refresh,
                        text: qsTr("Reset Camera"),
                        tooltip: qsTr("Reset camera to default position"),
                        enabled: true,
                        action: function() {
                            ActionManager.triggerAction("camera.reset", {});
                        }
                    },
                    {
                        icon: FluentIcons.graph_Zoom,
                        text: qsTr("Zoom to Fit"),
                        tooltip: qsTr("Zoom camera to fit all objects (0)"),
                        enabled: true,
                        action: function() {
                            ActionManager.triggerAction("camera.reset", {});
                        }
                    },
                    {
                        icon: FluentIcons.graph_GridView,
                        text: gridVisible ? qsTr("Hide Grid") : qsTr("Show Grid"),
                        tooltip: qsTr("Show or hide print bed grid"),
                        enabled: true,
                        action: function() {
                            gridVisible = !gridVisible;
                            ActionManager.triggerAction("printbed.update.grid", {
                                "showGrid": gridVisible
                            });
                        }
                    },
                    {
                        icon: FluentIcons.graph_Stop,
                        text: showBedBounds ? qsTr("Hide Bounds") : qsTr("Show Bounds"),
                        tooltip: qsTr("Show or hide print volume"),
                        enabled: true,
                        action: function() {
                            showBedBounds = !showBedBounds;
                            ActionManager.triggerAction("printbed.update.bounds", {
                                "showBounds": showBedBounds
                            });
                        }
                    }
                ]
                expandDirection: 0
                hoverDelay: 300
                hideDelay: 100
            }

            // 分隔线
            Rectangle {
                width: parent.width
                height: 1
                color: Theme.res.dividerStrokeColorDefault
            }

            // ==================== Transform 分组 ====================
            HoverExpandableButton {
                id: transformGroupButton
                objectName: "print.toolbar.transform"
                // Match Orca's approximate visible glyph size in the transform menu.
                readonly property int toolIconSize: 32
                icon.name: FluentIcons.graph_Move
                checked: SelectionBridge.hasTranslateWidget
                         || SelectionBridge.hasOrientationWidget
                         || SelectionBridge.hasScaleWidget
                tooltip: qsTr("Transform")
                expandItems: [
                    {
                        icon: FluentIcons.graph_Move,
                        text: qsTr("Move"),
                        targetName: "print.toolbar.transform.move",
                        rowHeight: PrintWorkspaceStyle.toolbarButtonSize,
                        iconSize: transformGroupButton.toolIconSize,
                        active: SelectionBridge.hasTranslateWidget,
                        tooltip: qsTr("Move selected model (Alt+M)"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            if (SelectionBridge.hasTranslateWidget) {
                                ActionManager.triggerAction("model.remove_translate_widget", {});
                            } else {
                                ActionManager.triggerAction("model.translate", {
                                    "modelId": SelectionBridge.selectedId
                                });
                            }
                        }
                    },
                    {
                        icon: FluentIcons.graph_Rotate,
                        text: qsTr("Rotate"),
                        targetName: "print.toolbar.transform.rotate",
                        rowHeight: PrintWorkspaceStyle.toolbarButtonSize,
                        iconSize: transformGroupButton.toolIconSize,
                        active: SelectionBridge.hasOrientationWidget,
                        tooltip: qsTr("Rotate selected model (Alt+R)"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            if (SelectionBridge.hasOrientationWidget) {
                                ActionManager.triggerAction("model.remove_orientation_widget", {});
                            } else {
                                ActionManager.triggerAction("model.rotate", {
                                    "modelId": SelectionBridge.selectedId
                                });
                            }
                        }
                    },
                    {
                        icon: FluentIcons.graph_ZoomIn,
                        text: qsTr("Scale"),
                        targetName: "print.toolbar.transform.scale",
                        rowHeight: PrintWorkspaceStyle.toolbarButtonSize,
                        iconSize: transformGroupButton.toolIconSize,
                        active: SelectionBridge.hasScaleWidget,
                        tooltip: qsTr("Scale selected model (Alt+S)"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            if (SelectionBridge.hasScaleWidget) {
                                ActionManager.triggerAction("model.remove_scale_widget", {});
                            } else {
                                ActionManager.triggerAction("model.scale", {
                                    "modelId": SelectionBridge.selectedId
                                });
                            }
                        }
                    },
                    {
                        icon: FluentIcons.graph_FlickDown,
                        text: qsTr("Mirror X"),
                        tooltip: qsTr("Mirror along X axis"),
                        shortcut: "Ctrl+Shift+X",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            ActionManager.triggerAction("model.mirror.x", {
                                "keepOriginal": false,
                                "applyToAllSelected": true
                            });
                        }
                    },
                    {
                        icon: FluentIcons.graph_FlickDown,
                        text: qsTr("Mirror Y"),
                        tooltip: qsTr("Mirror along Y axis"),
                        shortcut: "Ctrl+Shift+Y",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            ActionManager.triggerAction("model.mirror.y", {
                                "keepOriginal": false,
                                "applyToAllSelected": true
                            });
                        }
                    },
                    {
                        icon: FluentIcons.graph_FlickDown,
                        text: qsTr("Mirror Z"),
                        tooltip: qsTr("Mirror along Z axis"),
                        shortcut: "Ctrl+Shift+Z",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            ActionManager.triggerAction("model.mirror.z", {
                                "keepOriginal": false,
                                "applyToAllSelected": true
                            });
                        }
                    },
                    {
                        icon: FluentIcons.graph_Down,
                        text: qsTr("Align to Bed"),
                        tooltip: qsTr("Move selected models to bed surface (Z=0)"),
                        shortcut: "Ctrl+Shift+B",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            var success = ActionManager.triggerAction("align.to_bed", {
                                preserveRelative: true
                            });
                            if (!success) {
                                console.error("Failed to execute align.to_bed action");
                            }
                        }
                    },
                    {
                        icon: FluentIcons.graph_AlignCenter,
                        text: qsTr("Center to Bed"),
                        tooltip: qsTr("Move selected models to bed center"),
                        shortcut: "Ctrl+Shift+C",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            var success = ActionManager.triggerAction("align.center", {});
                            if (!success) {
                                console.error("Failed to execute align.center action");
                            }
                        }
                    },
                    {
                        icon: FluentIcons.graph_Move,
                        text: qsTr("Smart Place"),
                        tooltip: qsTr("Align to bed and center automatically"),
                        shortcut: "Ctrl+Shift+S",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            var success = ActionManager.triggerAction("align.smart", {});
                            if (!success) {
                                console.error("Failed to execute align.smart action");
                            }
                        }
                    }
                ]
                expandDirection: 0
                hoverDelay: 300
                hideDelay: 100
            }

            // 分隔线
            Rectangle {
                width: parent.width
                height: 1
                color: Theme.res.dividerStrokeColorDefault
            }

            // ==================== Edit 分组 ====================
            HoverExpandableButton {
                id: editGroupButton
                objectName: "print.toolbar.edit"
                icon.name: FluentIcons.graph_Edit
                tooltip: qsTr("Edit")
                expandItems: [
                    {
                        icon: FluentIcons.graph_Repair,
                        text: qsTr("Auto Repair"),
                        tooltip: qsTr("Automatically repair mesh errors"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            console.log("Auto Repair clicked");
                        }
                    },
                    {
                        icon: FluentIcons.graph_Processing,
                        text: qsTr("Simplify Mesh"),
                        tooltip: qsTr("Reduce mesh polygon count"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            console.log("Simplify Mesh clicked");
                        }
                    },
                    {
                        targetName: "print.toolbar.edit.analyzeMesh",
                        icon: FluentIcons.graph_Scan,
                        text: qsTr("Analyze Mesh"),
                        tooltip: qsTr("Analyze mesh statistics"),
                        enabled: SelectionBridge.activeInstanceId.length > 0,
                        action: function() {
                            leftPrintToolbar.analyzeMeshRequested()
                        }
                    },
                    {
                        icon: FluentIcons.graph_Ruler,
                        text: qsTr("Measure"),
                        tooltip: qsTr("Measure dimensions"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            console.log("Measure clicked");
                        }
                    },
                    {
                        targetName: "print.toolbar.edit.fiberMask",
                        icon: FluentIcons.graph_Ruler,
                        text: qsTr("Fiber Mask"),
                        tooltip: qsTr("Draw a region with separate fiber parameters"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() { FiberMaskBridge.enterSelectedModel() }
                    },
                    {
                        targetName: "print.toolbar.edit.cut",
                        icon: FluentIcons.graph_Cut,
                        text: qsTr("Cut"),
                        tooltip: qsTr("Cut model (C)"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            CutToolBridge.enterSelectedModel()
                        }
                    },
                    {
                        targetName: "print.toolbar.edit.paint",
                        icon: FluentIcons.graph_Color,
                        text: qsTr("Paint Model"),
                        tooltip: qsTr("Paint colors on model surfaces"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            ModelColorPaintBridge.enterSelectedModel()
                        }
                    },
                    {
                        icon: FluentIcons.graph_Split20,
                        text: qsTr("Split to Objects"),
                        tooltip: qsTr("Split model into objects"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            console.log("Split to Objects clicked");
                        }
                    },
                    {
                        icon: FluentIcons.graph_Split20,
                        text: qsTr("Split to Parts"),
                        tooltip: qsTr("Split model into parts"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            console.log("Split to Parts clicked");
                        }
                    },
                    {
                        icon: FluentIcons.graph_MergeCall,
                        text: qsTr("Merge"),
                        tooltip: qsTr("Merge selected models"),
                        enabled: SelectionBridge.selectionCount > 1,
                        action: function() {
                            console.log("Merge clicked");
                        }
                    }
                ]
                expandDirection: 0
                hoverDelay: 300
                hideDelay: 100
            }

            // 分隔线
            Rectangle {
                width: parent.width
                height: 1
                color: Theme.res.dividerStrokeColorDefault
            }

            // ==================== Slice 分组 ====================
            HoverExpandableButton {
                id: sliceGroupButton
                objectName: "print.toolbar.slice"

                readonly property string sliceSelectedText: qsTr("Slice Selected")
                readonly property string sliceSelectedTooltip: qsTr("Slice selected models")
                readonly property string sliceAllText: qsTr("Slice All")
                readonly property string sliceAllTooltip: qsTr("All printable models on all plates")

                icon.name: FluentIcons.graph_MapLayers
                enabled: true  // 始终可用（包含切片所有按钮）
                tooltip: qsTr("Slice")
                expandItems: [
                    {
                        icon: FluentIcons.graph_MapLayers,
                        text: sliceGroupButton.sliceSelectedText,
                        tooltip: sliceGroupButton.sliceSelectedTooltip,
                        shortcut: "Ctrl+Shift+L",
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            if (SelectionBridge.hasSelection) {
                                ActionManager.triggerAction("model.slice", {
                                    "modelId": FiberMaskBridge.active ? FiberMaskBridge.state.modelId : SelectionBridge.selectedId
                                });
                            }
                        }
                    },
                    {
                        icon: FluentIcons.graph_MapLayers,
                        text: sliceGroupButton.sliceAllText,
                        tooltip: sliceGroupButton.sliceAllTooltip,
                        targetName: "print.toolbar.slice.all",
                        enabled: !TaskStateNotifier.isBusy,
                        action: function() {
                            ActionManager.triggerAction("model.sliceAllPlates", {});
                        }
                    },
                    {
                        icon: FluentIcons.graph_Down,
                        text: qsTr("Lay Flat"),
                        tooltip: qsTr("Lay model flat on bed (F)"),
                        enabled: SelectionBridge.selectionCount === 1,
                        action: function() {
                            ActionManager.triggerAction("model.flatten", {
                                "modelId": SelectionBridge.selectedId
                            });
                        }
                    },
                    {
                        icon: FluentIcons.graph_Leaf,
                        text: qsTr("Auto Support"),
                        tooltip: qsTr("Automatically generate support structures"),
                        enabled: SelectionBridge.hasSelection,
                        action: function() {
                            ActionManager.triggerAction("support.autoGenerate", {});
                        }
                    },
                    {
                        icon: FluentIcons.graph_Color,
                        text: qsTr("Print Settings"),
                        tooltip: qsTr("Open print settings panel"),
                        enabled: true,
                        action: function() {
                            console.log("Print Settings clicked");
                        }
                    }
                ]
                expandDirection: 0
                hoverDelay: 300
                hideDelay: 100
            }
        }
    }

}
