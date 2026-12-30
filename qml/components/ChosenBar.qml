import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// What can be done with all that is chosen in a page, floating over its foot: the way out, how much
// it is, «Seleccionar todo» while there is more, and then the page's own actions, with the main one
// last, in blue, before its «⋯» (`overflow`). What does not fit goes to that one: `yields`, the first
// one first, and then «Seleccionar todo», which the page's menu offers while `every.folded`.
//
// Nothing moves under the hand: until the pointer leaves the bar or gives way to the keyboard, what
// it pressed (`hand`) stays at its pixel, and the rest comes and goes around it. A piece that has no
// more use once pressed says `wanted: applies || hand === it` and `enabled: applies || hand !== it`:
// without a hand on it, it leaves as any piece of a Bar, which passes its keyboard on to the next one,
// and one that is off has none to pass.
Item {
    id: root

    default property alias actions: line.pieces
    // The widest it may be.
    property alias available: line.available
    property alias overflow: line.overflow
    readonly property alias lacking: line.lacking
    readonly property alias every: every
    property list<Item> yields
    // «2 franquicias · 8 animes», and in fewer words for where that does not fit.
    property string text
    property string brief: text
    // There is nothing more to choose.
    property bool everything: false
    property Item hand: null

    signal cleared()
    signal everythingChosen()

    // What of it never makes room, without the words.
    readonly property real fixed: {
        let room = amount.leftPadding + amount.rightPadding
        for (const piece of actions) {
            if (piece !== amount && piece !== every && !yields.includes(piece)
                && (line.told(piece, "wanted") || piece === overflow))
                room += line.told(piece, "fullWidth") ?? 0
        }
        return room
    }

    // Where in the page it was pressed, and how far the bar steps aside for that to stay there, within
    // its room.
    property real place: 0
    readonly property real stepped: {
        const room = Math.max(0, Math.floor((available - width) / 2))
        return hand === null ? 0 : Math.max(-room, Math.min(room, place - parent.x - hand.x))
    }
    transform: Translate { x: root.stepped }

    HoverHandler {
        id: over
        onHoveredChanged: if (!hovered) root.hand = null
    }
    readonly property bool pointing: InputModality.pointing
    onPointingChanged: if (!pointing) hand = null
    readonly property Item pressed: actions.find(piece => piece.pressed === true) ?? null
    onPressedChanged: {
        if (pressed === null || !over.hovered || InputModality.keyboard)
            return
        place = parent.x + stepped + pressed.x
        hand = pressed
    }

    implicitWidth: line.implicitWidth
    implicitHeight: line.implicitHeight
    Accessible.role: Accessible.ToolBar
    Accessible.name: amount.text

    // The keyboard stays on what is being chosen: how much it comes to is said.
    function announce() {
        if (visible && text !== "")
            root.Accessible.announce(text, Accessible.AnnouncementPoliteness.Polite)
    }
    onTextChanged: announce()
    onVisibleChanged: announce()

    RectangularShadow {
        anchors.fill: parent
        visible: !Tokens.contrast
        radius: Tokens.controlRadius
        blur: 28
        offset: Qt.vector2d(0, 10)
        color: Tokens.shadow
        opacity: Tokens.dark ? 0.55 : 0.22
    }
    // It floats over text, which its body alone would let through.
    Rectangle {
        anchors.fill: parent
        anchors.margins: 1
        radius: Tokens.controlRadius - 1
        color: Tokens.overlay
    }
    // Presses on its empty parts stay here.
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = false
    }

    Bar {
        id: line
        yields: [...root.yields, every]

        ToolButton {
            icon.source: Theme.source(Theme.icon.cancel)
            icon.width: 14
            icon.height: 14
            display: AbstractButton.IconOnly
            text: "Salir de la selección (Esc)"
            onClicked: root.cleared()
        }
        Label {
            id: amount
            anchors.verticalCenter: parent.verticalCenter
            leftPadding: 16
            rightPadding: 16
            text: root.available < root.fixed + Math.ceil(measure.advanceWidth(root.text)) ? root.brief : root.text
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })

            FontMetrics { id: measure; font: amount.font }
        }
        Button {
            id: every
            wanted: !root.everything || root.hand === every
            enabled: !root.everything || root.hand !== every
            flat: true
            text: "Seleccionar todo"
            onClicked: root.everythingChosen()
        }
    }
}
