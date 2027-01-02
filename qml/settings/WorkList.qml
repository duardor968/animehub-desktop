pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// The animes something is about to touch, or the files: only to read, so the keyboard scrolls it
// and nothing in it takes the focus.
ListView {
    id: list

    // [{poster, title, detail}]. By number: what changes in one keeps the others and the place.
    property var rows: []
    property bool pictured: true

    function toStart() {
        wheelScroll.cancelAnimation()
        positionViewAtBeginning()
    }

    clip: true
    model: rows.length
    reuseItems: true
    boundsBehavior: Flickable.StopAtBounds
    activeFocusOnTab: contentHeight > height || activeFocus
    Keys.onUpPressed: flick(0, 700)
    Keys.onDownPressed: flick(0, -700)
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }
    WheelScroll { id: wheelScroll }
    Accessible.role: Accessible.List

    delegate: WorkLine {
        required property int index
        readonly property var row: list.rows[index] ?? ({})

        width: list.width - (list.contentHeight > list.height ? 16 : 0)
        pictured: list.pictured
        poster: row.poster ?? ""
        title: row.title ?? ""
        detail: row.detail ?? ""
    }

    FocusRing {
        parent: list
        target: list
        radiusInside: 4
        inset: true
    }
}
