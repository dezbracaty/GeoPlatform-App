import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl

ColumnLayout {
    id: root
    SmoothUI.theme: Theme.of(root)
    property string title
    property string labelObjectName
    property string inheritanceObjectName
    property bool overridden: false
    property bool settingEnabled: true
    property bool showInheritedValue: false
    property string inheritedValue: ""
    property string errorText: ""
    property alias editor: editorHost
    default property alias controls: editorHost.data
    signal inheritanceClicked()

    spacing: 2
    Layout.fillWidth: true
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Label {
            objectName: root.labelObjectName
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: root.overridden ? "• " + root.title : root.title
            font: Typography.caption
            color: root.SmoothUI.theme.res.textFillColorSecondary
            wrapMode: Text.Wrap
        }
        Button {
            objectName: root.inheritanceObjectName
            flat: true
            enabled: root.overridden || root.settingEnabled
            text: root.overridden ? qsTr("Restore inheritance") : qsTr("Inherited")
            font.pixelSize: 10
            onClicked: root.inheritanceClicked()
            ToolTip.visible: hovered
            ToolTip.text: root.overridden ? qsTr("Inherited value: %1").arg(root.inheritedValue)
                                          : qsTr("Keep this value as an override")
        }
        RowLayout {
            id: editorHost
            Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
            enabled: root.settingEnabled
            spacing: 4
        }
    }
    Label {
        Layout.fillWidth: true
        visible: root.showInheritedValue
        text: qsTr("Inherited value: %1").arg(root.inheritedValue)
        font: Typography.caption
        color: root.SmoothUI.theme.res.textFillColorTertiary
        wrapMode: Text.Wrap
    }
    Label {
        Layout.fillWidth: true
        visible: root.errorText.length > 0
        text: root.errorText
        color: root.SmoothUI.theme.res.systemFillColorCritical
        font: Typography.caption
        wrapMode: Text.Wrap
    }
}
