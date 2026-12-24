pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// One choice of a few in a pill, all on view: a page's «Ver como» at the end of its header, or a
// short choice in a panel. `options` are {text, value}; the page keeps `value`.
SegmentedControl {
    id: root

    property var options: []
    property var value
    property string name: "Ver como"

    signal chosen(var value)

    Accessible.name: name

    Repeater {
        id: choices
        model: root.options

        SegmentButton {
            id: choice

            required property var modelData
            required property int index

            text: modelData.text
            selected: modelData.value === root.value
            onClicked: root.chosen(modelData.value)
            Keys.onRightPressed: choices.itemAt(index + 1)?.forceActiveFocus(Qt.TabFocusReason)
            Keys.onLeftPressed: choices.itemAt(index - 1)?.forceActiveFocus(Qt.BacktabFocusReason)
        }
    }
}
