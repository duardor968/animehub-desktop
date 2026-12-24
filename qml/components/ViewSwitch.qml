pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// One choice of a few, all on view: a page's «Ver como» at the end of its header, or a
// short choice in a panel. `options` are {text, value}; the page keeps `value`.
SegmentedControl {
    id: root

    property var options: []
    property var value
    property string name: "Ver como"

    signal chosen(var value)

    Accessible.name: name

    Repeater {
        model: root.options

        SegmentButton {
            required property var modelData

            text: modelData.text
            selected: modelData.value === root.value
            onClicked: root.chosen(modelData.value)
        }
    }
}
