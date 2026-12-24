import QtQuick
import QtQuick.Layouts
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
    readonly property bool creating: state.creating === true
    signal viewportFocusRequested()
    property var parameterValues: ({})
    property var parameterDrafts: ({})
    property bool flushingInputs: false
    readonly property string editIdentity: String(state.modelId) + ":" + String(state.selectedMaskId)
    onEditIdentityChanged: {
        parameterDrafts = ({});
        renaming = false;
    }
    onCreatingChanged: if (!creating) resetEditorInputs()
    property bool renaming: false
    onVisibleChanged: if (!visible) parameterDrafts = ({})
    ListModel { id: parameterKeys }
    function refreshParameters() {
        const values = {};
        const items = FiberMaskBridge.parameters;
        for (let i = 0; i < items.length; ++i) {
            const key = items[i].key;
            values[key] = items[i];
            if (i < parameterKeys.count && parameterKeys.get(i).settingKey === key)
                continue;
            let found = -1;
            for (let j = i + 1; j < parameterKeys.count; ++j)
                if (parameterKeys.get(j).settingKey === key) { found = j; break; }
            if (found >= 0) parameterKeys.move(found, i, 1);
            else parameterKeys.insert(i, {settingKey: key});
        }
        if (parameterKeys.count > items.length)
            parameterKeys.remove(items.length, parameterKeys.count - items.length);
        parameterValues = values;
    }
    function editParameter(key, text) {
        const drafts = Object.assign({}, parameterDrafts);
        drafts[key] = text;
        parameterDrafts = drafts;
    }
    function submitParameter(key) {
        if (!Object.prototype.hasOwnProperty.call(parameterDrafts, key)) return;
        const text = parameterDrafts[key];
        const drafts = Object.assign({}, parameterDrafts);
        delete drafts[key];
        parameterDrafts = drafts;
        send("parameter", {key: key, value: text});
    }
    function flushEditorInputs() {
        if (flushingInputs) return;
        flushingInputs = true;
        for (let i = 0; i < geometryGroups.count; ++i)
            geometryGroups.itemAt(i).submit();
        if (renaming) finishRename();
        depthInput.submit();
        sectionHeightBox.submit();
        for (const key of Object.keys(parameterDrafts)) submitParameter(key);
        flushingInputs = false;
    }
    function resetEditorInputs() {
        parameterDrafts = ({});
        renaming = false;
        for (let i = 0; i < geometryGroups.count; ++i)
            geometryGroups.itemAt(i).reset();
    }
    function selectEditorPage(index) {
        flushEditorInputs();
        editorTabs.currentIndex = index;
        if (creating)
            viewportFocusRequested();
        else
            forceActiveFocus();
    }
    Component.onCompleted: refreshParameters()
    Connections {
        target: FiberMaskBridge
        function onParametersChanged() { root.refreshParameters(); }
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
    function inheritedText(parameter) {
        if (parameter.boolean)
            return parameter.default === "1" ? qsTr("On") : qsTr("Off");
        for (const option of parameter.choices || []) {
            if (option.value === parameter.default)
                return qsTranslate("LibSlicerSettings", option.label);
        }
        return String(parameter.default ?? "");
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

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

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
                Layout.preferredHeight: Math.min(maskControls.implicitHeight,
                    Math.max(24, root.height - titleBar.Layout.preferredHeight
                        - footerBar.Layout.preferredHeight - editorTabs.Layout.preferredHeight
                        - (root.sectionInFooter ? 0 : sectionToggle.implicitHeight)
                        - (errorLabel.visible ? errorLabel.implicitHeight : 0) - 60))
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
                            icon.name: root.creating ? FluentIcons.graph_ChromeClose : FluentIcons.graph_Add
                            text: root.creating ? qsTr("Cancel creation") : qsTr("New mask")
                            flat: true
                            font: Typography.caption
                            onClicked: {
                                if (root.creating) {
                                    root.send("cancelNew");
                                } else {
                                    root.flushEditorInputs();
                                    root.send("new", {shape: 0});
                                    if (root.creating)
                                        root.viewportFocusRequested();
                                }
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
                        Layout.preferredHeight: Math.min(Math.max(30, contentHeight + 2), Math.max(30, root.height * 0.24))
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
                        visible: !root.maskListCollapsed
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
            Rectangle { Layout.fillWidth: true; height: 1; color: root.divider }
            SegmentedControl {
                id: editorTabs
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

        ScrollView {
            id: editorScroll
            objectName: "fiberMaskEditorScroll"
            contentWidth: availableWidth
            contentHeight: editorContent.implicitHeight
            Layout.fillWidth: true
            Layout.fillHeight: true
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
                Repeater {
                    id: geometryGroups
                    model: [
                        { title: qsTr("Mask dimensions") + " / mm", operation: "dimensions", keys: ["width", "length", "height"], labels: [qsTr("W"), qsTr("L"), qsTr("H")] },
                        { title: qsTr("Position") + " / mm", operation: "position", keys: ["x", "y", "z"], labels: ["X", "Y", "Z"] },
                        { title: qsTr("Rotation") + " / °", operation: "rotation", keys: ["rx", "ry", "rz"], labels: ["X", "Y", "Z"] }
                    ]
                    delegate: ColumnLayout {
                        id: geometryGroup
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 4
                        visible: root.editorPage === 0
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
                                    visible: (modelData !== "length" || Number(root.state.shape) === 0) && (modelData !== "height" || Number(root.state.shape) !== 2)
                                    enabled: root.stage === 3 || ((root.stage === 1 || root.stage === 2) && geometryGroup.modelData.operation === "dimensions" && (root.stage !== 1 || modelData !== "height"))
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

                ColumnLayout {
                    visible: root.editorPage === 1
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: parameterKeys
                        delegate: ColumnLayout {
                            id: parameter
                            required property string settingKey
                            required property int index
                            readonly property var modelData: root.parameterValues[settingKey] || ({key: settingKey, label: "", value: "", unit: "", choices: [], boolean: false, enabled: false, visible: false})
                            readonly property bool applicable: modelData.visible !== false && (modelData.enabled || modelData.overridden || modelData.error)
                            readonly property string section: modelData.sectionTitle || ""
                            readonly property bool startsSection: {
                                if (!section || !applicable) return false;
                                for (let i = index - 1; i >= 0; --i) {
                                    const previous = root.parameterValues[parameterKeys.get(i).settingKey];
                                    if (previous && previous.visible !== false && (previous.enabled || previous.overridden || previous.error))
                                        return previous.sectionTitle !== section;
                                }
                                return true;
                            }
                            objectName: "fiberMaskParameter_" + modelData.key
                            visible: applicable
                            Layout.fillWidth: true
                            spacing: 4
                            Label {
                                visible: parameter.startsSection
                                text: qsTranslate("LibSlicerSettings", parameter.section)
                                Layout.fillWidth: true
                                font: Typography.bodyStrong
                                color: root.muted
                            }
                            Rectangle { visible: parameter.startsSection; Layout.fillWidth: true; height: 1; color: root.divider }
                            LocalProcessParameterRow {
                                Layout.fillWidth: true
                                title: qsTranslate("LibSlicerSettings", parameter.modelData.label)
                                labelObjectName: "fiberMaskLabel_" + parameter.modelData.key
                                inheritanceObjectName: "fiberMaskInherit_" + parameter.modelData.key
                                overridden: parameter.modelData.overridden === true
                                settingEnabled: parameter.modelData.enabled === true
                                inheritedValue: root.inheritedText(parameter.modelData)
                                showInheritedValue: overridden
                                onInheritanceClicked: root.send("parameter", {key: parameter.modelData.key, inherit: overridden, value: parameter.modelData.value})
                                CheckBox {
                                    objectName: "fiberMaskValue_" + parameter.modelData.key
                                    visible: parameter.modelData.boolean
                                    text: ""
                                    Accessible.name: qsTranslate("LibSlicerSettings", parameter.modelData.label)
                                    checked: parameter.modelData.value === "1"
                                    onClicked: root.send("parameter", {key: parameter.modelData.key, value: checked ? "1" : "0"})
                                }
                                ComboBox {
                                    objectName: "fiberMaskChoices_" + parameter.modelData.key
                                    Layout.preferredWidth: 96
                                    implicitHeight: 28
                                    font: Typography.caption
                                    visible: !parameter.modelData.boolean && parameter.modelData.choices.length > 0
                                    model: parameter.modelData.choices.map(option => ({value: option.value, label: qsTranslate("LibSlicerSettings", option.label)}))
                                    textRole: "label"
                                    valueRole: "value"
                                    currentIndex: parameter.modelData.choices.findIndex(option => option.value === parameter.modelData.value)
                                    onActivated: root.send("parameter", {key: parameter.modelData.key, value: currentValue})
                                }
                                TextField {
                                    objectName: "fiberMaskText_" + parameter.modelData.key
                                    Layout.preferredWidth: 90
                                    implicitHeight: 28
                                    font: Typography.caption
                                    visible: !parameter.modelData.boolean && parameter.modelData.choices.length === 0
                                    text: Object.prototype.hasOwnProperty.call(root.parameterDrafts, parameter.settingKey) ? root.parameterDrafts[parameter.settingKey] : parameter.modelData.value
                                    onTextEdited: root.editParameter(parameter.settingKey, text)
                                    onEditingFinished: root.submitParameter(parameter.settingKey)
                                }
                                Label {
                                    visible: !parameter.modelData.boolean && text.length > 0
                                    text: qsTranslate("LibSlicerSettings", parameter.modelData.unit)
                                    font: Typography.caption
                                }
                            }
                            Label {
                                objectName: "fiberMaskParameterError_" + parameter.modelData.key
                                Layout.fillWidth: true
                                color: root.SmoothUI.theme.res.systemFillColorCritical
                                text: parameter.modelData.error || ""
                                visible: text.length > 0
                                wrapMode: Text.Wrap
                            }
                            Label {
                                Layout.fillWidth: true
                                visible: parameter.settingKey === "generate_reinforced_perimeters" && parameter.modelData.value === "0"
                                text: qsTr("When fiber contours are off, related parameters are unavailable.")
                                font: Typography.caption
                                color: root.subtle
                                wrapMode: Text.Wrap
                            }
                        }
                    }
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
            visible: !root.sectionInFooter
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: root.divider }
        Rectangle {
            id: footerBar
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
                        : qsTr("Mask %1 · %2").arg(maskList.selectedIndex + 1).arg(Object.values(root.parameterValues).some(parameter => parameter.overridden) ? qsTr("Local override") : qsTr("Inherited"))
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
