import QtQuick
import AnimeHub
import AnimeHub.Controls

// What the cards share: the card opens (`clicked`), its picture may do one thing at once (`acted`,
// with Mayús+Intro from the keyboard), and whatever the keyboard reaches scrolls into view.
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

    // The page around it scrolls it fully into view (a row of cards pages by itself).
    function reveal() {
        for (let item = parent; item; item = item.parent) {
            if (item.contentY === undefined || item.contentHeight <= item.height)
                continue
            const top = mapToItem(item.contentItem, 0, 0).y
            const margin = 12
            const above = margin + (item.topMargin ?? 0)
            let target = item.contentY
            if (top - above < item.contentY)
                target = top - above
            else if (top + height + margin > item.contentY + item.height)
                target = top + height + margin - item.height
            item.contentY = Math.max(item.originY - (item.topMargin ?? 0),
                                     Math.min(target, item.originY + item.contentHeight - item.height))
            return
        }
    }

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
    onActiveFocusChanged: if (focusShown) reveal()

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
