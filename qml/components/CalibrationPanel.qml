import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QtControls
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform

Item {
    id: root
    property var printHost: null
    property var context: ({})
    property var form: ({mode:3})
    property var fieldDefinitions: ({})
    property var fieldKeys: []
    property string formError: ""
    property string information: ""
    property bool showCompletion: false
    property bool resultWasApplied: false
    property bool resultSubmitted: false
    property bool formContextValid: true
    property bool updatingForm: false
    property bool fiberForm: sampleLabel.length > 0
    property string formTitle: ""
    property string guidance: ""
    property string guideSlug: ""
    property string sampleLabel: ""
    property int fiberSampleCount: 0
    property bool fiberCanSlice: false
    readonly property string language: Qt.uiLanguage
    onLanguageChanged: {
        if (parametersPopup.visible && formContextValid)
            applyForm(CalibrationBridge.formPresentation())
    }

    function applyForm(view) {
        formError=view.error || ""
        if(!view.values)return false
        updatingForm=true
        var fields={},keys=[]
        view.fields.forEach(function(field) {
            const previous=fieldDefinitions[field.key]
            fields[field.key]=JSON.stringify(previous)===JSON.stringify(field)?previous:field
            keys.push(field.key)
        })
        form=view.values
        formTitle = view.title || ""
        guidance = view.guidance || ""
        guideSlug = view.guideSlug || ""
        sampleLabel = view.sampleLabel || ""
        fiberSampleCount = view.fiberSampleCount || 0
        fiberCanSlice = !!view.fiberCanSlice
        if(view.context)context=view.context
        // Keep field rows and unchanged option groups alive across edits and
        // visibility changes. Metadata and values have separate bindings.
        if(JSON.stringify(fields)!==JSON.stringify(fieldDefinitions))fieldDefinitions=fields
        if(JSON.stringify(keys)!==JSON.stringify(fieldKeys))fieldKeys=keys
        updatingForm=false
        return true
    }
    function setValue(key, value, focusOut) {
        var view=CalibrationBridge.updateParameter(key,value,!!focusOut)
        applyForm(view)
        if(focusOut&&view.warnings&&view.warnings.length) {
            information=view.warnings.join("\n");temperatureWarning.open()
        }
    }
    function open(mode, values) {
        context=CalibrationBridge.currentContext()
        formContextValid=applyForm(CalibrationBridge.parameterForm(mode,values||{}))
        showCompletion=false
        parametersPopup.open()
    }
    function begin() {
        // Match Orca's temperature kill-focus handler before validating OK.
        parametersPopup.contentItem.forceActiveFocus()
        if (temperatureWarning.visible) return
        const validation=CalibrationBridge.validateParameterForm()
        formError=validation.error || ""
        if(formError)return
        information=(validation.warnings||[]).join("\n")
        if(information){warningDialog.open();return}
        submit()
    }
    function submit() {
        if(CalibrationBridge.prepare(form)) {
            parametersPopup.close();statusPopup.open()
        } else formError=CalibrationBridge.error
    }
    function edit() {
        if(CalibrationBridge.busy)return
        open(CalibrationBridge.parameters.mode,CalibrationBridge.parameters)
    }
    function record() {
        showCompletion=false;resultSubmitted=false;resultInput.text="";resultY.text="";resultNotes.text=""
        formError="";flowSampleChoice.currentIndex=-1;turnSampleChoice.currentIndex=-1
        applyToProcess.checked=false
        observed.checked=false;enablePA.checked=false;overrideRetraction.checked=false
        resultPopup.open()
    }
    Connections {
        target: CalibrationBridge
        function onParametersRequested(mode) { root.open(mode) }
        function onCompleted(success) {
            if(success)statusPopup.close()
        }
        function onChanged() {
            if(CalibrationBridge.busy&&["preparing","slicing","cancelling"].indexOf(CalibrationBridge.state)>=0)
                statusPopup.open()
        }
        function onResultAccepted(applied,path) { root.resultWasApplied=applied;root.showCompletion=true }
    }
    Connections {
        target: SliceSettingsBridge
        function contextChanged() {
            if(parametersPopup.visible) {
                root.formContextValid=false
                root.formError = ""
            }
        }
        function onSettingsChanged() { contextChanged() }
        function onMachineSelectionChanged() { contextChanged() }
        function onPresetSelectionChanged() { contextChanged() }
    }

    AppPopup {
        id:parametersPopup
        objectName:"calibrationParametersPopup"
        parent:QtControls.Overlay.overlay
        preferredWidth:600
        preferredHeight:Math.min(parent?parent.height-32:680, 680)
        title:root.formTitle
        windowEscapeEnabled:true
        ScrollView {
            anchors.fill:parent;anchors.margins:Theme.space16
            contentWidth:availableWidth
            clip:true
            ColumnLayout {
                width:parent.width
                spacing:Theme.space12
                Label {
                    Layout.fillWidth:true
                    text: {
                        const printer = root.context.printer || SliceSettingsBridge.selectedMachineModelId
                        return [printer, root.context.baseMaterial, root.context.material].filter(Boolean).join(" · ")
                    }
                    font:Typography.caption;color:Theme.res.textFillColorSecondary;wrapMode:Text.Wrap
                }
                Repeater {
                    model:root.fieldKeys
                    ColumnLayout {
                        id:fieldRow
                        required property var modelData
                        readonly property var definition:root.fieldDefinitions[modelData]
                        Layout.fillWidth:true
                        visible:definition.visible
                        enabled:definition.enabled
                        spacing:8
                        RowLayout {
                            Layout.fillWidth:true
                            Label {visible:fieldRow.definition.type!=="boolean";text:fieldRow.definition.label;Layout.fillWidth:true}
                            ComboBox {
                                visible:fieldRow.definition.type==="enum"
                                enabled:!fieldRow.definition.readOnly
                                objectName:"calibrationChoice_"+fieldRow.definition.key
                                Layout.preferredWidth:fieldRow.definition.key==="pa_filament_slot"?320:220
                                model:fieldRow.definition.choices
                                textRole:"label"
                                function formIndex() {
                                    const current=String(root.form[fieldRow.definition.key])
                                    return fieldRow.definition.choices.findIndex(function(c){return c.value===current})
                                }
                                currentIndex:formIndex()
                                onActivated:{
                                    const choice=fieldRow.definition.choices[currentIndex]
                                    if (!choice) return
                                    root.setValue(fieldRow.definition.key,choice.value)
                                    // The shared ComboBox assigns currentIndex on selection.
                                    // Rebind it so reopening/refining reflects the library form.
                                    currentIndex=Qt.binding(function(){return formIndex()})
                                }
                            }
                            TextField {
                                visible:fieldRow.definition.type!=="enum" && fieldRow.definition.type!=="boolean"
                                objectName:"calibrationField_"+fieldRow.definition.key
                                Layout.preferredWidth:220
                                horizontalAlignment:Text.AlignRight
                                readOnly:fieldRow.definition.readOnly
                                placeholderText:fieldRow.definition.nullable?qsTr("Auto"):""
                                text:String(root.form[fieldRow.definition.key]===undefined?"":root.form[fieldRow.definition.key])
                                onTextEdited:root.setValue(fieldRow.definition.key,text)
                                onActiveFocusChanged:{
                                    if(!activeFocus&&parametersPopup.visible&&!root.updatingForm)
                                        root.setValue(fieldRow.definition.key,text,true)
                                }
                            }
                            CheckBox {
                                visible:fieldRow.definition.type==="boolean"
                                enabled:!fieldRow.definition.readOnly
                                objectName:"calibrationCheck_"+fieldRow.definition.key
                                text:fieldRow.definition.label
                                checked:!!root.form[fieldRow.definition.key]
                                onClicked:root.setValue(fieldRow.definition.key,checked)
                            }
                            Label {visible:fieldRow.definition.type!=="enum" && fieldRow.definition.type!=="boolean";text:fieldRow.definition.unit;Layout.preferredWidth:48}
                        }
                    }
                }
                Label {
                    visible:text.length>0;Layout.fillWidth:true;wrapMode:Text.Wrap
                    text:root.guidance
                    font:Typography.caption;color:Theme.res.textFillColorSecondary
                }
                Label {
                    visible:!root.formContextValid || root.formError.length>0;Layout.fillWidth:true
                    text:!root.formContextValid ? qsTr("The print configuration changed. Reload it and review the parameters.") : root.formError;wrapMode:Text.Wrap;color:Theme.res.systemFillColorCritical
                }
            }
        }
        footerData:RowLayout {
            anchors.fill:parent;anchors.leftMargin:16;anchors.rightMargin:16
            Button {visible:root.guideSlug.length>0;flat:true;text:qsTr("Calibration guide");onClicked:Qt.openUrlExternally("https://www.orcaslicer.com/wiki/"+root.guideSlug)}
            Label { visible: root.fiberForm && root.fiberSampleCount > 0; text: root.sampleLabel.length>0 ? root.sampleLabel.arg(root.fiberSampleCount) : "" }
            Item {Layout.fillWidth:true}
            Button {visible:!root.formContextValid;text:qsTr("Reload configuration");onClicked:root.open(root.form.mode)}
            Button {text:qsTr("Cancel");onClicked:parametersPopup.close()}
            Button {objectName:"calibrationPrepareButton";text:qsTr("Prepare and slice");highlighted:true;enabled:!TaskStateNotifier.isBusy&&root.formContextValid&&(!root.fiberForm||root.fiberCanSlice);onClicked:root.begin()}
        }
    }
    ContentDialog {
        id:warningDialog
        title:qsTr("Cornering value information")
        standardButtons:Dialog.Ok
        Label {width:warningDialog.availableWidth;wrapMode:Text.Wrap;text:root.information}
        onAccepted:root.submit()
    }
    ContentDialog {
        id:temperatureWarning
        title:qsTr("Temperature range information")
        standardButtons:Dialog.Ok
        Label {text:root.information}
    }

    AppPopup {
        id:statusPopup
        objectName:"calibrationStatusPopup"
        parent:QtControls.Overlay.overlay
        preferredWidth:560;preferredHeight:Math.min(parent?parent.height-32:400,400)
        title:qsTr("Calibration · Prepare and slice")
        showHeader:false
        closePolicy:Popup.NoAutoClose
        closeOnEscape:false
        onEscapeRequested: { if(CalibrationBridge.busy)CalibrationBridge.cancel();else statusPopup.close() }
        ColumnLayout {
            anchors.fill:parent;spacing:0
            PrintPopoverHeader {
                title:statusPopup.title
                Layout.fillWidth:true;Layout.preferredHeight:PrintWorkspaceStyle.titleBarHeight
                cornerRadius:PrintWorkspaceStyle.menuRadius
                onCloseRequested:{if(CalibrationBridge.busy)CalibrationBridge.cancel();else statusPopup.close()}
            }
            ColumnLayout {
                Layout.fillWidth:true;Layout.fillHeight:true;Layout.margins:20;spacing:16
                Label {Layout.fillWidth:true;text:CalibrationBridge.message;wrapMode:Text.Wrap;font:Typography.bodyStrong}
                ProgressBar {Layout.fillWidth:true;indeterminate:CalibrationBridge.progress<0&&CalibrationBridge.busy;value:Math.max(0,CalibrationBridge.progress);visible:CalibrationBridge.busy}
                ScrollView {
                    Layout.fillWidth:true;Layout.fillHeight:true
                    contentWidth:availableWidth;clip:true
                    ColumnLayout {
                        width:parent.width
                        Label {
                            Layout.fillWidth:true
                            text:CalibrationBridge.error||CalibrationBridge.details||(CalibrationBridge.state==="cancelling"?qsTr("Model trimming or arrangement may need to finish its current step before cancellation."):qsTr("Run the original calibration task one plate at a time and load each preview."))
                            wrapMode:Text.Wrap
                            color:CalibrationBridge.error?Theme.res.systemFillColorCritical:Theme.res.textFillColorSecondary
                            font:Typography.caption
                        }
                        Repeater {
                            model:CalibrationBridge.plates
                            Button {
                                required property var modelData
                                visible:!CalibrationBridge.busy&&modelData.ready
                                text:qsTr("Preview completed %1").arg(modelData.name)
                                onClicked:CalibrationBridge.selectPlate(modelData.index)
                            }
                        }
                    }
                }
            }
        }
        footerData:RowLayout {
            anchors.fill:parent;anchors.leftMargin:16;anchors.rightMargin:16
            Item {Layout.fillWidth:true}
            Button {visible:!CalibrationBridge.busy;text:qsTr("Back to parameters");onClicked:{statusPopup.close();root.edit()}}
            Button {visible:!CalibrationBridge.busy&&CalibrationBridge.configurationValid;text:qsTr("Retry unfinished plates");onClicked:CalibrationBridge.retry()}
            Button {visible:CalibrationBridge.busy;text:CalibrationBridge.state==="cancelling"?qsTr("Cancelling…"):qsTr("Cancel task");enabled:CalibrationBridge.state!=="cancelling";onClicked:CalibrationBridge.cancel()}
            Button {visible:!CalibrationBridge.busy;text:qsTr("Close");onClicked:statusPopup.close()}
        }
    }

    AppPopup {
        id:resultPopup
        objectName:"calibrationResultPopup"
        parent:QtControls.Overlay.overlay
        title:qsTr("%1 · Record results").arg(resultPopup.result.title || "")
        preferredWidth:600
        preferredHeight:Math.min(parent?parent.height-32:560,
            root.showCompletion?330:axes||result.key==="filament_retraction_length"||result.key==="pressure_advance"&&!result.pressureAdvanceEnabled?560:500)
        readonly property var result: {
            const language = Qt.uiLanguage
            return CalibrationBridge.resultContext
        }
        property bool axes:[10,11].indexOf(result.mode)>=0
        property bool flow:result.mode===5
        readonly property bool turn:!!result.appliesToProcess
        property var sample:turn
            ? (turnSampleChoice.currentIndex>=0 ? result.turnSamples[turnSampleChoice.currentIndex]||{} : ({}))
            : (flowSampleChoice.currentIndex>=0 ? CalibrationBridge.flowSamples[flowSampleChoice.currentIndex]||{} : ({}))
        ScrollView {
            anchors.fill:parent;anchors.margins:20;contentWidth:availableWidth;clip:true
            ColumnLayout {
                width:parent.width;spacing:16
                Label {Layout.fillWidth:true;wrapMode:Text.Wrap;text:root.showCompletion?(root.resultWasApplied?(resultPopup.turn?qsTr("The current process configuration was updated. The process preset has yet to be saved."):qsTr("The current material configuration was updated. The material preset has yet to be saved.")):[10,11,12].indexOf(resultPopup.result.mode)>=0?qsTr("Observations saved. Use device settings to apply and save device parameters."):qsTr("Observations saved. Slicing parameters were left unchanged.")):qsTr("After the test print, inspect the sample and enter the results.");font:Typography.bodyStrong}
                ColumnLayout {
                    visible:!root.showCompletion;Layout.fillWidth:true;spacing:12
                    RowLayout {
                        visible:!resultPopup.flow&&!resultPopup.turn
                        Label {text:resultPopup.axes?qsTr("X-axis result"):resultPopup.result.key==="filament_flow_ratio"?qsTr("Final flow ratio"):qsTr("Calibration result");Layout.fillWidth:true}
                        TextField {id:resultInput;objectName:"calibrationResultValue";Layout.preferredWidth:220;placeholderText:qsTr("Enter the value from the printed sample")}
                        Label {text:resultPopup.result.unit||""}
                    }
                    RowLayout {
                        visible:resultPopup.flow
                        Label {text:qsTr("Best sample label");Layout.fillWidth:true}
                        ComboBox {
                            id:flowSampleChoice
                            objectName:"calibrationFlowSampleChoice"
                            Layout.preferredWidth:220
                            model:CalibrationBridge.flowSamples
                            textRole:"label"
                            currentIndex:-1
                        }
                    }
                    RowLayout {
                        visible:resultPopup.turn
                        Label {text:qsTr("Selected test line label");Layout.fillWidth:true}
                        ComboBox {
                            id:turnSampleChoice
                            objectName:"calibrationTurnSampleChoice"
                            Layout.preferredWidth:220
                            model:resultPopup.result.turnSamples || []
                            textRole:"label"
                            currentIndex:-1
                        }
                    }
                    Label {
                        visible:resultPopup.flow;Layout.fillWidth:true;wrapMode:Text.Wrap
                        text:flowSampleChoice.currentIndex<0?qsTr("Select the printed sample with the smoothest top surface and most evenly joined lines."):
                            qsTr("Baseline: %1 → Suggested flow ratio: %2")
                                .arg(Number(resultPopup.sample.baseline).toPrecision(6))
                                .arg(Number(resultPopup.sample.candidate).toPrecision(6))+
                            (resultPopup.sample.error?"\n"+resultPopup.sample.error:"")
                    }
                    RowLayout {
                        visible:resultPopup.axes
                        Label {text:qsTr("Y-axis result");Layout.fillWidth:true}
                        TextField {id:resultY;objectName:"calibrationResultY";Layout.preferredWidth:220;placeholderText:qsTr("Enter the value from the printed sample")}
                    }
                    Label {text:qsTr("Observation notes");font:Typography.caption;color:Theme.res.textFillColorSecondary}
                    TextArea {id:resultNotes;objectName:"calibrationResultNotes";Layout.fillWidth:true;Layout.preferredHeight:76;placeholderText:qsTr("Print quality, selected label or speed range");wrapMode:TextEdit.Wrap}
                    Label {
                        Layout.fillWidth:true;wrapMode:Text.Wrap
                        text:resultPopup.turn?resultPopup.result.guidance:resultPopup.result.appliesToMaterial?qsTr("Apply to: Material slot %1 / %2\nCurrent value: %3")
                                .arg(Number(resultPopup.result.slot) + 1)
                                .arg(resultPopup.result.material)
                                .arg(resultPopup.result.oldValue === "nil"
                                     ? qsTr("Inherited from printer (%1 mm)").arg(resultPopup.result.inheritedRetraction)
                                     : resultPopup.result.oldValue):qsTr("This records your observations only. Device settings and slicing parameters stay unchanged.")
                        font:Typography.caption;color:Theme.res.textFillColorSecondary
                    }
                    CheckBox {id:enablePA;objectName:"calibrationResultEnablePA";visible:resultPopup.result.key==="pressure_advance"&&!resultPopup.result.pressureAdvanceEnabled;text:qsTr("Also enable pressure advance for the current material")}
                    CheckBox {id:overrideRetraction;objectName:"calibrationResultOverrideRetraction";visible:resultPopup.result.key==="filament_retraction_length";text:qsTr("Override the inherited retraction length for the current material")}
                    CheckBox {id:observed;objectName:"calibrationResultObserved";text:qsTr("I completed the test print and inspected the sample")}
                    CheckBox {id:applyToProcess;objectName:"calibrationApplyToProcess";visible:resultPopup.turn;text:qsTr("Also apply to the current process")}
                }
                Label {visible:root.showCompletion;Layout.fillWidth:true;wrapMode:Text.Wrap;text:CalibrationBridge.recordPath;font:Typography.caption;color:Theme.res.textFillColorSecondary}
                Label {visible:!CalibrationBridge.configurationValid&&!root.showCompletion;Layout.fillWidth:true;wrapMode:Text.Wrap;text:qsTr("The configuration changed. Recalibrate before applying the result.");color:Theme.res.systemFillColorCaution}
                Label {visible:root.resultSubmitted&&(CalibrationBridge.error.length>0||root.formError.length>0);Layout.fillWidth:true;wrapMode:Text.Wrap;text:CalibrationBridge.error||root.formError;color:Theme.res.systemFillColorCritical}
            }
        }
        footerData:RowLayout {
            anchors.fill:parent;anchors.leftMargin:16;anchors.rightMargin:16
            Item {Layout.fillWidth:true}
            Button {text:root.showCompletion?qsTr("Done"):qsTr("Skip applying");onClicked:resultPopup.close()}
            Button {
                visible:!root.showCompletion
                objectName:"calibrationAcceptResult"
                text:resultPopup.turn&&applyToProcess.checked?qsTr("Save and apply"):resultPopup.result.appliesToMaterial?qsTr("Apply to current material"):qsTr("Save observations")
                enabled:observed.checked&&CalibrationBridge.configurationValid&&!TaskStateNotifier.isBusy&&(!resultPopup.flow||!!resultPopup.sample.selectable)&&(!resultPopup.turn||!!resultPopup.sample.taskId)
                highlighted:true
                onClicked:{
                    root.resultSubmitted=true
                    const observation={observed:observed.checked,value:resultInput.text,valueY:resultY.text,
                        notes:resultNotes.text,enablePressureAdvance:enablePA.checked,overrideRetraction:overrideRetraction.checked,
                        taskId:resultPopup.sample.taskId,plateIndex:resultPopup.sample.plateIndex,objectIndex:resultPopup.sample.objectIndex}
                    if (resultPopup.turn) observation.applyToProcess=applyToProcess.checked
                    CalibrationBridge.acceptResult(observation)
                }
            }
            Button {
                objectName:"calibrationContinueRefinement"
                visible:root.showCompletion&&CalibrationBridge.canContinueRefinement
                text:qsTr("Continue fine-tuning");highlighted:true
                onClicked:{
                    const view=CalibrationBridge.refinementForm()
                    if(view.error){root.formError=view.error || "";root.resultSubmitted=true;return}
                    if(root.applyForm(view)){root.formContextValid=true;resultPopup.close();root.showCompletion=false;parametersPopup.open()}
                }
            }
            Button {visible:root.showCompletion&&root.resultWasApplied;text:qsTr("Go to parameter settings");onClicked:{resultPopup.close();if(root.printHost)root.printHost.openSliceSettings({})}}
        }
    }
    ContentDialog {
        id:informationDialog
        title:qsTr("Calibration preparation information")
        width:Math.min(600,root.width-32)
        standardButtons:Dialog.Ok
        Label {width:informationDialog.availableWidth;wrapMode:Text.Wrap;text:CalibrationBridge.details}
    }
    function showDetails() { informationDialog.open() }
}
