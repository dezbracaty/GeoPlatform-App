import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform

AppPopup {
    id: catalog
    objectName: "tutorialCatalog"
    title: qsTr("Operation Guide")
    preferredWidth: 640
    preferredHeight: 455
    modal: true
    focus: true
    property var scenes: []
    readonly property bool chinese: SettingsHelper.getLocale().startsWith("zh")
    function localized(scene, field) {
        return chinese ? (scene[field + "Zh"] || scene[field]) : scene[field]
    }
    onAboutToShow: scenes = ExternalOpenService.tutorialCatalog()

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12
        Label {
            Layout.fillWidth: true
            text: qsTr("Learn by watching a demonstration")
            font: Typography.subtitle
        }
        Label {
            Layout.fillWidth: true
            text: qsTr("Each lesson opens a separate workspace. Pause or step through at your own pace.")
            color: Theme.res.textFillColorSecondary
            wrapMode: Text.WordWrap
        }
        ListView {
            id: sceneList
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: catalog.scenes
            clip: true
            spacing: 10
            delegate: Rectangle {
                required property var modelData
                width: sceneList.width
                height: row.implicitHeight + 24
                radius: 8
                color: Theme.res.cardBackgroundFillColorSecondary
                border.color: Theme.res.cardStrokeColorDefault
                RowLayout {
                    id: row
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Label {
                            text: catalog.localized(modelData, "category")
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                        }
                        Label {
                            Layout.fillWidth: true
                            text: catalog.localized(modelData, "title")
                            font: Typography.bodyStrong
                            wrapMode: Text.WordWrap
                        }
                        Label {
                            Layout.fillWidth: true
                            text: catalog.localized(modelData, "description")
                            color: Theme.res.textFillColorSecondary
                            wrapMode: Text.WordWrap
                        }
                    }
                    Button {
                        objectName: "tutorial.play." + modelData.id
                        text: qsTr("Play")
                        highlighted: true
                        onClicked: {
                            if (ExternalOpenService.launchTutorialScene(modelData.id))
                                catalog.close()
                        }
                    }
                }
            }
        }
        Label {
            visible: catalog.scenes.length === 0
            text: qsTr("No demonstrations are available.")
        }
    }
}
