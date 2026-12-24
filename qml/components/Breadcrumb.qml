pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The way down to a page, over its header: links to the places above it, then its own name
// («Catálogo › Título», «Biblioteca › Franquicia › Título»).
RowLayout {
    id: root

    // [{text, go}] from the top place down to the page's parent.
    property var steps: []
    property string current: ""

    readonly property bool hasCurrent: current !== ""
                                       && !(steps.length > 0 && steps[steps.length - 1].text === current
                                            && typeof steps[steps.length - 1].go !== "function")

    spacing: 6
    Accessible.role: Accessible.Grouping
    Accessible.name: "Ruta: " + steps.map(step => step.text)
                                     .concat(hasCurrent ? [current] : []).join(", ")

    component Mark: Glyph {
        glyph: Theme.icon.chevronRight
        size: 9
        color: Tokens.muted
        Layout.alignment: Qt.AlignVCenter
    }
    component Name: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        color: Tokens.muted
        elide: Text.ElideRight
    }

    Repeater {
        model: root.steps

        RowLayout {
            id: step

            required property int index
            required property var modelData

            readonly property bool clickable: typeof modelData.go === "function"
            // A long name gives way, cut at its end, before starving the current title.
            readonly property real cap: root.hasCurrent ? Math.max(120, Math.round(root.width * 0.40)) : root.width

            // Whole pixels: a layout rounds a fraction down and would cut a short name.
            Layout.preferredWidth: Math.min(Math.ceil(implicitWidth), cap)
            Layout.maximumWidth: Layout.preferredWidth
            Layout.minimumWidth: 0
            spacing: 6

            Mark { visible: step.index > 0 }
            LinkText {
                visible: step.clickable
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.maximumWidth: Math.ceil(implicitWidth)
                text: step.modelData.text
                onClicked: step.modelData.go()
            }
            Name {
                visible: !step.clickable
                text: step.modelData.text
            }
        }
    }
    Mark { visible: root.hasCurrent && root.steps.length > 0 }
    Name {
        visible: root.hasCurrent
        text: root.current
    }
    Item {
        visible: !root.hasCurrent
        Layout.fillWidth: true
    }
}
