import QtQuick
import AnimeHub
import AnimeHub.Controls

// What the cards share: the card opens (`clicked`), its picture may do one thing at once (`acted`,
// with Mayús+Intro from the keyboard).
AbstractButton {
    id: root

    property string caption
    // A kind of PlayDisc, or nothing.
    property string quickAction
    property bool fresh: false
    readonly property bool focusShown: activeFocus && InputModality.keyboard

    signal acted()

    function open(event) {
        event.accepted = true
        if ((event.modifiers & Qt.ShiftModifier) && root.quickAction !== "")
            root.acted()
        else
            root.click()
    }

    focusPolicy: Qt.StrongFocus
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    Accessible.name: [text, caption, fresh ? "nuevo" : ""].filter(part => part !== "").join(", ")
    Accessible.onPressAction: click()
    Keys.onReturnPressed: event => open(event)
    Keys.onEnterPressed: event => open(event)
}
