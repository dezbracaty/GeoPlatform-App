import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GPlatform

AppPopup {
    id: catalog
    objectName: "tutorialCatalog"
    title: qsTr("Operation Guide")
    preferredWidth: 940
    preferredHeight: 506
    modal: true
    focus: true

    property var scenes: []
    property string selectedCategory: ""
    readonly property bool chinese: SettingsHelper.getLocale().startsWith("zh")
    readonly property var categories: {
        const result = [{ key: "", title: qsTr("All tutorials") }]
        for (const scene of scenes) {
            if (!result.some(category => category.key === scene.category))
                result.push({ key: scene.category, title: localized(scene, "category") })
        }
        return result
    }
    readonly property var filteredScenes: {
        const query = searchField.text.trim().toLowerCase()
        return scenes.filter(scene => {
            if (selectedCategory !== "" && scene.category !== selectedCategory)
                return false
            return !query || ["title", "description", "category"].some(field =>
                String(localized(scene, field)).toLowerCase().includes(query))
        })
    }

    function localized(scene, field) {
        return chinese ? (scene[field + "Zh"] || scene[field]) : scene[field]
    }

    onAboutToShow: {
        scenes = ExternalOpenService.tutorialCatalog()
        selectedCategory = ""
        searchField.clear()
    }

    Item {
        anchors.fill: parent
        anchors.margins: 24

        RowLayout {
            id: heading
            objectName: "tutorial.heading"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 46
            spacing: 12

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    text: qsTr("Learn by watching a demonstration")
                    font: Typography.subtitle
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Each lesson opens a separate workspace. Pause or step through at your own pace.")
                    color: Theme.res.textFillColorSecondary
                    elide: Text.ElideRight
                    font: Typography.caption
                }
            }
            TextField {
                id: searchField
                objectName: "tutorial.search"
                Layout.preferredWidth: 220
                Layout.preferredHeight: 34
                placeholderText: qsTr("Search tutorials")
                selectByMouse: true
            }
            IconButton {
                objectName: "tutorial.search.clear"
                Layout.preferredWidth: 34
                Layout.preferredHeight: 34
                icon.name: FluentIcons.graph_ChromeClose
                Accessible.name: qsTr("Clear search")
                enabled: searchField.text.length > 0
                onClicked: searchField.clear()
            }
        }

        Item {
            id: categoryBar
            objectName: "tutorial.categories"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: heading.bottom
            anchors.topMargin: 16
            height: 42

            Row {
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                Repeater {
                    model: catalog.categories
                    delegate: StandardButton {
                        id: tab
                        required property var modelData
                        readonly property bool selected: catalog.selectedCategory === modelData.key
                        objectName: "tutorial.category." + (modelData.key || "all")
                        width: 132
                        height: 38
                        flat: true
                        text: modelData.title
                        onClicked: catalog.selectedCategory = modelData.key

                        contentItem: Item {
                            Label {
                                anchors.fill: parent
                                anchors.bottomMargin: 3
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                text: tab.text
                                font: Typography.bodyStrong
                                color: tab.selected ? Theme.accentColor.defaultBrushFor() : Theme.res.textFillColorPrimary
                            }
                            Rectangle {
                                anchors.horizontalCenter: parent.horizontalCenter
                                anchors.bottom: parent.bottom
                                width: 28
                                height: 3
                                radius: 1.5
                                color: Theme.accentColor.defaultBrushFor()
                                opacity: tab.selected ? 1 : 0
                            }
                        }
                    }
                }
            }
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.res.dividerStrokeColorDefault
            }
        }

        GridView {
            id: sceneList
            objectName: "tutorial.scenes"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: categoryBar.bottom
            anchors.topMargin: 18
            anchors.bottom: parent.bottom
            readonly property int columns: Math.max(1, Math.min(3, Math.floor(width / 245)))
            cellWidth: Math.floor(width / columns)
            cellHeight: 282
            model: catalog.filteredScenes
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            delegate: Rectangle {
                id: card
                required property var modelData
                objectName: "tutorial.card." + modelData.id
                width: sceneList.cellWidth - 12
                height: sceneList.cellHeight - 12
                radius: 8
                color: Theme.res.cardBackgroundFillColorSecondary
                border.color: Theme.res.cardStrokeColorDefault

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8
                    Item {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 132
                        clip: true
                        Image {
                            anchors.fill: parent
                            source: card.modelData.cover
                                    ? "qrc:/qt/qml/GPlatform/resources/tutorials/" + card.modelData.cover : ""
                            fillMode: Image.PreserveAspectCrop
                            smooth: true
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        text: catalog.localized(card.modelData, "category")
                        color: Theme.res.textFillColorSecondary
                        font: Typography.caption
                    }
                    Label {
                        Layout.fillWidth: true
                        text: catalog.localized(card.modelData, "title")
                        font: Typography.bodyStrong
                        elide: Text.ElideRight
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        text: catalog.localized(card.modelData, "description")
                        color: Theme.res.textFillColorSecondary
                        wrapMode: Text.WordWrap
                        font: Typography.caption
                    }
                    StandardButton {
                        objectName: "tutorial.play." + card.modelData.id
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        text: qsTr("Play")
                        icon.name: FluentIcons.graph_Play
                        highlighted: true
                        onClicked: {
                            if (ExternalOpenService.launchTutorialScene(card.modelData.id))
                                catalog.close()
                        }
                    }
                }
            }
        }

        Label {
            anchors.centerIn: sceneList
            visible: catalog.filteredScenes.length === 0
            text: catalog.scenes.length === 0
                  ? qsTr("No demonstrations are available.") : qsTr("No tutorials match your search.")
            color: Theme.res.textFillColorSecondary
        }
    }
}
