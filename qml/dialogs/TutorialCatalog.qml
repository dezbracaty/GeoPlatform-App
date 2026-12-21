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
    property string selectedTopicId: ""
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
    readonly property var topics: scenes.concat([interfaceTopic])
    readonly property var currentTopic: topics.find(topic => topic.id === selectedTopicId) || interfaceTopic

    function localized(data, field) {
        return chinese ? (data[field + "Zh"] || data[field]) : data[field]
    }

    onSelectedTopicIdChanged: detailsScroll.contentY = 0
    onAboutToShow: {
        scenes = ExternalOpenService.tutorialCatalog()
        const preferredTopic = scenes.find(topic => topic.id === "process-settings")
        selectedTopicId = preferredTopic ? preferredTopic.id : (scenes.length ? scenes[0].id : interfaceTopic.id)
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
            Layout.preferredWidth: Math.max(132, Math.round(catalog.width * 0.22))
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
                        model: catalog.topics
                        delegate: ColumnLayout {
                            id: topicEntry
                            required property int index
                            required property var modelData
                            readonly property bool interfaceEntry: modelData.id === catalog.interfaceTopic.id
                            Layout.fillWidth: true
                            spacing: Theme.space4

                            Label {
                                Layout.fillWidth: true
                                Layout.leftMargin: Theme.space12
                                Layout.topMargin: topicEntry.index > 0 ? Theme.space12 : 0
                                Layout.bottomMargin: Theme.space4
                                visible: topicEntry.index === 0 || topicEntry.interfaceEntry
                                text: topicEntry.interfaceEntry ? qsTr("Illustrated guides") : qsTr("Guided demonstrations")
                                font: Typography.caption
                                color: Theme.res.textFillColorSecondary
                            }

                            StandardButton {
                                id: topicRow
                                readonly property bool selected: catalog.currentTopic.id === topicEntry.modelData.id
                                objectName: topicEntry.interfaceEntry ? "tutorial.interface"
                                                                    : "tutorial.topic." + topicEntry.modelData.id
                                Layout.fillWidth: true
                                Layout.preferredHeight: 44
                                flat: true
                                text: catalog.localized(topicEntry.modelData, "title")
                                Accessible.selected: selected
                                onClicked: catalog.selectedTopicId = topicEntry.modelData.id

                                contentItem: RowLayout {
                                    spacing: Theme.space8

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
                        text: catalog.localized(catalog.currentTopic, "title")
                        font: Typography.title
                        wrapMode: Text.Wrap
                    }

                    Label {
                        Layout.fillWidth: true
                        text: catalog.localized(catalog.currentTopic, "description")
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
                            model: catalog.currentTopic.sections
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
                                source: "qrc:/qt/qml/GPlatform/resources/tutorials/" + catalog.currentTopic.cover
                                fillMode: Image.PreserveAspectFit
                                smooth: true
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: catalog.localized(catalog.currentTopic, "coverCaption")
                            color: Theme.res.textFillColorSecondary
                            font: Typography.caption
                            wrapMode: Text.Wrap
                        }

                        StandardButton {
                            objectName: "tutorial.detail.play"
                            visible: !!catalog.currentTopic.file
                            text: qsTr("Play demonstration")
                            icon.name: FluentIcons.graph_Play
                            highlighted: true
                            enabled: catalog.canPlay && !ExternalOpenService.tutorialPlaybackInProgress
                            onClicked: ExternalOpenService.launchTutorialScene(catalog.currentTopic.id)
                        }
                    }
                }
            }
        }
    }
}
