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
    // Place in a row whose cards appear one after another; below 0 it is just there.
    property int order: -1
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

    readonly property bool enters: order >= 0 && Tokens.medium > 0
    transform: Translate { id: rise }
    Component.onCompleted: {
        if (!enters)
            return
        opacity = 0
        rise.y = 10
        appear.start()
    }
    SequentialAnimation {
        id: appear
        PauseAnimation { duration: Math.max(0, Math.min(root.order, 6)) * 40 }
        ParallelAnimation {
            NumberAnimation { target: root; property: "opacity"; to: 1; duration: Tokens.medium; easing.type: Easing.OutCubic }
            NumberAnimation { target: rise; property: "y"; to: 0; duration: Tokens.medium; easing.type: Easing.OutCubic }
        }
    }
}
