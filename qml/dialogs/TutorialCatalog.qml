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
    title: qsTr("User Guide")
    preferredWidth: 1112
    preferredHeight: 688
    modal: true
    focus: true

    property var scenes: []
    property string selectedPageId: "interface"
    property bool wasOpened: false

    readonly property bool chinese: SettingsHelper.getLocale().startsWith("zh")
    readonly property bool canPlay: StartupState.ready && ExternalOpenService.tutorialAvailable()
    readonly property color accent: Theme.accentColor.defaultBrushFor()
    readonly property var interfaceTopic: ({
        id: "interface",
        title: qsTr("Interface overview"),
        description: qsTr("Find common tools and print settings by area."),
        cover: "covers/interface.jpg",
        coverCaption: qsTr("Prepare workspace"),
        sections: [
            { heading: qsTr("3D View"),
              text: qsTr("Place models in Prepare, inspect toolpaths in Preview, and check their appearance in Realistic View.") },
            { heading: qsTr("Left Toolbar"),
              text: qsTr("Add a model, or select one to use tools such as Move and Rotate.") },
            { heading: qsTr("Slicing Settings and Plate Status"),
              text: qsTr("Check the printer, material and process preset, and see whether the current build plate is ready.") }
        ]
    })
    readonly property var navigation: [
        { id: "interface", title: interfaceTopic.title, icon: FluentIcons.graph_Document },
        { id: "catalog", title: qsTr("Tutorial catalog"), icon: FluentIcons.graph_Page }
    ]
    readonly property var topics: [
        { id: "all", title: qsTr("All topics") },
        { id: "models", title: qsTr("Model") },
        { id: "slicing", title: qsTr("Slice") },
        { id: "quality", title: qsTr("Support") },
        { id: "fiber", title: qsTr("Continuous fiber") }
    ]
    readonly property string selectedTopicId: topics[topicFilter.currentIndex]?.id || "all"
    readonly property int difficultyIndex: Math.max(0, difficultyFilter.currentIndex)
    readonly property var difficulties: [qsTr("All difficulties"), qsTr("Beginner"),
                                         qsTr("Intermediate"), qsTr("Advanced")]
    readonly property var difficultyIds: ["", "beginner", "intermediate", "advanced"]
    readonly property var filteredScenes: scenes.filter(scene => {
        if (selectedTopicId !== "all" && scene.topic !== selectedTopicId)
            return false
        if (difficultyIndex !== 0 && scene.difficulty !== difficultyIds[difficultyIndex])
            return false
        const query = searchField.text.trim().toLowerCase()
        const searchable = [scene.title, scene.titleZh, scene.description, scene.descriptionZh]
            .concat(scene.keywords || []).join(" ").toLowerCase()
        return searchable.includes(query)
    })

    function localized(data, field) {
        return chinese ? (data[field + "Zh"] || data[field]) : data[field]
    }

    onSelectedPageIdChanged: {
        detailsScroll.contentY = 0
        tutorialList.positionViewAtBeginning()
    }
    onFilteredScenesChanged: tutorialList.positionViewAtBeginning()
    onAboutToShow: {
        scenes = ExternalOpenService.tutorialCatalog()
        selectedPageId = interfaceTopic.id
        topicFilter.currentIndex = 0
        difficultyFilter.currentIndex = 0
        searchField.clear()
        detailsScroll.contentY = 0
        wasOpened = false
    }
    onOpened: wasOpened = true
    onClosed: {
        if (wasOpened && parent && parent.Window.window && parent.Window.window.visible)
            SettingsHelper.markPrintGuideHandled()
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.preferredWidth: Math.max(132, Math.round(catalog.width * 0.19))
            Layout.fillHeight: true
            color: Theme.res.cardBackgroundFillColorSecondary

            Flickable {
                id: topicRail
                objectName: "tutorial.scenes"
                anchors.fill: parent
                anchors.topMargin: 24
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.bottomMargin: 12
                contentWidth: width
                contentHeight: topicItems.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                ColumnLayout {
                    id: topicItems
                    width: topicRail.width
                    spacing: Theme.space4

                    Repeater {
                        model: catalog.navigation
                        delegate: ColumnLayout {
                            id: topicEntry
                            required property int index
                            required property var modelData
                            readonly property bool interfaceEntry: modelData.id === catalog.interfaceTopic.id
                            Layout.fillWidth: true
                            spacing: Theme.space4

                            StandardButton {
                                id: topicRow
                                readonly property bool selected: catalog.selectedPageId === topicEntry.modelData.id
                                objectName: topicEntry.interfaceEntry ? "tutorial.interface"
                                                                    : "tutorial.catalog"
                                Layout.fillWidth: true
                                Layout.preferredHeight: 44
                                flat: true
                                text: catalog.localized(topicEntry.modelData, "title")
                                Accessible.selected: selected
                                onClicked: catalog.selectedPageId = topicEntry.modelData.id

                                contentItem: RowLayout {
                                    spacing: Theme.space8

                                    Icon {
                                        Layout.preferredWidth: 16
                                        Layout.preferredHeight: 16
                                        source: topicEntry.modelData.icon
                                        color: topicRow.selected ? catalog.accent : Theme.res.textFillColorPrimary
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: topicRow.text
                                        font: topicRow.selected ? Typography.bodyStrong : Typography.body
                                        color: topicRow.selected ? catalog.accent : Theme.res.textFillColorPrimary
                                        elide: Text.ElideRight
                                    }

                                    Icon {
                                        Layout.preferredWidth: 12
                                        Layout.preferredHeight: 12
                                        source: FluentIcons.graph_ChevronRightSmall
                                        color: Theme.res.textFillColorSecondary
                                    }
                                }

                                background: FocusItem {
                                    target: topicRow
                                    radius: Theme.controlRadius

                                    Rectangle {
                                        anchors.fill: parent
                                        radius: Theme.controlRadius
                                        color: topicRow.selected ? Qt.alpha(catalog.accent, Theme.dark ? 0.22 : 0.12)
                                               : topicRow.hovered ? Theme.res.subtleFillColorSecondary
                                                                  : "transparent"
                                    }

                                    Rectangle {
                                        anchors.left: parent.left
                                        anchors.top: parent.top
                                        anchors.bottom: parent.bottom
                                        anchors.margins: 1
                                        width: 2
                                        radius: 1
                                        color: catalog.accent
                                        visible: topicRow.selected
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: Theme.res.dividerStrokeColorDefault
        }

        Flickable {
            id: detailsScroll
            visible: catalog.selectedPageId === catalog.interfaceTopic.id
            objectName: "tutorial.instructions"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.fillHeight: true
            contentWidth: width
            contentHeight: topicContent.implicitHeight + 48
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: ScrollBar {}

            ColumnLayout {
                id: topicContent
                x: 24
                y: 24
                width: Math.max(0, detailsScroll.width - 48)
                spacing: Theme.space16

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space4

                    Label {
                        Layout.fillWidth: true
                        text: catalog.localized(catalog.interfaceTopic, "title")
                        font: Typography.title
                        wrapMode: Text.Wrap
                    }

                    Label {
                        Layout.fillWidth: true
                        text: catalog.localized(catalog.interfaceTopic, "description")
                        color: Theme.res.textFillColorSecondary
                        wrapMode: Text.Wrap
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: Theme.res.dividerStrokeColorDefault
                }

                GridLayout {
                    id: contentGrid
                    Layout.fillWidth: true
                    columns: topicContent.width >= 576 ? 2 : 1
                    columnSpacing: Theme.space24
                    rowSpacing: Theme.space16

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.preferredWidth: contentGrid.columns === 2 ? (topicContent.width - contentGrid.columnSpacing) * 0.48 : topicContent.width
                        Layout.alignment: Qt.AlignTop
                        spacing: Theme.space16

                        Repeater {
                            model: catalog.interfaceTopic.sections
                            delegate: ColumnLayout {
                                id: step
                                required property int index
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: Theme.space12

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 1
                                    visible: step.index > 0
                                    color: Theme.res.dividerStrokeColorDefault
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Theme.space12

                                    Rectangle {
                                        Layout.preferredWidth: 22
                                        Layout.preferredHeight: 22
                                        Layout.alignment: Qt.AlignTop
                                        radius: 11
                                        color: Qt.alpha(catalog.accent, Theme.dark ? 0.22 : 0.12)

                                        Label {
                                            anchors.centerIn: parent
                                            text: step.index + 1
                                            font: Typography.caption
                                            color: catalog.accent
                                        }
                                    }

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: Theme.space4

                                        Label {
                                            Layout.fillWidth: true
                                            text: catalog.localized(step.modelData, "heading")
                                            font: Typography.subtitle
                                            wrapMode: Text.Wrap
                                        }

                                        Label {
                                            Layout.fillWidth: true
                                            text: catalog.localized(step.modelData, "text")
                                            color: Theme.res.textFillColorSecondary
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                }
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.preferredWidth: contentGrid.columns === 2 ? (topicContent.width - contentGrid.columnSpacing) * 0.52 : topicContent.width
                        Layout.alignment: Qt.AlignTop
                        spacing: Theme.space8

                        Rectangle {
                            id: previewFrame
                            Layout.fillWidth: true
                            Layout.preferredHeight: width / 1.57
                            radius: Theme.controlRadius
                            color: Theme.res.cardBackgroundFillColorSecondary
                            border.color: Theme.res.cardStrokeColorDefault

                            Image {
                                anchors.fill: parent
                                anchors.margins: 1
                                source: "qrc:/qt/qml/GPlatform/resources/tutorials/" + catalog.interfaceTopic.cover
                                fillMode: Image.PreserveAspectFit
                                smooth: true
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: catalog.localized(catalog.interfaceTopic, "coverCaption")
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            wrapMode: Text.Wrap
                        }


                    }
                }
            }
        }

        ColumnLayout {
            visible: catalog.selectedPageId !== catalog.interfaceTopic.id
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumWidth: 0
            Layout.margins: 24
            spacing: Theme.space12

            RowLayout {
                Layout.fillWidth: true
                TextBox {
                    id: searchField
                    objectName: "tutorial.search"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Search tutorials or features")
                    leading: Icon {
                        width: 16
                        height: 16
                        source: FluentIcons.graph_Search
                        color: Theme.res.textFillColorSecondary
                    }
                }
                StandardButton {
                    objectName: "tutorial.search.clear"
                    text: qsTr("Clear")
                    enabled: searchField.text.length > 0
                    onClicked: searchField.clear()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.space12

                SegmentedControl {
                    id: topicFilter
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.maximumWidth: contentWidth
                    Layout.preferredHeight: 32
                    currentIndex: 0

                    Repeater {
                        model: catalog.topics
                        SegmentedButton {
                            required property var modelData
                            objectName: "tutorial.topic." + modelData.id
                            width: Math.max(76, implicitContentWidth + leftPadding + rightPadding)
                            height: 32
                            text: modelData.title
                        }
                    }
                }

                Item { Layout.fillWidth: true }

                ComboBox {
                    id: difficultyFilter
                    objectName: "tutorial.difficulty"
                    Layout.preferredWidth: 144
                    Layout.preferredHeight: 32
                    model: catalog.difficulties
                    currentIndex: 0
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Label {
                    anchors.centerIn: parent
                    visible: tutorialList.count === 0
                    text: qsTr("No tutorials found")
                    color: Theme.res.textFillColorSecondary
                }

                ListView {
                    id: tutorialList
                    objectName: "tutorial.results"
                    anchors.fill: parent
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    model: catalog.filteredScenes
                    ScrollBar.vertical: ScrollBar {}

                    delegate: Item {
                        id: tutorialRow
                        required property var modelData
                        width: tutorialList.width - 12
                        height: 88

                        RowLayout {
                            anchors.fill: parent
                            anchors.topMargin: 6
                            anchors.bottomMargin: 7
                            spacing: Theme.space12

                            Rectangle {
                                Layout.preferredWidth: 152
                                Layout.fillHeight: true
                                radius: Theme.controlRadius
                                color: Theme.res.cardBackgroundFillColorSecondary
                                Image {
                                    anchors.fill: parent
                                    anchors.margins: 1
                                    source: tutorialRow.modelData.cover
                                            ? "qrc:/qt/qml/GPlatform/resources/tutorials/" + tutorialRow.modelData.cover : ""
                                    fillMode: Image.PreserveAspectFit
                                }
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: Theme.space4
                                Label {
                                    Layout.fillWidth: true
                                    text: catalog.localized(tutorialRow.modelData, "title")
                                    font: Typography.subtitle
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: catalog.localized(tutorialRow.modelData, "description")
                                    color: Theme.res.textFillColorSecondary
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 2
                                    elide: Text.ElideRight
                                }
                            }

                            Label {
                                text: catalog.difficulties[catalog.difficultyIds.indexOf(tutorialRow.modelData.difficulty)] || ""
                                color: Theme.res.textFillColorSecondary
                            }

                            StandardButton {
                                objectName: "tutorial.play." + tutorialRow.modelData.id
                                text: tutorialRow.modelData.file ? qsTr("Play demonstration") : qsTr("Not recorded")
                                icon.name: FluentIcons.graph_Play
                                flat: true
                                enabled: !!tutorialRow.modelData.file && catalog.canPlay
                                         && !ExternalOpenService.tutorialPlaybackInProgress
                                onClicked: ExternalOpenService.launchTutorialScene(tutorialRow.modelData.id)
                            }
                        }

                        Rectangle {
                            anchors.bottom: parent.bottom
                            width: parent.width
                            height: 1
                            color: Theme.res.dividerStrokeColorDefault
                        }
                    }
                }
            }
        }
    }
}
