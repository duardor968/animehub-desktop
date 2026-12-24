import QtQuick
import AnimeHub
import AnimeHub.Controls

// An anime as its poster, with its title on up to two lines and one caption under it; a cut title
// shows whole in a tooltip. Its disc shows under the pointer or the keyboard, or always with
// `quickAtRest`. Where several can be chosen (`selectable`) it is by its corner, or with Ctrl or
// Mayús held.
Card {
    id: root

    property url posterUrl
    // A second line under the caption ("Siguiente: Ep. 5"), for a page that needs one.
    property string detail
    // The caption in fewer letters, for when it does not fit.
    property string brief
    // 0..1 of its episodes watched; nothing at 0 or below, nor once it is over.
    property real progress: -1
    property bool owned: false
    property bool quickAtRest: false
    // A franchise: its other works peek from behind the poster.
    property bool stacked: false
    // Of the caption: "bad" for a download that failed.
    property string mood: ""
    // What the disc does, when there is more to say than its kind: «Continuar ep. 5».
    property string quickName

    property bool selectable: false
    property bool selected: false
    // Others are chosen: the whole card chooses, and its corner shows at half strength.
    property bool selecting: false
    signal chosen(bool extend)

    readonly property bool lit: hovered || disc.hovered || ribbonHover.hovered || focusShown

    implicitWidth: Theme.posterWidth
    implicitHeight: Theme.posterCardHeight(width) + (detail !== "" ? 18 : 0)
    Accessible.name: [text, caption, detail, fresh ? "nuevo" : "", owned ? "en tu biblioteca" : ""]
                     .filter(part => part !== "").join(", ")
    Accessible.description: quickAction !== "" ? disc.text + " (Mayús+Intro)" : ""
    Accessible.checkable: selectable && selecting
    Accessible.checked: selected
    ToolTip.visible: (hovered || focusShown) && !disc.hovered && !ribbonHover.hovered && title.truncated
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: text

    contentItem: Item {
        Rectangle {
            visible: root.stacked
            anchors.horizontalCenter: frame.horizontalCenter
            y: -5
            width: frame.width - 16
            height: 40
            radius: 8
            color: Tokens.pile
            border.width: Tokens.outline
            border.color: Tokens.contrastInk
        }
        PictureFrame {
            id: frame
            width: parent.width
            height: Math.round(width * 1.42)
            radius: 8
            lit: root.lit
            source: root.posterUrl
            marked: !disc.visible

            Rectangle {
                anchors.fill: parent
                visible: root.selected
                radius: frame.radius
                color: "transparent"
                border.width: 2
                border.color: Tokens.accent
            }
            SelectionMark {
                anchors.top: parent.top
                anchors.right: parent.right
                visible: root.selectable
                size: 38
                radius: frame.radius
                checked: root.selected
                rowHovered: root.lit
                selecting: root.selecting
                Accessible.name: "Seleccionar " + root.text
                onChosen: extend => root.chosen(extend)
            }
            LibraryRibbon {
                visible: root.owned
                anchors.right: parent.right
                anchors.rightMargin: 14
                y: -2
                HoverHandler { id: ribbonHover }
            }
            NewBadge {
                visible: root.fresh
                x: 8
                y: 8
            }
            PlayDisc {
                id: disc
                anchors.centerIn: parent
                visible: root.quickAction !== "" && !root.selecting && (root.quickAtRest || root.lit)
                kind: root.quickAction || "play"
                text: root.quickName || look.text
                emphasized: root.lit
                Accessible.name: text + ", " + root.text
                onClicked: root.acted()
            }
            EdgeProgress {
                anchors.fill: parent
                visible: root.progress > 0 && root.progress < 1
                radius: 8
                value: root.progress
                Accessible.name: root.caption
            }
            FocusRing { target: root; radiusInside: 8 }
        }

        Label {
            id: title
            anchors.top: frame.bottom
            anchors.topMargin: 8
            width: parent.width
            text: root.text
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            lineHeight: 0.95
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        Label {
            id: line
            anchors.top: title.bottom
            anchors.topMargin: 3
            width: parent.width
            // Between the two it shows the first that fits.
            text: root.brief !== "" ? root.caption + "\u009c" + root.brief : root.caption
            // What failed is said whole, in the room a short title leaves.
            wrapMode: Text.Wrap
            maximumLineCount: root.mood === "bad" && title.lineCount < 2 ? 2 : 1
            elide: Text.ElideRight
            color: root.mood === "bad" ? Tokens.danger : Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
        Label {
            anchors.top: line.bottom
            anchors.topMargin: 2
            width: parent.width
            visible: root.detail !== ""
            text: root.detail
            elide: Text.ElideRight
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
    }

    // A click that chooses, as in any list; the rest goes on to the card.
    MouseArea {
        anchors.fill: parent
        enabled: root.selectable
        onPressed: mouse => mouse.accepted = (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0
        onClicked: mouse => root.chosen(mouse.modifiers & Qt.ShiftModifier)
    }
}
