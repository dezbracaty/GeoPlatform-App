import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform
import Render 1.0

ScrollablePage {

    title: qsTr("Settings")
    columnSpacing: 24
    Component.onCompleted: NotificationManager.refreshDesktopStatus()

    GroupBox {
        title: qsTr("Rendering")
        Layout.fillWidth: true
        RefreshRateController {
            id: renderSettings
        }
        VtkAntialiasingController {
            id: vtkAntialiasing
        }
        ColumnLayout {
            anchors.fill: parent
            Switch {
                objectName: "settings.vtkAntialiasing"
                text: qsTr("Anti-aliasing")
                checked: vtkAntialiasing.antialiasing
                onClicked: vtkAntialiasing.antialiasing = checked
            }
            Label {
                text: qsTr("Smooths edges in the Prepare and Preview viewports. The sample count applies to MSAA.")
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
            }
            GridLayout {
                columns: 2
                Label {
                    text: qsTr("Anti-aliasing type")
                }
                ComboBox {
                    objectName: "settings.vtkAntialiasingType"
                    Accessible.name: qsTr("Anti-aliasing type")
                    enabled: vtkAntialiasing.antialiasing
                    model: ["FXAA", "MSAA"]
                    currentIndex: vtkAntialiasing.antialiasingType === VtkAntialiasingController.MSAA ? 1 : 0
                    onActivated: function(index) {
                        vtkAntialiasing.antialiasingType = index === 1
                                ? VtkAntialiasingController.MSAA : VtkAntialiasingController.FXAA
                    }
                }
                Label {
                    text: qsTr("MSAA sample count")
                }
                ComboBox {
                    objectName: "settings.vtkAntialiasingSamples"
                    Accessible.name: qsTr("MSAA sample count")
                    enabled: vtkAntialiasing.antialiasing && vtkAntialiasing.antialiasingType === VtkAntialiasingController.MSAA
                    readonly property var sampleCounts: [2, 4, 8]
                    model: sampleCounts.map(count => count + "×")
                    currentIndex: sampleCounts.indexOf(vtkAntialiasing.antialiasingSamples)
                    onActivated: function(index) { vtkAntialiasing.antialiasingSamples = sampleCounts[index] }
                }
            }
            Label {
                text: qsTr("Last rendered mode — Prepare: %1 · Preview: %2")
                      .arg(vtkAntialiasing.prepareAntialiasing).arg(vtkAntialiasing.previewAntialiasing)
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
            }
            ColumnLayout {
                visible: SettingsHelper.displaySyncCompatibilityAvailable
                Layout.fillWidth: true
                Switch {
                    objectName: "settings.displaySyncCompatibility"
                    text: qsTr("Display sync compatibility")
                    checked: SettingsHelper.displaySyncCompatibility
                    onToggled: SettingsHelper.displaySyncCompatibility = checked
                }
                Label {
                    text: qsTr("Enable to restore native vertical sync. Takes effect after restarting the application.")
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                }
            }
            Switch {
                objectName: "settings.backgroundRendering"
                visible: Qt.platform.os !== "windows"
                text: qsTr("Keep rendering when the app loses focus")
                enabled: !renderSettings.backgroundRenderingOverridden
                checked: renderSettings.backgroundRendering
                onClicked: renderSettings.backgroundRendering = checked
            }
        }
    }

    GroupBox {
        title: qsTr("Desktop notifications")
        Layout.fillWidth: true
        ColumnLayout {
            anchors.fill: parent
            Switch {
                objectName: "settings.desktopNotifications"
                text: qsTr("Background desktop notifications")
                checked: NotificationManager.desktopNotificationsEnabled
                onClicked: NotificationManager.desktopNotificationsEnabled = checked
            }
            Label {
                text: qsTr("Notify when slicing finishes or fails while the app is minimized or in the background. Visibility depends on system notification settings.")
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
            }
            Label {
                text: NotificationManager.desktopAvailable
                      ? qsTr("System tray notifications are supported") : qsTr("Desktop notifications are currently unavailable")
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                opacity: 0.7
            }
        }
    }


    Dialog {
        id: dialog_restart
        x: Math.ceil((parent.width - width) / 2)
        y: Math.ceil((parent.height - height) / 2)
        parent: Overlay.overlay
        modal: true
        width: 300
        title: qsTr("Friendly Reminder")
        standardButtons: Dialog.Yes | Dialog.No
        onAccepted: {
            ApplicationHelper.restart()
        }
        Column {
            spacing: 20
            anchors.fill: parent
            Label {
                width: parent.width
                wrapMode: Label.WrapAnywhere
                text: qsTr("This action requires a restart of the program to take effect, is it restarted?")
            }
        }
    }

    GroupBox{
        title: qsTr("Theme mode")
        Layout.fillWidth: true
        ColumnLayout {
            anchors.fill: parent
            RadioButton {
                checked: Theme.darkMode === SmoothUI.System
                text: qsTr("system")
                onClicked: {
                    Theme.darkMode = SmoothUI.System
                }
            }
            RadioButton {
                checked: Theme.darkMode === SmoothUI.Light
                text: qsTr("light")
                onClicked: {
                    Theme.darkMode = SmoothUI.Light
                }
            }
            RadioButton {
                checked: Theme.darkMode === SmoothUI.Dark
                text: qsTr("dark")
                onClicked: {
                    Theme.darkMode = SmoothUI.Dark
                }
            }
        }
    }

    GroupBox{
        title: qsTr("Navigation Pane Display Mode")
        Layout.fillWidth: true
        ColumnLayout {
            anchors.fill: parent
            RadioButton {
                checked: Global.displayMode === NavigationViewType.Top
                text: qsTr("top")
                onClicked: {
                    Global.displayMode = NavigationViewType.Top
                }
            }
            RadioButton {
                checked: Global.displayMode === NavigationViewType.Open
                text: qsTr("open")
                onClicked: {
                    Global.displayMode = NavigationViewType.Open
                }
            }
            RadioButton {
                checked: Global.displayMode === NavigationViewType.Compact
                text: qsTr("compact")
                onClicked: {
                    Global.displayMode = NavigationViewType.Compact
                }
            }
            RadioButton {
                checked: Global.displayMode === NavigationViewType.Minimal
                text: qsTr("minimal")
                onClicked: {
                    Global.displayMode = NavigationViewType.Minimal
                }
            }
            RadioButton {
                checked: Global.displayMode === NavigationViewType.Auto
                text: qsTr("auto")
                onClicked: {
                    Global.displayMode = NavigationViewType.Auto
                }
            }
        }
    }

    ListModel{
        id: accentColors
        ListElement{
            name: "Yellow"
            color: function(){return Colors.yellow}
        }
        ListElement{
            name: "Orange"
            color: function(){return Colors.orange}
        }
        ListElement{
            name: "Red"
            color: function(){return Colors.red}
        }
        ListElement{
            name: "Magenta"
            color: function(){return Colors.magenta}
        }
        ListElement{
            name: "Purple"
            color: function(){return Colors.purple}
        }
        ListElement{
            name: "Blue"
            color: function(){return Colors.blue}
        }
        ListElement{
            name: "Teal"
            color: function(){return Colors.teal}
        }
        ListElement{
            name: "Green"
            color: function(){return Colors.green}
        }
    }

    GroupBox{
        title: qsTr("Primary Color")
        Layout.fillWidth: true
        ColumnLayout {
            anchors.fill: parent
            Flow {
                Layout.fillWidth: true
                spacing: 10
                Repeater{
                    model: accentColors
                    delegate: Rectangle{
                        required property var model
                        implicitWidth: 48
                        implicitHeight: 48
                        radius: Theme.controlRadius
                        border.color: model.color().darkest()
                        border.width: 1
                        color: mouse_item_accent_color.containsMouse? model.color().lightest() : model.color().normal
                        Icon{
                            source: FluentIcons.graph_CheckMark
                            width: 24
                            height: 24
                            anchors.centerIn: parent
                            color: Colors.basedOnLuminance(parent.color)
                            visible: model.color() === Theme.primaryColor
                        }
                        MouseArea{
                            id: mouse_item_accent_color
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: {
                                Theme.primaryColor = model.color()
                            }
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.space12

                Switch {
                    objectName: "settings.accentGradientEnabled"
                    text: qsTr("Primary color gradient")
                    checked: SettingsHelper.accentGradientEnabled
                    onToggled: SettingsHelper.accentGradientEnabled = checked
                }
                Button {
                    Layout.preferredWidth: Math.max(112, implicitWidth)
                    Layout.preferredHeight: Theme.actionHeight
                    text: qsTr("Button preview")
                    font: Typography.bodyStrong
                    highlighted: true
                    hoverEnabled: false
                    focusPolicy: Qt.NoFocus
                    Accessible.role: Accessible.StaticText
                    // Keep the normal button appearance without a pointer target.
                    containmentMask: Item {}
                }
            }
        }
    }

    GroupBox{
        title: qsTr("Locale")
        Layout.fillWidth: true
        Flow {
            spacing: 10
            anchors.fill: parent
            RadioButton{
                text: "English"
                checked: AppInfo.locale === "en_US"
                onClicked: {
                    AppInfo.locale = "en_US"
                    SettingsHelper.saveLocale("en_US")
                    dialog_restart.open()
                }
            }
            RadioButton{
                text: "中文"
                checked: AppInfo.locale === "zh_CN"
                onClicked: {
                    AppInfo.locale = "zh_CN"
                    SettingsHelper.saveLocale("zh_CN")
                    dialog_restart.open()
                }
            }
        }
    }
    
    GroupBox{
        title: qsTr("Startup")
        Layout.fillWidth: true
        ColumnLayout {
            anchors.fill: parent
            Switch {
                id: rememberLastPageSwitch
                text: qsTr("Remember last opened page")
                checked: SettingsHelper.getRememberLastPage()
                onCheckedChanged: {
                    SettingsHelper.saveRememberLastPage(checked)
                }
            }
            Label {
                text: qsTr("When enabled, the application will open to the last viewed page on startup")
                font.pixelSize: Theme.captionFontSize
                opacity: 0.6
                wrapMode: Label.WrapAnywhere
                Layout.fillWidth: true
                visible: rememberLastPageSwitch.checked
            }
        }
    }
}
