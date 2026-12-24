import QtQuick

// One choice of a few, all on view, as the SegmentButtons of a bar. `Accessible.name` says what they
// choose. The arrows go from one to the next; Space or Enter chooses.
Bar {
    id: group

    property bool onArt: false

    function step(by: int): bool {
        const next = shown[shown.findIndex(choice => choice.activeFocus) + by]
        next?.forceActiveFocus(by > 0 ? Qt.TabFocusReason : Qt.BacktabFocusReason)
        return next !== undefined
    }

    Accessible.role: Accessible.Grouping
    Keys.onRightPressed: event => event.accepted = step(1)
    Keys.onLeftPressed: event => event.accepted = step(-1)
}
