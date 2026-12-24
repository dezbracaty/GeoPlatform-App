import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0
import "../../../components"

Item {
    id: root
    objectName: "fiberMaskPanel"
    anchors.fill: parent
    clip: true
    visible: FiberMaskBridge.active
    implicitHeight: creating ? creationLayout.implicitHeight
        : editorExpanded ? 550 : Math.min(550, titleBar.Layout.preferredHeight + 19
            + maskControls.implicitHeight + (errorLabel.visible ? errorLabel.implicitHeight : 0))
    property bool maskListCollapsed: false
    readonly property int editorPage: editorTabs.currentIndex
    readonly property bool sectionInFooter: editorPage === 0 &&
        width - 32 >= sectionToggle.implicitWidth + cancelButton.implicitWidth + confirmButton.implicitWidth + 32
    readonly property bool compactActions: width - 32 <
        cancelButton.implicitWidth + confirmButton.implicitWidth + 32 +
        (sectionInFooter ? sectionToggle.implicitWidth : 0)
    SmoothUI.theme: Theme.of(root)
    readonly property var state: FiberMaskBridge.state
    readonly property int stage: Number(state.stage || 0)
    readonly property int maskShape: Number(state.shape || 0)
    readonly property bool creating: state.creating === true
    readonly property bool creatingBox: creating && maskShape === 0
    readonly property bool editorExpanded: state.editing === true || state.copyPlacement === true
    readonly property bool showingParameters: !creating && state.editing === true && editorPage === 1
    readonly property bool rangeAvailable: state.canEditZRange === true
    readonly property bool editingRange: rangeAvailable && heightMode.currentIndex === 1
    signal viewportFocusRequested()
    property bool flushingInputs: false
    readonly property string editIdentity: String(state.modelId) + ":" + String(state.selectedMaskId)
    onEditIdentityChanged: {
        renaming = false;
        if (heightMode) heightMode.currentIndex = 0;
        parametersLoader?.item?.resetLocalDraftInputs();
    }
    onCreatingChanged: {
        if (draftDetails) draftDetails.checked = false;
        resetEditorInputs();
    }
    onRangeAvailableChanged: if (!rangeAvailable && heightMode) heightMode.currentIndex = 0
    property bool renaming: false
    function flushEditorInputs() {
        if (flushingInputs) return;
        flushingInputs = true;
        if (creating) {
            draftDimensions.submit();
            draftPosition.submit();
            draftRotation.submit();
        } else {
            for (let i = 0; i < geometryGroups.count; ++i)
                geometryGroups.itemAt(i).submit();
            if (renaming) finishRename();
            depthInput.submit();
            sectionHeightBox.submit();
            parametersLoader.item?.flushLocalDraftInputs();
        }
        flushingInputs = false;
    }
    function resetEditorInputs() {
        parametersLoader?.item?.resetLocalDraftInputs();
        renaming = false;
        if (!draftRotation || !geometryGroups)
            return;
        for (let i = 0; i < geometryGroups.count; ++i)
            geometryGroups.itemAt(i).reset();
        draftDimensions.reset();
        draftPosition.reset();
        draftRotation.reset();
    }
    function selectEditorPage(index) {
        flushEditorInputs();
        editorTabs.currentIndex = index;
        forceActiveFocus();
    }
    Connections {
        target: FiberMaskBridge
        function onCommitInputsRequested() { root.flushEditorInputs(); }
        function onCreationCompleted() { editorTabs.currentIndex = 0; }
    }
    Shortcut {
        sequences: ["Escape", "Ctrl+Escape"]
        context: Qt.WindowShortcut
        enabled: root.visible && root.creating
        autoRepeat: false
        onActivated: root.send("cancelNew")
    }
    function finishRename() {
        if (!renaming) return;
        const value = nameInput.text;
        renaming = false;
        if (value.trim().length > 0 && value !== state.name)
            send("name", {value: value});
    }
    readonly property color muted: SmoothUI.theme.res.textFillColorSecondary
    readonly property color subtle: SmoothUI.theme.res.textFillColorTertiary
    readonly property color divider: SmoothUI.theme.res.dividerStrokeColorDefault
    function send(operation, values) {
        FiberMaskBridge.request(operation, values || {});
    }

    component EditorNumberBox: NumberBox {
        id: numberInput
        property real projectedValue: 0
        property bool userEdited: false
        signal edited(real newValue)
        Binding on value { value: numberInput.projectedValue; when: !numberInput.userEdited }
        onTextEdited: userEdited = true
        onValueChanged: {
            if (value === null) return;
            if ((userEdited || activeFocus) && Number(value) !== projectedValue)
                edited(Number(value));
            else if (!userEdited)
                text = Number(value).toFixed(precision);
        }
        function submit() {
            if (userEdited) editingFinished();
        }
        Connections {
            target: numberInput
            function onEditingFinished() { numberInput.userEdited = false; }
        }
    }


    component PanelButton: Button {
        Layout.minimumWidth: 0
        flat: true
        font: Typography.caption
        implicitHeight: 28
        ToolTip.visible: hovered && contentItem.truncated
        ToolTip.text: text
        contentItem: Label {
            text: parent.text
            font: parent.font
            color: parent.SmoothUI.textColor
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }

    component DraftFields: RowLayout {
        id: group
        required property string operation
        required property var fields
        spacing: 5
        function submit() {
            for (let i = 0; i < entries.count; ++i)
                entries.itemAt(i).submit();
        }
        function reset() {
            for (let i = 0; i < entries.count; ++i)
                entries.itemAt(i).reset();
        }
        Repeater {
            id: entries
            model: group.fields
            delegate: AxisField {
                required property var modelData
                fieldName: "fiberMaskDraft_" + modelData.key
                label: modelData.label
                precision: 3
                value: Number(root.state[modelData.key] || 0)
                valueAvailable: root.stage > 0 && (modelData.key !== "height" || root.stage === 3
                    || (root.creatingBox && root.stage === 2 && value > 0))
                enabled: root.stage === 3 || (root.creatingBox && root.stage === 2)
                invalid: root.creatingBox && (root.state.invalidBoxDimensions || []).indexOf(modelData.key) >= 0
                submitOnEnter: root.creatingBox && root.stage === 2 && modelData.key === "height"
                onCommitted: function(value) {
                    const values = {};
                    values[modelData.key] = value;
                    root.send(group.operation, values);
                }
                onRejected: {
                    if (!root.creatingBox)
                        return;
                    const values = {};
                    values[modelData.key] = "";
                    root.send(group.operation, values);
                }
            }
        }
    }

    ColumnLayout {
        id: creationLayout
        objectName: "fiberMaskCreationPanel"
        anchors.fill: parent
        spacing: 0
        visible: root.creating

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 42
            color: root.SmoothUI.theme.res.subtleFillColorSecondary
            Label {
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                text: root.maskShape === 1 ? qsTr("New cylinder mask") : qsTr("New box mask")
                font: Typography.bodyStrong
            }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: root.divider }
        ScrollView {
            id: draftScroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.preferredHeight: draftContent.implicitHeight + topPadding + bottomPadding
            contentWidth: availableWidth
            contentHeight: draftContent.implicitHeight
            leftPadding: 16
            rightPadding: 16
            topPadding: 12
            bottomPadding: 12
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            ColumnLayout {
                id: draftContent
                width: draftScroll.availableWidth
                spacing: 8
                Label {
                    text: qsTr("Shape")
                    color: root.muted
                    font: Typography.caption
                    visible: root.stage === 0 || root.creatingBox
                }
                RowLayout {
                    id: shapeButtons
                    objectName: "fiberMaskShapeButtons"
                    Layout.fillWidth: true
                    spacing: 8
                    visible: root.stage === 0 || root.creatingBox
                    Repeater {
                        model: [
                            { key: "box", value: 0, name: qsTr("Cuboid"),
                              path: "M8.5 1.5 L15.5 4.7 L15.5 12.2 L8.5 15.5 L1.5 12.2 L1.5 4.7 Z M1.5 4.7 L8.5 8 L15.5 4.7 M8.5 8 L8.5 15.5" },
                            { key: "cylinder", value: 1, name: qsTr("Cylinder"),
                              path: "M2 4.5 C2 0.7 15 0.7 15 4.5 C15 8.3 2 8.3 2 4.5 Z M2 4.5 L2 12.5 C2 16.3 15 16.3 15 12.5 L15 4.5" }
                        ]
                        IconButton {
                            id: shapeButton
                            required property var modelData
                            objectName: "fiberMaskShape_" + modelData.key
                            Layout.preferredWidth: 38
                            Layout.preferredHeight: 36
                            radius: root.SmoothUI.radius
                            highlighted: root.maskShape === modelData.value
                            enabled: root.stage === 0 || highlighted
                            Accessible.name: modelData.name
                            ToolTip.delay: Theme.tooltipDelay
                            ToolTip.visible: hovered
                            ToolTip.text: modelData.name
                            contentItem: Item {
                                Shape {
                                    width: 17
                                    height: 17
                                    anchors.centerIn: parent
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: shapeButton.highlighted
                                            ? root.SmoothUI.theme.res.textOnAccentFillColorPrimary
                                            : root.SmoothUI.theme.res.textFillColorPrimary
                                        fillColor: "transparent"
                                        joinStyle: ShapePath.RoundJoin
                                        capStyle: ShapePath.RoundCap
                                        PathSvg { path: shapeButton.modelData.path }
                                    }
                                }
                            }
                            onClicked: {
                                root.send("shape", {value: modelData.value});
                                root.viewportFocusRequested();
                            }
                        }
                    }
                    Item { Layout.fillWidth: true }
                }
                Rectangle {
                    Layout.fillWidth: true
                    height: 1
                    color: root.divider
                    visible: shapeButtons.visible
                }
                Label {
                    text: qsTr("Mask dimensions") + " / mm"
                    color: root.muted
                    font: Typography.caption
                }
                DraftFields {
                    id: draftDimensions
                    Layout.fillWidth: true
                    operation: "dimensions"
                    fields: root.maskShape === 1
                        ? [{key: "width", label: qsTr("Diameter")}, {key: "height", label: qsTr("Height")}]
                        : [{key: "width", label: qsTr("W")}, {key: "length", label: qsTr("L")},
                           {key: "height", label: qsTr("H")}]
                }
                Label {
                    Layout.fillWidth: true
                    text: {
                        if (root.state.error)
                            return root.state.error;
                        if (!root.creatingBox)
                            return root.stage === 3 ? qsTr("The initial height spans the model.")
                                                    : qsTr("Drag from the center to set the diameter.");
                        switch (root.stage) {
                        case 1: return qsTr("Width and length follow the opposite corner.");
                        case 2: return qsTr("Click to set the height, or enter a height and press Enter.");
                        case 3: return qsTr("Adjust the dimensions before saving.");
                        default: return qsTr("Select the first corner of the rectangle.");
                        }
                    }
                    font: Typography.caption
                    color: root.state.error ? root.SmoothUI.theme.res.systemFillColorCritical : root.muted
                    wrapMode: Text.Wrap
                }
                Button {
                    id: draftDetails
                    objectName: "fiberMaskDraftDetails"
                    visible: root.stage === 3 && root.maskShape === 1
                    checkable: true
                    flat: true
                    font: Typography.caption
                    icon.name: checked ? FluentIcons.graph_ChevronUp : FluentIcons.graph_ChevronDown
                    text: qsTr("Position and rotation")
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    visible: draftDetails.visible && draftDetails.checked
                    Label { text: qsTr("Position") + " / mm"; color: root.muted; font: Typography.caption }
                    DraftFields {
                        id: draftPosition
                        Layout.fillWidth: true
                        operation: "position"
                        fields: [{key: "x", label: "X"}, {key: "y", label: "Y"}, {key: "z", label: "Z"}]
                    }
                    Label { text: qsTr("Rotation") + " / °"; color: root.muted; font: Typography.caption }
                    DraftFields {
                        id: draftRotation
                        Layout.fillWidth: true
                        operation: "rotation"
                        fields: [{key: "rx", label: "X"}, {key: "ry", label: "Y"}, {key: "rz", label: "Z"}]
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: root.divider }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 44
            color: root.SmoothUI.theme.res.subtleFillColorSecondary
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 8
                Item { Layout.fillWidth: true }
                Button {
                    objectName: "fiberMaskDraftCancel"
                    text: qsTr("Cancel")
                    font: Typography.caption
                    onClicked: root.send("cancelNew")
                }
                Button {
                    objectName: "fiberMaskDraftSave"
                    text: qsTr("Save mask")
                    font: Typography.caption
                    visible: root.maskShape === 1 || root.stage === 3
                    enabled: root.state.canConfirm === true
                    highlighted: true
                    onClicked: root.send("confirm")
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        visible: !root.creating

        Rectangle {
            id: titleBar
            Layout.fillWidth: true
            Layout.preferredHeight: 42
            color: root.SmoothUI.theme.res.subtleFillColorSecondary
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                Icon {
                    source: FluentIcons.graph_MapLayers
                    color: root.subtle
                    width: 20
                    height: 20
                }
                Label {
                    text: qsTr("Fiber masks")
                    font: Typography.bodyStrong
                    Layout.fillWidth: true
                }
                PanelButton {
                    objectName: "fiberMaskDoneButton"
                    text: qsTr("Done")
                    onClicked: FiberMaskBridge.finish()
                }
            }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: root.divider }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 10
            spacing: 4

            ScrollView {
                id: maskControlsScroll
                Layout.fillWidth: true
                Layout.minimumHeight: 0
                Layout.fillHeight: root.editorExpanded && root.height < root.implicitHeight
                Layout.maximumHeight: Layout.preferredHeight
                Layout.preferredHeight: Math.min(maskControls.implicitHeight,
                    Math.max(24, root.height - titleBar.Layout.preferredHeight
                        - (root.editorExpanded ? footerBar.Layout.preferredHeight
                           + editorTabs.Layout.preferredHeight + (root.sectionInFooter ? 0 : sectionToggle.implicitHeight)
                           + (root.editorPage === 1 ? Math.min(150, root.height * .32) : 60) : 19)
                        - (errorLabel.visible ? errorLabel.implicitHeight : 0)))
                contentWidth: availableWidth
                contentHeight: maskControls.implicitHeight
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ColumnLayout {
                    id: maskControls
                    width: maskControlsScroll.availableWidth
                    spacing: 4
                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: root.state.modelName || ""
                            font: Typography.bodyStrong
                            elide: Text.ElideMiddle
                        }
                        Button {
                            objectName: "fiberMaskNewButton"
                            icon.name: FluentIcons.graph_Add
                            text: qsTr("New mask")
                            flat: true
                            font: Typography.caption
                            onClicked: {
                                root.send("new", {shape: 0});
                                if (root.creating)
                                    root.viewportFocusRequested();
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("%1 masks").arg(maskList.activeGroup?.count || 0)
                            color: root.subtle
                            font: Typography.caption
                        }
                        PrintPopoverHeader.PanelFoldButton {
                            objectName: "fiberMaskListFoldButton"
                            folded: root.maskListCollapsed
                            Accessible.name: folded ? qsTr("Expand mask list") : qsTr("Collapse mask list")
                            onToggleRequested: root.maskListCollapsed = !root.maskListCollapsed
                        }
                    }
                    FiberMaskListPanel {
                        id: maskList
                        visible: !root.maskListCollapsed
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.preferredHeight: Math.min(Math.max(30, contentHeight + 2),
                            root.editorExpanded ? Math.min(132, Math.max(30, root.height * 0.24)) : 144)
                    }
                    Label {
                        objectName: "fiberMaskOrderHint"
                        visible: !root.maskListCollapsed
                        Layout.fillWidth: true
                        text: qsTr("Later masks override earlier masks")
                        color: root.subtle
                        font: Typography.caption
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        objectName: "fiberMaskListActions"
                        visible: !root.maskListCollapsed && root.state.editing === true
                        Layout.fillWidth: true
                        spacing: 4
                        Button {
                            objectName: "fiberMaskMoveUpButton"
                            flat: true
                            icon.name: FluentIcons.graph_Up
                            implicitWidth: 28
                            implicitHeight: 28
                            enabled: maskList.selectedIndex > 0
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Move earlier")
                            Accessible.name: ToolTip.text
                            onClicked: root.send("reorder", {direction: -1})
                        }
                        Button {
                            objectName: "fiberMaskMoveDownButton"
                            flat: true
                            icon.name: FluentIcons.graph_Down
                            implicitWidth: 28
                            implicitHeight: 28
                            enabled: maskList.selectedIndex >= 0 && maskList.selectedIndex < maskList.activeGroup.count - 1
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Move later")
                            Accessible.name: ToolTip.text
                            onClicked: root.send("reorder", {direction: 1})
                        }
                        PanelButton {
                            objectName: "fiberMaskLocateButton"
                            Layout.fillWidth: true
                            text: qsTr("Locate")
                            enabled: root.state.editing === true
                            onClicked: root.send("locate")
                        }
                        PanelButton {
                            objectName: "fiberMaskRenameButton"
                            Layout.fillWidth: true
                            text: qsTr("Rename")
                            enabled: root.stage === 3
                            onClicked: {
                                root.renaming = true;
                                nameInput.text = root.state.name || "";
                                nameInput.forceActiveFocus();
                                nameInput.selectAll();
                            }
                        }
                        PanelButton {
                            objectName: "fiberMaskCopyButton"
                            Layout.fillWidth: true
                            text: qsTr("Copy mask")
                            enabled: root.state.editing === true
                            onClicked: root.send("copy")
                        }
                        PanelButton {
                            objectName: "fiberMaskDeleteButton"
                            Layout.fillWidth: true
                            text: qsTr("Delete")
                            enabled: root.state.editing === true
                            onClicked: root.send("remove")
                        }
                    }
                    TextField {
                        id: nameInput
                        objectName: "fiberMaskNameField"
                        Layout.fillWidth: true
                        visible: !root.maskListCollapsed && root.renaming
                        placeholderText: qsTr("Mask name")
                        onEditingFinished: root.finishRename()
                        Keys.onEscapePressed: root.renaming = false
                    }
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: root.divider; visible: root.editorExpanded }
            SegmentedControl {
                id: editorTabs
                visible: root.editorExpanded
                objectName: "fiberMaskTabs"
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                currentIndex: 0
                SegmentedButton {
                    objectName: "fiberMaskGeometryTab"
                    width: editorTabs.width / 2
                    height: editorTabs.height
                    text: qsTr("Position and dimensions")
                    onClicked: root.selectEditorPage(0)
                }
                SegmentedButton {
                    objectName: "fiberMaskParametersTab"
                    width: editorTabs.width / 2
                    height: editorTabs.height
                    text: qsTr("Fiber parameters")
                    onClicked: root.selectEditorPage(1)
                }
            }
        }

        Loader {
            id: parametersLoader
            objectName: "fiberMaskParameterPanel"
            active: root.showingParameters
            visible: active
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.topMargin: 8
            sourceComponent: SlicingSettingsContent {
                automationNamespace: "fiberMask.parameters"
                compactPanel: true
                embedded: true
                localMode: true
                localDraftRows: FiberMaskBridge.parameters
                localDraftId: root.editIdentity
                showAdvancedMode: true
                showParamKeys: false
                fiberAvailable: true
                onLocalDraftEdited: (key, value, inherit) => root.send("parameter", {key: key, value: value, inherit: inherit})
            }
        }

        ScrollView {
            id: editorScroll
            visible: root.editorExpanded && (root.editorPage === 0 || root.state.showSection === true)
            objectName: "fiberMaskEditorScroll"
            contentWidth: availableWidth
            contentHeight: editorContent.implicitHeight
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: root.editorPage === 1 ? Math.min(contentHeight, root.height * .28) : -1
            Layout.maximumHeight: root.editorPage === 1 ? Layout.preferredHeight : Infinity
            Layout.minimumHeight: 0
            Layout.topMargin: 8
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            ColumnLayout {
                id: editorContent
                objectName: "fiberMaskEditorContent"
                width: editorScroll.availableWidth
                spacing: 8
                Label {
                    Layout.fillWidth: true
                    visible: root.state.copyPlacement === true && root.editorPage === 0
                    text: qsTr("Hold %1 and click to place the copy.").arg(Qt.platform.os === "osx" ? "⌘ Command" : "Ctrl")
                    font: Typography.caption
                    wrapMode: Text.Wrap
                    color: root.muted
                }
                Label {
                    Layout.fillWidth: true
                    visible: root.editorPage === 0
                    text: [qsTr("Box"), qsTr("Cylinder"), qsTr("Sphere")][Number(root.state.shape || 0)] + " · " + qsTr("Model coordinates")
                    font: Typography.caption
                    color: root.subtle
                }
                SegmentedControl {
                    id: heightMode
                    objectName: "fiberMaskHeightMode"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 32
                    currentIndex: 0
                    visible: root.editorPage === 0 && root.rangeAvailable
                    SegmentedButton {
                        objectName: "fiberMaskCenterHeightMode"
                        width: heightMode.width / 2
                        height: heightMode.height
                        text: qsTr("Center + height")
                        onClicked: {
                            root.flushEditorInputs();
                            heightMode.currentIndex = 0;
                        }
                    }
                    SegmentedButton {
                        objectName: "fiberMaskZRangeMode"
                        width: heightMode.width / 2
                        height: heightMode.height
                        text: qsTr("Start and end Z")
                        onClicked: {
                            root.flushEditorInputs();
                            heightMode.currentIndex = 1;
                        }
                    }
                }
                Repeater {
                    id: geometryGroups
                    model: [
                        { title: qsTr("Mask dimensions") + " / mm", operation: "dimensions", keys: ["width", "length", "height"], labels: [qsTr("W"), qsTr("L"), qsTr("H")] },
                        { title: qsTr("Model Z range") + " / mm", operation: "zRange", keys: ["startZ", "endZ"], labels: [qsTr("Start Z"), qsTr("End Z")] },
                        { title: qsTr("Position") + " / mm", operation: "position", keys: ["x", "y", "z"], labels: ["X", "Y", "Z"] },
                        { title: qsTr("Rotation") + " / °", operation: "rotation", keys: ["rx", "ry", "rz"], labels: ["X", "Y", "Z"] }
                    ]
                    delegate: ColumnLayout {
                        id: geometryGroup
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 4
                        visible: root.editorPage === 0 && (modelData.operation !== "zRange" || root.editingRange)
                        function submit() {
                            for (let i = 0; i < fields.count; ++i)
                                fields.itemAt(i).submit();
                        }
                        function reset() {
                            for (let i = 0; i < fields.count; ++i)
                                fields.itemAt(i).reset();
                        }
                        Label {
                            text: geometryGroup.modelData.title
                            color: root.muted
                            font: Typography.caption
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 5
                            Repeater {
                                id: fields
                                model: geometryGroup.modelData.keys
                                delegate: AxisField {
                                    required property int index
                                    required property string modelData
                                    fieldName: "fiberMask_" + modelData
                                    label: modelData === "width" && Number(root.state.shape) !== 0 ? "Ø" : geometryGroup.modelData.labels[index]
                                    precision: 3
                                    value: Number(root.state[modelData] || 0)
                                    visible: (modelData !== "length" || root.maskShape === 0) &&
                                        (modelData !== "height" || (root.maskShape !== 2 && !root.editingRange))
                                    enabled: (root.stage === 3 && (modelData !== "z" || !root.editingRange)) ||
                                        ((root.stage === 1 || root.stage === 2) &&
                                         geometryGroup.modelData.operation === "dimensions" &&
                                         (root.stage !== 1 || modelData !== "height"))
                                    onCommitted: function(value) {
                                        let values = {};
                                        values[modelData] = value;
                                        root.send(geometryGroup.modelData.operation, values);
                                    }
                                    Connections {
                                        target: root
                                        function onEditIdentityChanged() { reset(); }
                                    }
                                }
                            }
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: root.editorPage === 0 && Number(root.state.shape) !== 0 && (root.stage === 1 || root.stage === 2)
                    Label { text: qsTr("Signed depth") }
                    EditorNumberBox {
                        id: depthInput
                        objectName: "fiberMaskDepthBox"
                        Layout.fillWidth: true
                        visible: root.stage === 2
                        projectedValue: Number(root.state.depth || 0)
                        precision: 3
                        smallChange: 0.1
                        placementMode: NumberBoxType.Inline
                        onEdited: newValue => root.send("depth", {value: newValue})
                    }
                    PanelButton {
                        text: qsTr("Next")
                        enabled: root.stage === 1 ? Number(root.state.width) > 0 && Number(root.state.length) > 0 : Number(root.state.height) > 0
                        onClicked: root.send("next")
                    }
                }
                Label {
                    visible: root.editorPage === 0 && root.stage === 3 && root.state.snapped === true
                    Layout.fillWidth: true
                    text: qsTr("Snapped to model bounds")
                    color: root.subtle
                    font: Typography.caption
                    wrapMode: Text.Wrap
                }

                Column {
                    visible: root.state.showSection === true
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: 5
                    Label {
                        text: qsTr("Coverage preview")
                        font: Typography.bodyStrong
                    }
                    Item {
                        id: sectionHeightRow
                        width: editorScroll.availableWidth
                        implicitHeight: Math.max(sectionHeightLabel.implicitHeight,
                                                 sectionHeightBox.implicitHeight)
                        height: implicitHeight
                        Label {
                            id: sectionHeightLabel
                            width: Math.min(implicitWidth, editorScroll.availableWidth * 0.45)
                            anchors.verticalCenter: parent.verticalCenter
                            wrapMode: Text.Wrap
                            text: qsTr("Section height / mm")
                        }
                        EditorNumberBox {
                            id: sectionHeightBox
                            objectName: "fiberMaskSectionHeightBox"
                            x: sectionHeightLabel.width + 8
                            width: Math.max(0, Math.min(sectionHeightRow.width,
                                                     editorScroll.availableWidth) - x)
                            anchors.verticalCenter: parent.verticalCenter
                            projectedValue: Number(root.state.sectionZ || 0)
                            precision: 2
                            smallChange: 0.2
                            placementMode: NumberBoxType.Inline
                            onEdited: newValue => root.send("section", {z: newValue})
                        }
                    }
                    Label {
                        width: editorScroll.availableWidth
                        text: qsTr("Gray: model · Yellow: mask coverage")
                        font: Typography.caption
                        color: root.muted
                        wrapMode: Text.Wrap
                    }
                    Canvas {
                        id: sectionCanvas
                        objectName: "fiberMaskSectionCanvas"
                        width: editorScroll.availableWidth
                        height: 200
                        readonly property var section: root.state.section || ({})
                        Label {
                            anchors.centerIn: parent
                            visible: !sectionCanvas.section.valid
                            text: qsTr("No section at this height")
                            color: root.muted
                        }
                        onSectionChanged: requestPaint()
                        onWidthChanged: requestPaint()
                        onPaint: {
                            let ctx = getContext("2d");
                            ctx.clearRect(0, 0, width, height);
                            if (!section.valid)
                                return;
                            const sx = Math.max(0.001, section.maxX - section.minX);
                            const sy = Math.max(0.001, section.maxY - section.minY);
                            const scale = Math.min((width - 16) / sx, (height - 16) / sy);
                            const ox = (width - sx * scale) / 2;
                            const oy = (height - sy * scale) / 2;
                            function paint(triangles, color) {
                                ctx.fillStyle = color;
                                for (let t of triangles) {
                                    ctx.beginPath();
                                    ctx.moveTo(ox + (t[0] - section.minX) * scale, height - oy - (t[1] - section.minY) * scale);
                                    ctx.lineTo(ox + (t[2] - section.minX) * scale, height - oy - (t[3] - section.minY) * scale);
                                    ctx.lineTo(ox + (t[4] - section.minX) * scale, height - oy - (t[5] - section.minY) * scale);
                                    ctx.closePath();
                                    ctx.fill();
                                }
                            }
                            paint(section.model || [], "#76808c");
                            paint(section.covered || [], "#f4b632");
                        }
                    }
                }
            }
        }

        Label {
            id: errorLabel
            objectName: "fiberMaskError"
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            visible: String(root.state.error || "").length > 0
            text: root.state.error || ""
            color: root.SmoothUI.theme.res.systemFillColorCritical
            wrapMode: Text.Wrap
        }
        RowLayout {
            id: parameterSectionRow
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            visible: root.editorExpanded && !root.sectionInFooter
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: root.divider; visible: root.editorExpanded }
        Rectangle {
            id: footerBar
            visible: root.editorExpanded
            Layout.fillWidth: true
            Layout.preferredHeight: 44
            color: root.SmoothUI.theme.res.subtleFillColorSecondary
            RowLayout {
                id: actions
                objectName: "fiberMaskActions"
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 8
                RowLayout {
                    id: geometrySectionRow
                    visible: root.sectionInFooter
                    Layout.minimumWidth: root.sectionInFooter ? sectionToggle.implicitWidth : 0
                }
                CheckBox {
                    id: sectionToggle
                    objectName: "fiberMaskSectionToggle"
                    parent: root.sectionInFooter ? geometrySectionRow : parameterSectionRow
                    Layout.minimumWidth: 0
                    Layout.alignment: Qt.AlignLeft | Qt.AlignVCenter
                    text: qsTr("Show section")
                    checked: root.state.showSection === true
                    enabled: root.stage === 3
                    font: Typography.caption
                    onClicked: root.send("section", {show: checked})
                }
                Label {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    visible: root.editorPage === 1 && root.state.editing === true || root.state.dirty === true
                    text: root.state.dirty ? qsTr("Unsaved changes")
                        : qsTr("Mask %1 · %2").arg(maskList.selectedIndex + 1).arg(FiberMaskBridge.parameters.some(parameter => parameter.overridden) ? qsTr("Local override") : qsTr("Inherited"))
                    color: root.subtle
                    font: Typography.caption
                    elide: Text.ElideRight
                }
                Item { Layout.fillWidth: true; Layout.minimumWidth: 0; visible: root.editorPage === 0 && !root.state.dirty }
                PanelButton {
                    id: cancelButton
                    objectName: "fiberMaskCancelButton"
                    Layout.fillWidth: root.compactActions
                    Layout.maximumWidth: implicitWidth
                    text: qsTr("Cancel changes")
                    onClicked: {
                        root.resetEditorInputs();
                        root.send("discard");
                    }
                }
                PanelButton {
                    id: confirmButton
                    objectName: "fiberMaskConfirmButton"
                    Layout.fillWidth: root.compactActions
                    Layout.maximumWidth: implicitWidth
                    flat: false
                    highlighted: true
                    text: root.state.editing === true ? qsTr("Save changes") : qsTr("Confirm")
                    enabled: root.state.canConfirm === true
                    onClicked: root.send("confirm")
                }
            }
        }
    }
}
