import QtQuick
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl

ComboBox {
    id: control

    required property string searchPlaceholder
    signal contextMenuRequested()

    Keys.onPressed: function(event) {
        switch (event.key) {
        case Qt.Key_Up:
        case Qt.Key_Down:
        case Qt.Key_Home:
        case Qt.Key_End:
        case Qt.Key_Space:
        case Qt.Key_Return:
        case Qt.Key_Enter:
            searchPopup.open()
            event.accepted = true
            break
        case Qt.Key_Menu:
            control.contextMenuRequested()
            break
        case Qt.Key_F10:
            if (event.modifiers === Qt.ShiftModifier)
                control.contextMenuRequested()
            break
        default:
            if (event.text.length && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))) {
                searchPopup.open()
                search.insert(0, event.text)
                event.accepted = true
            }
            break
        }
    }

    // Keep the selection bound to the caller. Only emit the original model
    // index when the user confirms a row.
    function confirm(sourceIndex) {
        searchPopup.close()
        control.activated(sourceIndex)
    }

    popup: Popup {
        id: searchPopup
        objectName: control.objectName + ".popup"
        parent: control
        y: control.height
        width: Math.max(control.width, 200)
        margins: 8
        padding: 6
        elevation: 4
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

        enter: Transition {
            NumberAnimation {
                property: "opacity"
                from: 0
                to: 1
                duration: Theme.fastAnimationDuration
                easing.type: Theme.animationCurve
            }
        }

        onAboutToShow: {
            search.clear()
            results.currentIndex = Math.max(0, results.matches.indexOf(control.currentIndex))
            if (results.count)
                results.positionViewAtIndex(results.currentIndex, ListView.Contain)
            search.forceActiveFocus(Qt.PopupFocusReason)
        }
        onOpened: search.forceActiveFocus(Qt.PopupFocusReason)

        contentItem: ColumnLayout {
            spacing: 4

            TextField {
                id: search
                objectName: control.objectName + ".search"
                Layout.fillWidth: true
                placeholderText: control.searchPlaceholder
                selectByMouse: true
                onTextChanged: {
                    results.currentIndex = results.matches.length ? 0 : -1
                    results.positionViewAtBeginning()
                }
                trailing: IconButton {
                    objectName: control.objectName + ".clearSearch"
                    visible: search.text.length > 0
                    Accessible.name: qsTr("Clear search")
                    icon.name: FluentIcons.graph_Clear
                    focusPolicy: Qt.NoFocus
                    onClicked: {
                        search.clear()
                        search.forceActiveFocus()
                    }
                }

                Keys.onUpPressed: if (results.currentIndex > 0) results.decrementCurrentIndex()
                Keys.onDownPressed: if (results.currentIndex < results.count - 1) results.incrementCurrentIndex()
                Keys.onReturnPressed: if (results.currentIndex >= 0)
                    control.confirm(results.matches[results.currentIndex])
                Keys.onEnterPressed: if (results.currentIndex >= 0)
                    control.confirm(results.matches[results.currentIndex])
                Keys.onShortcutOverride: event => {
                    if (event.key === Qt.Key_Escape)
                        event.accepted = true
                }
                Keys.onEscapePressed: searchPopup.close()
            }

            ListView {
                id: results
                objectName: control.objectName + ".results"
                readonly property var matches: {
                    const needle = search.text.trim().toLowerCase()
                    const indices = []
                    const options = control.model || []
                    for (let index = 0; index < options.length; ++index) {
                        if (String(options[index][control.textRole]).toLowerCase().includes(needle))
                            indices.push(index)
                    }
                    return indices
                }
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, Theme.controlHeight * 7)
                clip: true
                boundsBehavior: ListView.StopAtBounds
                highlightMoveDuration: 0
                model: matches
                delegate: ListTile {
                    id: row
                    required property int index
                    required property int modelData
                    objectName: control.objectName + ".candidate." + modelData
                    width: ListView.view.width
                    text: control.model[modelData]?.[control.textRole] ?? ""
                    font: control.font
                    highlighted: ListView.isCurrentItem
                    focusPolicy: Qt.NoFocus
                    leading: Rectangle {
                        implicitWidth: 3
                        implicitHeight: 18
                        radius: 1.5
                        color: control.accentColor.defaultBrushFor(control.SmoothUI.dark)
                        opacity: control.currentIndex === row.modelData ? 1 : 0
                    }
                    onClicked: control.confirm(modelData)
                    ToolTip.visible: hovered && implicitWidth > width
                    ToolTip.text: text
                }
                ScrollBar.vertical: ScrollBar {}
            }

            Label {
                objectName: control.objectName + ".noResults"
                Layout.fillWidth: true
                Layout.margins: 6
                visible: results.count === 0
                text: qsTr("No matching results")
                color: control.SmoothUI.theme.res.textFillColorSecondary
            }
        }
    }
}
