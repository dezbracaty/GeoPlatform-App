import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0
import Render 1.0
import "../../components"

Item {
    id: centralFragment

    property int exportFileRequestId: 0
    property string exportFormatId: ""
    property string exportSourcePath: ""
    property bool showAllPlates: false
    readonly property bool ordinaryPreview: !CalibrationBridge.previewActive && !manualSupportActive
    readonly property string currentPlateId: SlicingPreviewBridge.currentPrintBedId || plateDocument.activePrintBedId
    readonly property var currentPlate: plateDocument.printBeds.find(plate => plate.id === currentPlateId)
    readonly property var plateResults: SlicingPreviewBridge.plateResults

    DBPropertyBridge { id: plateDocument }

    function plateStatus(state) {
        switch (state) {
        case "sliced": return qsTr("Sliced")
        case "file": return qsTr("G-code only")
        case "failed": return qsTr("Slice failed")
        case "expired": return qsTr("Out of date")
        default: return qsTr("Pending slice")
        }
    }

    function updatePlateView(fit) {
        if (!threadRenderer || !threadRenderer.viewId)
            return
        const viewId = threadRenderer.viewId
        SlicingPreviewBridge.updatePlateView(viewId, showAllPlates, !ordinaryPreview)
        if (fit && ordinaryPreview && threadRenderer.renderActive)
            Qt.callLater(fitVisiblePlates)
    }

    function fitVisiblePlates() {
        if (ordinaryPreview && threadRenderer && threadRenderer.renderActive) {
            const available = toolpathPreviewLegendPanel.visible ? toolpathPreviewLegendPanel.x - 16 : width
            SlicingPreviewBridge.fitPlateView(threadRenderer.viewId, available)
        }
    }

    onCurrentPlateIdChanged: updatePlateView(!showAllPlates)
    onShowAllPlatesChanged: updatePlateView(true)
    onOrdinaryPreviewChanged: updatePlateView(true)

    Connections {
        target: centralFragment.threadRenderer
        function onViewIdChanged() { centralFragment.updatePlateView(true) }
    }

    function toLocalFilePath(fileUrl) {
        var filePath = fileUrl.toString();

        if (filePath.startsWith("file:///")) {
            filePath = filePath.substring(7);
        } else if (filePath.startsWith("file://")) {
            filePath = filePath.substring(7);
        }

        if (filePath.startsWith("localhost/")) {
            filePath = filePath.substring(10);
        }

        try {
            filePath = decodeURIComponent(filePath);
        } catch (error) {
            console.warn("Unable to decode export file URL:", fileUrl, error)
        }

        if (Qt.platform.os === "windows" && filePath.match(/^\/[A-Za-z]:\//)) {
            filePath = filePath.substring(1);
        }

        return filePath;
    }

    function requestPrintOutputExport(formatId) {
        if (!SlicingPreviewBridge.canExportPrintOutput(formatId)) {
            return
        }
        exportFormatId = formatId
        exportSourcePath = formatId === "gcode-3mf" ? SlicingPreviewBridge.printPackagePath : SlicingPreviewBridge.printOutputPath
        exportFileRequestId = FilePicker.saveFile({
            title: formatId === "gcode-3mf"
                   ? qsTr("Export Slicing Job")
                   : qsTr("Export G-code"),
            nameFilters: SlicingPreviewBridge.printOutputNameFilters(formatId),
            currentFile: SlicingPreviewBridge.defaultExportPrintOutputFileUrl(formatId),
            parentWindow: centralFragment.Window.window
        })
    }

    function buildManualSupportSettingsParams() {
        var params = {
            paintMode: manualSupportPaintMode,
            brushShape: manualSupportBrushShape,
            brushSizeMm: manualSupportBrushSizeMm,
            densityPercent: manualSupportDensityPercent,
            smartFill: manualSupportSmartFill,
            clipToOverhang: manualSupportClipToOverhang,
            smartFillAngleDeg: manualSupportSmartFillAngleDeg,
            gapArea: manualSupportGapArea,
            sectionViewRatio: manualSupportSectionViewRatio
        }

        var rawSupportAngle = Number(SliceSettingsBridge.getSetting("support_angle"));
        if (isFinite(rawSupportAngle)) {
            params.overhangThresholdDeg = Math.max(0, Math.min(90, Math.round(rawSupportAngle)));
        }

        return params;
    }

    function triggerManualSupportSettingsUpdate() {
        if (!manualSupportActive) {
            return;
        }
        SlicingHandlerBridge.manualSupportApplySettings(buildManualSupportSettingsParams());
    }

    function pushManualSupportDebugOptions() {
        if (manualSupportActive) {
            SlicingHandlerBridge.manualSupportSetDebugVisibility({
                showActor: manualDebugShowActor,
                showStrokePolyline: manualDebugShowStrokePolyline,
                showStrokePoints: manualDebugShowStrokePoints,
                showPickNormals: manualDebugShowPickNormals,
                showProjectedRing: manualDebugShowProjectedRing,
                showMergedSelectionSurfaceOutline: manualDebugShowMergedSelectionSurfaceOutline,
                showContactPatch: manualDebugShowContactPatch
            });
        }
        SlicingHandlerBridge.showDebugData = manualDebugShowActor;
    }

    function startManualSupportSession(resetSession) {
        var targetModelId = SlicingPreviewBridge.currentModelId;
        if (targetModelId < 0) {
            NotificationManager.showWarning(
                qsTr("Manual Supports"),
                qsTr("There are no editable models to slice"));
            return false;
        }

        var params = {
            modelId: targetModelId,
            switchEnvironment: true,
            returnEnvironment: "slicing",
            resetSession: resetSession,
            showActor: manualDebugShowActor,
            showStrokePolyline: manualDebugShowStrokePolyline,
            showStrokePoints: manualDebugShowStrokePoints,
            showPickNormals: manualDebugShowPickNormals,
            showProjectedRing: manualDebugShowProjectedRing,
            showMergedSelectionSurfaceOutline: manualDebugShowMergedSelectionSurfaceOutline,
            showContactPatch: manualDebugShowContactPatch
        }

        var manualSettings = buildManualSupportSettingsParams()
        for (var key in manualSettings) {
            params[key] = manualSettings[key]
        }

        return ActionManager.triggerAction("support.manual.enter", params);
    }

    function stopManualSupportSession() {
        SlicingHandlerBridge.manualSupportCommitStroke();
        ActionManager.triggerAction("support.manual.leave", {});
    }

    function triggerResliceCurrentPreview() {
        if (SlicingPreviewBridge.resliceAvailable)
            ActionManager.triggerAction("slicing.reslice", {})
        else if (ordinaryPreview && currentPlateId && plateDocument.activePlatePrintableCount > 0)
            ActionManager.triggerAction("model.sliceAll", {printBedId: currentPlateId})
    }

    function setManualSupportEnabled(enabled) {
        if (manualSupportActive === enabled) {
            return;
        }
        if (enabled) {
            if (startManualSupportSession(true)) {
                manualSupportPanelVisible = true;
            }
        } else {
            stopManualSupportSession();
        }
    }

    function placeManualSupportDebugPanel() {
        if (!manualSupportDebugPanel || !manualSupportDebugPanelVisible) {
            return;
        }

        var margin = 16;
        var gap = 12;
        var panelW = manualSupportDebugPanel.width;
        var panelH = manualSupportDebugPanel.height;
        var hostW = centralFragment.width;
        var hostH = centralFragment.height;

        function clampValue(value, minValue, maxValue) {
            return Math.max(minValue, Math.min(value, maxValue));
        }

        var anchorX = manualSupportPanel.visible ? manualSupportPanel.x : hostW - panelW - margin;
        var anchorY = manualSupportPanel.visible ? manualSupportPanel.y : Math.max(70, Math.min((hostH - panelH) / 2, hostH - panelH - margin));
        var anchorW = manualSupportPanel.visible ? manualSupportPanel.width : 0;
        var anchorH = manualSupportPanel.visible ? manualSupportPanel.height : 0;

        var alignedY = clampValue(anchorY, margin, hostH - panelH - margin);
        var alignedX = clampValue(anchorX + anchorW - panelW, margin, hostW - panelW - margin);

        // 优先放在手动支撑面板右侧
        var rightX = anchorX + anchorW + gap;
        if (rightX + panelW <= hostW - margin) {
            manualSupportDebugPanel.x = rightX;
            manualSupportDebugPanel.y = alignedY;
            return;
        }

        // 其次放在左侧
        var leftX = anchorX - gap - panelW;
        if (leftX >= margin) {
            manualSupportDebugPanel.x = leftX;
            manualSupportDebugPanel.y = alignedY;
            return;
        }

        // 再尝试放在下方
        var belowY = anchorY + anchorH + gap;
        if (belowY + panelH <= hostH - margin) {
            manualSupportDebugPanel.x = alignedX;
            manualSupportDebugPanel.y = belowY;
            return;
        }

        // 再尝试放在上方
        var aboveY = anchorY - gap - panelH;
        if (aboveY >= margin) {
            manualSupportDebugPanel.x = alignedX;
            manualSupportDebugPanel.y = aboveY;
            return;
        }

        // 兜底：放到可视区域内最靠右位置
        manualSupportDebugPanel.x = clampValue(hostW - panelW - margin, margin, hostW - panelW - margin);
        manualSupportDebugPanel.y = alignedY;
    }

    function adjustManualSupportBrushSize(delta) {
        var nextSize = Math.max(1, Math.min(30, manualSupportBrushSizeMm + delta));
        if (nextSize === manualSupportBrushSizeMm) {
            return;
        }
        SlicingHandlerBridge.manualSupportBrushSizeMm = nextSize;
        triggerManualSupportSettingsUpdate();
    }

    property bool cellHighlightActive: false  // 跟踪面片高亮功能是否激活

    property string currentMode: "Slicing Mode"
    property string estimatedTime: "00:00"
    property bool gridVisible: true  // Default to true for print bed grid
    property bool hasSelection: SelectionBridge.hasSelection
    readonly property bool pathLegendVisible: SlicingPreviewBridge.previewPanelVisible && SlicingPreviewBridge.previewInspectorOpen
    readonly property bool manualSupportActive: SlicingHandlerBridge.manualSupportActive
    property bool manualSupportPanelVisible: false
    property bool manualSupportDebugPanelVisible: false

    // Orca-style manual support settings (support angle sourced from the active libslicer config)
    readonly property string manualSupportPaintMode: SlicingHandlerBridge.manualSupportPaintMode // enforce / block / erase
    readonly property string manualSupportBrushShape: SlicingHandlerBridge.manualSupportBrushShape // circle / sphere / fill / gap
    readonly property real manualSupportBrushSizeMm: SlicingHandlerBridge.manualSupportBrushSizeMm
    readonly property real manualSupportDensityPercent: SlicingHandlerBridge.manualSupportDensityPercent
    readonly property bool manualSupportSmartFill: SlicingHandlerBridge.manualSupportSmartFill
    readonly property bool manualSupportClipToOverhang: SlicingHandlerBridge.manualSupportClipToOverhang
    readonly property real manualSupportSmartFillAngleDeg: SlicingHandlerBridge.manualSupportSmartFillAngleDeg
    readonly property real manualSupportGapArea: SlicingHandlerBridge.manualSupportGapArea
    readonly property real manualSupportSectionViewRatio: SlicingHandlerBridge.manualSupportSectionViewRatio

    // Manual support debug visibility flags (single source of truth: SlicingHandlerBridge)
    readonly property bool manualDebugShowActor: SlicingHandlerBridge.manualDebugShowActor
    readonly property bool manualDebugShowStrokePolyline: SlicingHandlerBridge.manualDebugShowStrokePolyline
    readonly property bool manualDebugShowStrokePoints: SlicingHandlerBridge.manualDebugShowStrokePoints
    readonly property bool manualDebugShowPickNormals: SlicingHandlerBridge.manualDebugShowPickNormals
    readonly property bool manualDebugShowProjectedRing: SlicingHandlerBridge.manualDebugShowProjectedRing
    readonly property bool manualDebugShowMergedSelectionSurfaceOutline: SlicingHandlerBridge.manualDebugShowMergedSelectionSurfaceOutline
    readonly property bool manualDebugShowContactPatch: SlicingHandlerBridge.manualDebugShowContactPatch

    // Print status properties
    property bool isPrinting: false
    property real layerHeight: 0.2
    property real modelHeight: 50.0
    property real modelZoom: 100
    property int objectCount: 0
    property real printProgress: 0.0  // 0-100
    property string printTime: "00:00"
    property bool propertiesExpanded: false

    property bool rotationWidgetActive: false  // 跟踪旋转widget是否真正激活

    // Selected model for properties display
    property var selectedModel: SelectionBridge.selectedModel
    property string selectedTool: "select"
    property bool showBedBounds: true
    property bool snapEnabled: true
    property int stepSize: 1

    // 通过父级访问 ThreadRendererQmlItem
    // centralPart.qml 在 Loader 中，Loader 的 parent 是 Item，Item 的 parent 是 centralDock
    property var threadRenderer: parent && parent.parent ? parent.parent.renderer : null

    Connections {
        target: FilePicker

        function onAccepted(requestId, urls) {
            if (requestId !== centralFragment.exportFileRequestId) {
                return
            }
            centralFragment.exportFileRequestId = 0
            if (urls && urls.length > 0) {
                const currentPath = centralFragment.exportFormatId === "gcode-3mf"
                                  ? SlicingPreviewBridge.printPackagePath : SlicingPreviewBridge.printOutputPath
                if (centralFragment.exportSourcePath.length > 0
                        && currentPath === centralFragment.exportSourcePath
                        && !TaskStateNotifier.isBusy)
                    SlicingPreviewBridge.exportCurrentPrintOutputAs(
                                centralFragment.exportFormatId,
                                centralFragment.toLocalFilePath(urls[0]))
                else
                    NotificationManager.showWarning(qsTr("Export"), qsTr("The current plate or slicing result changed. Export again."))
            }
            centralFragment.exportFormatId = ""
            centralFragment.exportSourcePath = ""
        }

        function onRejected(requestId) {
            if (requestId === centralFragment.exportFileRequestId) {
                centralFragment.exportFileRequestId = 0
                centralFragment.exportFormatId = ""
                centralFragment.exportSourcePath = ""
            }
        }
    }

    Connections {
        target: SlicingPreviewBridge
        function onPrintOutputPathChanged() {
            if (centralFragment.exportFileRequestId !== 0)
                centralFragment.exportSourcePath = ""
        }
    }

    Connections {
        target: SlicingPreviewBridge
        function onPlateResultsChanged() { centralFragment.updatePlateView(false) }
    }

    anchors.fill: parent

    Component.onCompleted: {
        updatePlateView(true)
        SlicingHandlerBridge.showDebugData = manualDebugShowActor;
        if (manualSupportActive) {
            manualSupportPanelVisible = true;
        }
    }

    Component.onDestruction: {
        if (manualSupportActive) {
            stopManualSupportSession();
        }
    }

    Connections {
        function onManualSupportActiveChanged() {
            if (SlicingHandlerBridge.manualSupportActive) {
                manualSupportPanelVisible = true;
            } else {
                manualSupportPanelVisible = false;
                manualSupportDebugPanelVisible = false;
            }
        }

        target: SlicingHandlerBridge
    }

    Connections {
        function onSettingChanged(key, value) {
            if (key !== "support_angle" || !manualSupportActive) {
                return;
            }
            triggerManualSupportSettingsUpdate();
        }

        target: SliceSettingsBridge
    }

    OrcaViewNavigator {
        id: viewNavigator
        objectName: "print.viewport.slicing.navigator"
        anchors.left: leftPrintToolbar.right
        anchors.leftMargin: 12
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16 + PrintWorkspaceStyle.globalCommandBarHeight + 12
        z: 20
        visible: threadRenderer ? threadRenderer.renderActive : false
        viewDirection: Qt.vector3d(CameraBridge.cameraX - CameraBridge.focalX,
                                   CameraBridge.cameraY - CameraBridge.focalY,
                                   CameraBridge.cameraZ - CameraBridge.focalZ)
        viewUp: Qt.vector3d(CameraBridge.upX, CameraBridge.upY, CameraBridge.upZ)
        ToolTip {
            text: viewNavigator.hoverText
            visible: text.length > 0 && viewNavigator.visible
            delay: 170
            font.pixelSize: 12
            topPadding: 5
            bottomPadding: 5
        }
        onDirectionActivated: function(direction) {
            if (!threadRenderer || !threadRenderer.renderActive || !threadRenderer.viewId
                    || ViewportInputRouter.cameraDirectionAnimating())
                return
            threadRenderer.activateCameraInput()
            ActionManager.triggerAction("camera.view.direction", { direction: [direction.x, direction.y, direction.z] })
        }
    }

    FPSDisplay {
        id: fpsDisplay
        anchors.margins: 16
        anchors.right: parent.right
        anchors.top: parent.top
        z: 100
        fpsMonitor: threadRenderer ? threadRenderer.fpsMonitor : null
    }

    component PlatePickerRow: RowLayout {
        id: row

        property var plate
        property int thumbnailWidth: 48
        property int thumbnailHeight: 36
        property string thumbnailObjectName: ""
        property bool loadThumbnail: false
        readonly property string result: plate ? centralFragment.plateResults[plate.id] || "" : ""
        readonly property int layers: result === "sliced" ? SlicingPreviewBridge.plateLayerCount(plate.id) : 0
        readonly property string statusText: layers > 0
            ? qsTr("%1 · %2 layers").arg(centralFragment.plateStatus(result)).arg(layers)
            : centralFragment.plateStatus(result)

        spacing: 7

        Rectangle {
            Layout.preferredWidth: row.thumbnailWidth
            Layout.preferredHeight: row.thumbnailHeight
            radius: 5
            color: Theme.res.controlAltFillColorSecondary
            Image {
                objectName: row.thumbnailObjectName
                anchors.fill: parent
                fillMode: Image.PreserveAspectFit
                source: row.loadThumbnail && row.plate && SlicingPreviewBridge.plateThumbnailRevision >= 0
                    ? SlicingPreviewBridge.plateThumbnail(row.plate.id) : ""
                Accessible.ignored: true
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Label {
                Layout.fillWidth: true
                text: row.plate ? row.plate.label : ""
                textFormat: Text.PlainText
                font: Typography.bodyStrong
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                text: row.statusText
                font: Typography.caption
                color: row.result === "sliced" || row.result === "file" ? Theme.res.systemFillColorSuccess
                    : row.result === "failed" ? Theme.res.systemFillColorCritical : Theme.res.textFillColorSecondary
                elide: Text.ElideRight
            }
        }
    }

    PanelSurface {
        id: plateScope
        objectName: "slicing.preview.plateScope"
        visible: centralFragment.ordinaryPreview && plateDocument.printBeds.length > 0
        x: Math.round(parent.width * 0.06)
        y: toolpathPreviewLegendPanel.y
        width: Math.max(212, Math.min(248, Math.round(parent.width * 0.1765)))
        height: scopeContent.implicitHeight + 18
        z: 100
        surfaceRadius: PrintWorkspaceStyle.dialogRadius

        ColumnLayout {
            id: scopeContent
            anchors.fill: parent
            anchors.margins: 10
            spacing: 6
            Label { text: qsTr("Display scope"); font: Typography.bodyStrong }
            SegmentedControl {
                id: displayScope
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                currentIndex: centralFragment.showAllPlates ? 1 : 0
                onCurrentIndexChanged: centralFragment.showAllPlates = currentIndex === 1
                SegmentedButton {
                    objectName: "slicing.preview.singlePlate"
                    width: displayScope.width / 2
                    height: 32
                    padding: 0
                    text: qsTr("Single plate")
                    font: Typography.bodyStrong
                }
                SegmentedButton {
                    objectName: "slicing.preview.allPlates"
                    width: displayScope.width / 2
                    height: 32
                    padding: 0
                    text: qsTr("All plates")
                    font: Typography.bodyStrong
                }
            }
            ComboBox {
                id: platePicker
                objectName: "slicing.preview.platePicker"
                readonly property color selectionColor: accentColor.defaultBrushFor(SmoothUI.dark)
                Layout.fillWidth: true
                Layout.preferredHeight: 58
                padding: 5
                spacing: 5
                focusPolicy: Qt.StrongFocus
                Accessible.name: qsTr("Current print plate")
                Accessible.description: currentPlateRow.statusText
                enabled: !TaskStateNotifier.isBusy && !SlicingPreviewBridge.isLoading
                model: plateDocument.printBeds.map(plate => ({
                    id: plate.id, label: plate.name || qsTr("Plate %1").arg(plate.number)
                }))
                textRole: "label"
                currentIndex: model.findIndex(plate => plate.id === centralFragment.currentPlateId)
                onEnabledChanged: if (!enabled) popup.close()
                onVisibleChanged: if (!visible) popup.close()
                onActivated: function(index) {
                    if (enabled && model[index] && model[index].id !== centralFragment.currentPlateId)
                        ActionManager.triggerAction("plate.activate", {printBedId: model[index].id})
                }

                background: Item {
                    ControlBackground {
                        anchors.fill: parent
                        target: platePicker
                        radius: 7
                    }
                    Rectangle {
                        anchors.fill: parent
                        visible: platePicker.popup.visible || platePicker.visualFocus
                        radius: 7
                        color: platePicker.popup.visible ? Qt.alpha(platePicker.selectionColor, 0.05) : "transparent"
                        border.color: Qt.alpha(platePicker.selectionColor, 0.55)
                    }
                }
                indicator: Icon {
                    width: 14
                    height: 14
                    x: platePicker.mirrored ? 9 : platePicker.width - width - 9
                    y: (platePicker.height - height) / 2
                    color: platePicker.SmoothUI.textColor
                    source: platePicker.popup.visible ? FluentIcons.graph_ChevronUp : FluentIcons.graph_ChevronDown
                }
                contentItem: PlatePickerRow {
                    id: currentPlateRow
                    plate: platePicker.model[platePicker.currentIndex]
                    thumbnailWidth: 64
                    thumbnailHeight: 48
                    thumbnailObjectName: "slicing.preview.currentPlateThumbnail"
                    loadThumbnail: plateScope.visible
                }

                popup.width: plateScope.width - 12
                popup.x: (width - popup.width) / 2
                popup.y: height + 12
                popup.padding: 4
                popup.onOpened: if (highlightedIndex >= 0)
                    plateRows.positionViewAtIndex(highlightedIndex, ListView.Contain)
                popup.contentItem: ListView {
                    id: plateRows
                    implicitHeight: Math.min(contentHeight, 145)
                    model: platePicker.model
                    delegate: platePicker.delegate
                    currentIndex: platePicker.highlightedIndex
                    clip: true
                    cacheBuffer: 0
                    spacing: 1
                    highlightMoveDuration: 0
                    boundsBehavior: ListView.StopAtBounds
                    Controls.ScrollBar.vertical: Controls.ScrollBar {}
                }

                delegate: ListTile {
                    id: option
                    required property var modelData
                    required property int index
                    readonly property bool selected: platePicker.currentIndex === index
                    objectName: "slicing.preview.plateOption." + (index + 1)
                    text: modelData.label
                    Accessible.description: optionRow.statusText
                    width: ListView.view.width
                    height: 44
                    leftPadding: 6
                    rightPadding: 11
                    highlighted: platePicker.highlightedIndex === index
                    onClicked: {
                        platePicker.popup.close()
                        platePicker.activated(index)
                    }
                    background: Rectangle {
                        radius: 6
                        border.color: option.selected ? Qt.alpha(platePicker.selectionColor, 0.25) : "transparent"
                        color: option.selected ? Qt.alpha(platePicker.selectionColor, 0.11)
                            : option.highlighted ? Theme.res.subtleFillColorSecondary : "transparent"
                    }
                    contentItem: RowLayout {
                        spacing: 4
                        PlatePickerRow {
                            id: optionRow
                            Layout.fillWidth: true
                            plate: option.modelData
                            loadThumbnail: platePicker.popup.visible && option.y + option.height > plateRows.contentY
                                && option.y < plateRows.contentY + plateRows.height
                        }
                        Icon {
                            Layout.preferredWidth: 12
                            Layout.preferredHeight: 12
                            opacity: option.selected ? 1 : 0
                            color: platePicker.selectionColor
                            source: FluentIcons.graph_CheckMark
                        }
                    }
                }
            }
        }
    }

    // Left Print Toolbar（简化版，移除打印床控制）
    DraggablePanel {
        id: leftPrintToolbar
        property real toolbarContentHeight: 0
        showDragHandle: false

        height: toolbarContentHeight + 16

        width: PrintWorkspaceStyle.toolbarWidth
        x: 16
        y: Math.max(70, (parent.height - height) / 2)  // Center but not too close to top

        contentItem: Component {
            Item {
                anchors.fill: parent

                Column {
                    id: toolbarColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.topMargin: 8
                    anchors.bottomMargin: 8
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    spacing: 4

                    Component.onCompleted: {
                        leftPrintToolbar.toolbarContentHeight = implicitHeight
                    }

                    onImplicitHeightChanged: {
                        leftPrintToolbar.toolbarContentHeight = implicitHeight
                    }

                    // View Controls
                    Label {
                        visible: false
                        color: Theme.res.textFillColorSecondary
                        font: Typography.caption
                        height: 0
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("View")
                        verticalAlignment: Text.AlignVCenter
                        width: parent.width
                    }

                    // Reset camera button
                    IconButton {
                        icon.height: 20
                        icon.name: FluentIcons.graph_Refresh
                        icon.width: 20
                        implicitHeight: PrintWorkspaceStyle.toolbarButtonSize
                        implicitWidth: PrintWorkspaceStyle.toolbarButtonSize
                        radius: 6

                        onClicked: {
                            if (centralFragment.ordinaryPreview)
                                centralFragment.fitVisiblePlates()
                            else
                                ActionManager.triggerAction("camera.reset", {})
                        }

                        ToolTip {
                            delay: Theme.tooltipDelay
                            text: qsTr("Reset Camera")
                            visible: parent.hovered
                        }
                    }

                    // Separator
                    Rectangle {
                        color: Theme.res.dividerStrokeColorDefault
                        height: 1
                        width: parent.width
                    }

                    // Panel Controls
                    Label {
                        visible: false
                        color: Theme.res.textFillColorSecondary
                        font: Typography.caption
                        height: 0
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Panels")
                        verticalAlignment: Text.AlignVCenter
                        width: parent.width
                    }

                    IconButton {
                        objectName: "slicing.preview.togglePanel"
                        icon.height: 20
                        icon.name: FluentIcons.graph_Color
                        icon.width: 20
                        enabled: true
                        highlighted: pathLegendVisible && !SlicingPreviewBridge.previewPanelFolded
                        implicitHeight: PrintWorkspaceStyle.toolbarButtonSize
                        implicitWidth: PrintWorkspaceStyle.toolbarButtonSize
                        radius: 6

                        onClicked: {
                            SlicingPreviewBridge.previewInspectorOpen = true
                            SlicingPreviewBridge.setPreviewPanelVisible(true)
                            SlicingPreviewBridge.togglePreviewPanelFolded()
                        }

                        ToolTip {
                            delay: Theme.tooltipDelay
                            text: SlicingPreviewBridge.previewPanelFolded ? qsTr("Expand panel") : qsTr("Collapse panel")
                            visible: parent.hovered
                        }
                    }

                    Rectangle {
                        color: Theme.res.dividerStrokeColorDefault
                        height: 1
                        width: parent.width
                    }

                    Label {
                        visible: false
                        color: Theme.res.textFillColorSecondary
                        font: Typography.caption
                        height: 0
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Manual")
                        verticalAlignment: Text.AlignVCenter
                        width: parent.width
                    }

                    IconButton {
                        icon.height: 20
                        icon.name: FluentIcons.graph_Print
                        icon.width: 20
                        enabled: !TaskStateNotifier.isBusy
                                 && (manualSupportActive || SlicingPreviewBridge.currentModelId >= 0)
                        highlighted: manualSupportActive
                        implicitHeight: PrintWorkspaceStyle.toolbarButtonSize
                        implicitWidth: PrintWorkspaceStyle.toolbarButtonSize
                        radius: 6

                        onClicked: {
                            setManualSupportEnabled(!manualSupportActive);
                        }

                        ToolTip {
                            delay: Theme.tooltipDelay
                            text: manualSupportActive
                                  ? qsTr("Disable Manual Supports")
                                  : (SlicingPreviewBridge.currentModelId >= 0
                                     ? qsTr("Enable Manual Supports")
                                     : qsTr("There are no editable models to slice"))
                            visible: parent.hovered
                        }
                    }

                    IconButton {
                        icon.height: 20
                        icon.name: FluentIcons.graph_Settings
                        icon.width: 20
                        enabled: manualSupportActive
                        highlighted: manualSupportDebugPanelVisible
                        implicitHeight: manualSupportActive ? PrintWorkspaceStyle.toolbarButtonSize : 0
                        implicitWidth: manualSupportActive ? PrintWorkspaceStyle.toolbarButtonSize : 0
                        radius: 6
                        visible: manualSupportActive

                        onClicked: {
                            manualSupportDebugPanelVisible = !manualSupportDebugPanelVisible;
                            if (manualSupportDebugPanelVisible && !manualSupportPanelVisible) {
                                manualSupportPanelVisible = true;
                            }
                            if (manualSupportDebugPanelVisible) {
                                Qt.callLater(placeManualSupportDebugPanel);
                            }
                        }

                        ToolTip {
                            delay: Theme.tooltipDelay
                            text: manualSupportDebugPanelVisible ? qsTr("Hide Manual Support Debug Panel") : qsTr("Show Manual Support Debug Panel")
                            visible: parent.hovered
                        }
                    }
                }
            }
        }
    }

    // Manual Support Settings Panel（参考 OrcaSlicer 手动支撑）
    DraggablePanel {
        id: manualSupportPanel

        contentMargin: 0
        dragHandleHeight: 14
        height: Math.min(parent.height - 100, 520)
        maxX: parent.width - width - 16
        maxY: parent.height - height - 16
        minX: 16
        minY: 16
        showDragHandle: true
        visible: manualSupportPanelVisible
        width: 340
        x: parent.width - width - 16
        y: Math.max(70, Math.min((parent.height - height) / 2, parent.height - height - 16))
        z: 101

        contentItem: Component {
            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    color: "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 8
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            color: Theme.res.textFillColorPrimary
                            font: Typography.bodyStrong
                            text: qsTr("Manual Supports")
                        }

                        IconButton {
                            Layout.preferredHeight: 28
                            Layout.preferredWidth: 28
                            icon.height: 14
                            icon.name: FluentIcons.graph_ChromeClose
                            icon.width: 14
                            radius: 4

                            onClicked: {
                                manualSupportPanelVisible = false;
                            }

                            ToolTip {
                                delay: Theme.tooltipDelay
                                text: qsTr("Close")
                                visible: parent.hovered
                            }
                        }
                    }

                    Rectangle {
                        anchors.bottom: parent.bottom
                        color: Theme.res.dividerStrokeColorDefault
                        height: 1
                        width: parent.width
                    }
                }

                ScrollView {
                    id: manualSupportScrollView

                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    clip: true
                    leftPadding: 12
                    rightPadding: 12
                    topPadding: 10
                    bottomPadding: 10
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical.policy: ScrollBar.AsNeeded

                    ColumnLayout {
                        id: manualSupportContent
                        spacing: 10
                        width: manualSupportScrollView.availableWidth

                        Label {
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            text: qsTr("Tool Type")
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            Repeater {
                                model: [
                                    { key: "circle", tip: qsTr("Circle"), icon: FluentIcons.graph_CircleRing, enabled: true },
                                    { key: "square", tip: qsTr("Square"), icon: FluentIcons.graph_Stop, enabled: true },
                                    { key: "triangle", tip: qsTr("Triangle"), icon: FluentIcons.graph_IncidentTriangle, enabled: true },
                                    { key: "sphere", tip: qsTr("Sphere"), icon: FluentIcons.graph_CircleShapeSolid, enabled: true },
                                    { key: "fill", tip: qsTr("Fill"), icon: FluentIcons.graph_InkingToolFill, enabled: true },
                                    { key: "gap", tip: qsTr("Gap Fill"), icon: FluentIcons.graph_HolePunchOff, enabled: true }
                                ]
                                IconButton {
                                    Layout.preferredHeight: 34
                                    Layout.preferredWidth: 34
                                    enabled: modelData.enabled
                                    highlighted: manualSupportBrushShape === modelData.key
                                    icon.height: 16
                                    icon.name: modelData.icon
                                    icon.width: 16
                                    radius: 6

                                    onClicked: {
                                        if (!modelData.enabled) {
                                            return;
                                        }
                                        SlicingHandlerBridge.manualSupportBrushShape = modelData.key;
                                        SlicingHandlerBridge.manualSupportSmartFill = modelData.key === "fill";
                                        triggerManualSupportSettingsUpdate();
                                    }

                                    ToolTip {
                                        delay: Theme.tooltipDelay
                                        text: modelData.tip
                                        visible: parent.hovered
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Repeater {
                                model: [
                                    { key: "enforce", tip: qsTr("Enforce Support"), icon: FluentIcons.graph_CheckMark },
                                    { key: "block", tip: qsTr("Block Support"), icon: FluentIcons.graph_Stop },
                                    { key: "erase", tip: qsTr("Erase"), icon: FluentIcons.graph_Delete }
                                ]
                                IconButton {
                                    Layout.preferredHeight: 34
                                    Layout.preferredWidth: 34
                                    highlighted: manualSupportPaintMode === modelData.key
                                    icon.height: 16
                                    icon.name: modelData.icon
                                    icon.width: 16
                                    radius: 6

                                    onClicked: {
                                        SlicingHandlerBridge.manualSupportPaintMode = modelData.key;
                                        triggerManualSupportSettingsUpdate();
                                    }

                                    ToolTip {
                                        delay: Theme.tooltipDelay
                                        text: modelData.tip
                                        visible: parent.hovered
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            color: Theme.res.dividerStrokeColorDefault
                            height: 1
                        }

                        CheckBox {
                            checked: manualSupportClipToOverhang
                            font: Typography.caption
                            text: qsTr("On overhangs only")

                            onCheckedChanged: {
                                SlicingHandlerBridge.manualSupportClipToOverhang = checked;
                                triggerManualSupportSettingsUpdate();
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            color: Theme.res.dividerStrokeColorDefault
                            height: 1
                        }

                        Label {
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            text: qsTr("Tool Parameters")
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            visible: manualSupportBrushShape === "circle" ||
                                     manualSupportBrushShape === "square" ||
                                     manualSupportBrushShape === "triangle" ||
                                     manualSupportBrushShape === "sphere"

                            Label {
                                color: Theme.res.textFillColorSecondary
                                font: Typography.caption
                                text: qsTr("Pen size  %1 mm").arg(manualSupportBrushSizeMm.toFixed(1))
                            }

                            Slider {
                                Layout.fillWidth: true
                                from: 1
                                stepSize: 0.5
                                to: 30
                                value: manualSupportBrushSizeMm

                                onMoved: {
                                    SlicingHandlerBridge.manualSupportBrushSizeMm = value;
                                }
                                onPressedChanged: {
                                    if (!pressed) {
                                        triggerManualSupportSettingsUpdate();
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            visible: manualSupportBrushShape === "fill"

                            Label {
                                color: Theme.res.textFillColorSecondary
                                font: Typography.caption
                                text: qsTr("Smart fill angle  %1°").arg(Math.round(manualSupportSmartFillAngleDeg))
                            }

                            Slider {
                                Layout.fillWidth: true
                                from: 0
                                stepSize: 1
                                to: 90
                                value: manualSupportSmartFillAngleDeg

                                onMoved: {
                                    SlicingHandlerBridge.manualSupportSmartFillAngleDeg = value;
                                }
                                onPressedChanged: {
                                    if (!pressed) {
                                        triggerManualSupportSettingsUpdate();
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            visible: manualSupportBrushShape === "gap"

                            Label {
                                color: Theme.res.textFillColorSecondary
                                font: Typography.caption
                                text: qsTr("Gap area  %1").arg(manualSupportGapArea.toFixed(2))
                            }

                            Slider {
                                Layout.fillWidth: true
                                from: 0
                                stepSize: 0.05
                                to: 5
                                value: manualSupportGapArea

                                onMoved: {
                                    SlicingHandlerBridge.manualSupportGapArea = value;
                                }
                                onPressedChanged: {
                                    if (!pressed) {
                                        triggerManualSupportSettingsUpdate();
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            color: Theme.res.dividerStrokeColorDefault
                            height: 1
                        }

                        Label {
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            text: qsTr("Section View")
                        }

                        Label {
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            text: qsTr("Section view  %1%").arg(Math.round(manualSupportSectionViewRatio * 100))
                        }

                        Slider {
                            Layout.fillWidth: true
                            from: 0
                            stepSize: 0.01
                            to: 1
                            value: manualSupportSectionViewRatio

                            onMoved: {
                                SlicingHandlerBridge.manualSupportSectionViewRatio = value;
                            }
                            onPressedChanged: {
                                if (!pressed) {
                                    triggerManualSupportSettingsUpdate();
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true

                            Item {
                                Layout.fillWidth: true
                            }

                            Button {
                                font: Typography.caption
                                text: qsTr("Reset direction")

                                onClicked: {
                                    SlicingHandlerBridge.manualSupportSectionViewRatio = 0;
                                    triggerManualSupportSettingsUpdate();
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            color: Theme.res.dividerStrokeColorDefault
                            height: 1
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Button {
                                Layout.fillWidth: true
                                enabled: manualSupportActive
                                font: Typography.caption
                                text: qsTr("Commit")

                                onClicked: {
                                    SlicingHandlerBridge.manualSupportCommitStroke();
                                }
                            }

                            Button {
                                Layout.fillWidth: true
                                enabled: manualSupportActive
                                font: Typography.caption
                                text: qsTr("Undo")

                                onClicked: {
                                    ActionManager.triggerAction("edit.undo", {});
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Button {
                                Layout.fillWidth: true
                                enabled: manualSupportActive
                                font: Typography.caption
                                text: qsTr("Erase all painting")

                                onClicked: {
                                    SlicingHandlerBridge.manualSupportClearStrokes();
                                }
                            }

                            Button {
                                Layout.fillWidth: true
                                enabled: manualSupportActive && manualSupportBrushShape === "gap"
                                font: Typography.caption
                                text: qsTr("Perform")
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            text: qsTr("Left: Enforce  Right: Block  Shift+Left: Erase")
                            wrapMode: Text.WordWrap
                        }

                        Item {
                            Layout.preferredHeight: 2
                        }
                    }
                }
            }
        }
    }

    // Manual Support Debug Data Panel
    DraggablePanel {
        id: manualSupportDebugPanel

        contentMargin: 0
        dragHandleHeight: 14
        height: Math.min(parent.height - 160, 420)
        maxX: parent.width - width - 16
        maxY: parent.height - height - 16
        minX: 16
        minY: 16
        showDragHandle: true
        visible: manualSupportDebugPanelVisible
        width: 300
        x: Math.min(parent.width - width - 16, manualSupportPanel.x + manualSupportPanel.width + 12)
        y: Math.max(16, Math.min(manualSupportPanel.y, parent.height - height - 16))
        z: 100

        onVisibleChanged: {
            if (visible) {
                Qt.callLater(placeManualSupportDebugPanel);
            }
        }

        contentItem: Component {
            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    color: "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 8
                        spacing: 8

                        Icon {
                            color: Theme.res.textFillColorPrimary
                            height: 16
                            source: FluentIcons.graph_Settings
                            width: 16
                        }
                        Label {
                            Layout.fillWidth: true
                            color: Theme.res.textFillColorPrimary
                            font: Typography.bodyStrong
                            text: qsTr("Manual Support Debug Data")
                        }
                        IconButton {
                            Layout.preferredHeight: 28
                            Layout.preferredWidth: 28
                            icon.height: 14
                            icon.name: FluentIcons.graph_ChromeClose
                            icon.width: 14
                            radius: 4

                            onClicked: {
                                manualSupportDebugPanelVisible = false;
                            }
                        }
                    }

                    Rectangle {
                        anchors.bottom: parent.bottom
                        color: Theme.res.dividerStrokeColorDefault
                        height: 1
                        width: parent.width
                    }
                }

                ColumnLayout {
                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    Layout.leftMargin: 10
                    Layout.rightMargin: 10
                    Layout.topMargin: 10
                    spacing: 4

                    CheckBox {
                        checked: manualDebugShowActor
                        font: Typography.caption
                        text: qsTr("Show Debug Actor")

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowActor = checked;
                            pushManualSupportDebugOptions();
                        }
                    }
                    CheckBox {
                        checked: manualDebugShowStrokePolyline
                        font: Typography.caption
                        text: qsTr("Show Candidate Surfaces (preview layer)")

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowStrokePolyline = checked;
                            pushManualSupportDebugOptions();
                        }
                    }
                    CheckBox {
                        checked: manualDebugShowStrokePoints
                        font: Typography.caption
                        text: qsTr("Show Pick-line Layer (ray/normal)")

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowStrokePoints = checked;
                            pushManualSupportDebugOptions();
                        }
                    }
                    CheckBox {
                        checked: manualDebugShowPickNormals
                        font: Typography.caption
                        text: qsTr("Pick-line layer synchronization (compatibility)")
                        visible: false

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowPickNormals = checked;
                            pushManualSupportDebugOptions();
                        }
                    }
                    CheckBox {
                        checked: manualDebugShowProjectedRing
                        font: Typography.caption
                        text: qsTr("Show Projection Ring")

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowProjectedRing = checked;
                            pushManualSupportDebugOptions();
                        }
                    }
                    CheckBox {
                        checked: manualDebugShowMergedSelectionSurfaceOutline
                        font: Typography.caption
                        text: qsTr("Show Final Surface Contours")

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowMergedSelectionSurfaceOutline = checked;
                            pushManualSupportDebugOptions();
                        }
                    }
                    CheckBox {
                        checked: manualDebugShowContactPatch
                        font: Typography.caption
                        text: qsTr("Show Model Contact Surface")

                        onCheckedChanged: {
                            SlicingHandlerBridge.manualDebugShowContactPatch = checked;
                            pushManualSupportDebugOptions();
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        color: Theme.res.dividerStrokeColorDefault
                        height: 1
                    }

                    CheckBox {
                        checked: SlicingHandlerBridge.showOriginalModel
                        font: Typography.caption
                        text: qsTr("Show Original Model")

                        onCheckedChanged: {
                            SlicingHandlerBridge.showOriginalModel = checked;
                        }
                    }
                    CheckBox {
                        checked: SlicingHandlerBridge.showSlicingModel
                        font: Typography.caption
                        text: qsTr("Show Slicing Model")

                        onCheckedChanged: {
                            SlicingHandlerBridge.showSlicingModel = checked;
                        }
                    }

                    Item {
                        Layout.fillHeight: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        Button {
                            Layout.fillWidth: true
                            font: Typography.caption
                            text: qsTr("Show All")

                            onClicked: {
                                SlicingHandlerBridge.manualDebugShowActor = true;
                                SlicingHandlerBridge.manualDebugShowStrokePolyline = true;
                                SlicingHandlerBridge.manualDebugShowStrokePoints = true;
                                SlicingHandlerBridge.manualDebugShowPickNormals = true;
                                SlicingHandlerBridge.manualDebugShowProjectedRing = true;
                                SlicingHandlerBridge.manualDebugShowMergedSelectionSurfaceOutline = true;
                                SlicingHandlerBridge.manualDebugShowContactPatch = true;
                                pushManualSupportDebugOptions();
                            }
                        }
                        Button {
                            Layout.fillWidth: true
                            font: Typography.caption
                            text: qsTr("Hide All")

                            onClicked: {
                                SlicingHandlerBridge.manualDebugShowActor = false;
                                SlicingHandlerBridge.manualDebugShowStrokePolyline = false;
                                SlicingHandlerBridge.manualDebugShowStrokePoints = false;
                                SlicingHandlerBridge.manualDebugShowPickNormals = false;
                                SlicingHandlerBridge.manualDebugShowProjectedRing = false;
                                SlicingHandlerBridge.manualDebugShowMergedSelectionSurfaceOutline = false;
                                SlicingHandlerBridge.manualDebugShowContactPatch = false;
                                pushManualSupportDebugOptions();
                            }
                        }
                    }
                }
            }
        }
    }

    PanelSurface {
        objectName: "slicing.preview.unavailable"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 100
        width: Math.min(560, parent.width - 48)
        height: unavailableMessage.implicitHeight + 32
        visible: SlicingPreviewBridge.printOutputReady && !SlicingPreviewBridge.geometryAvailable
        z: 90
        ColumnLayout {
            id: unavailableMessage
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 16
            Label {
                text: SlicingPreviewBridge.previewStatusMessage
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
            }
            Label {
                text: qsTr("The G-code output can still be exported from the toolbar below.")
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
            }
        }
    }

    ToolpathPreviewLegendPanel {
        // The shared Toolpath/G-code panel sits on the right, beside
        // the vertical layer scrubber. The Dock workspace tabs occupy the
        // upper-left corner of the viewport.
        id: toolpathPreviewLegendPanel
        plateNumber: centralFragment.ordinaryPreview && centralFragment.currentPlate ? centralFragment.currentPlate.number : 0
        anchors.right: parent.right
        anchors.rightMargin: 108
        anchors.top: parent.top
        anchors.topMargin: 122
        maximumExpandedHeight: Math.max(44,
                                        parent.height
                                        - 16 - PrintWorkspaceStyle.globalCommandBarHeight - 12 - y)
        z: 99
    }

    ToolpathPreviewLayerSlider {
        anchors.right: parent.right
        anchors.rightMargin: 12
        anchors.top: parent.top
        anchors.topMargin: 78
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16 + PrintWorkspaceStyle.globalCommandBarHeight + 12
        z: 99
    }
}
