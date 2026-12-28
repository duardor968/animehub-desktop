pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub

// How a franchise shows its animes behind its poster, each way at work with covers of the library:
// under the pointer it opens as it does there. The arrows choose the one beside.
FocusScope {
    id: root

    required property AppSettings settings
    required property LibraryModel library

    readonly property int gap: 14
    // A library with none to show yet has them as plain tiles.
    readonly property var works: {
        const some = library.sampleWorks()
        return some.length > 1 ? some : [1, 2, 3, 4].map(place => ({ title: "", posterUrl: "", place }))
    }

    implicitHeight: choices.height
    Accessible.role: Accessible.Grouping
    Accessible.name: "Portadas de las franquicias"

    function choose(index) {
        (choicesRepeater.itemAt(index) as SampleChoice).click()
        choicesRepeater.itemAt(index).forceActiveFocus(InputModality.reason)
    }

    Row {
        id: choices
        width: parent.width
        spacing: root.gap

        Repeater {
            id: choicesRepeater
            model: [{ way: "side", name: "De lado" }, { way: "books", name: "Tomos" }]

            delegate: SampleChoice {
                id: choice

                required property int index
                required property var modelData

                width: Math.floor((root.width - root.gap) / 2)
                ratio: 0.56
                margin: 0
                on: root.settings.franchisePosters === modelData.way
                text: modelData.name
                onClicked: root.settings.franchisePosters = modelData.way
                Keys.onLeftPressed: if (index > 0) root.choose(index - 1)
                Keys.onRightPressed: if (index < 1) root.choose(index + 1)

                Item {
                    id: sample
                    height: Math.round(parent.height - 28)
                    width: Math.round(height / 1.42)
                    x: Math.round((parent.width - width) / 2)
                    y: 14

                    FranchiseStack {
                        id: stack
                        anchors.fill: parent
                        above: over
                        works: root.works.slice(1)
                        way: choice.modelData.way
                        wanted: choice.hovered || hovered
                        loads: true
                        onPressed: choice.click()
                        onOpened: choice.click()
                    }
                    PictureFrame {
                        width: stack.frontWidth
                        height: parent.height
                        radius: 8
                        radii: stack.books ? Qt.vector4d(8, 2, 2, 8) : Qt.vector4d(8, 8, 8, 8)
                        decoded: Qt.size(parent.width, parent.height)
                        piled: true
                        back: stack.pointed >= 0 && !stack.books
                        lit: choice.hovered
                        source: root.works[0]?.posterUrl ?? ""
                    }
                    Item {
                        id: over
                        width: parent.width + stack.gap
                        height: parent.height
                    }
                }
            }
        }
    }
}
