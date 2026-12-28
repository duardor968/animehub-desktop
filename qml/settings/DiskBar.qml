pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// A disk as a bar, by its shares: what is AnimeHub's, what is not, and the rest, free.
Item {
    id: bar

    property real own: 0
    property real other: 0
    // Not read yet: only its place.
    property bool known: true

    // What moves is the share: the room it is a part of is given at once.
    Behavior on own { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    Behavior on other { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

    // What the gaps between the three leave to share out.
    readonly property int gap: 2
    readonly property real room: width - (own > 0 ? gap : 0) - (other > 0 ? gap : 0)

    component Piece: Rectangle {
        id: piece
        required property color upper
        required property color lower

        height: bar.height
        radius: Math.min(5, width / 2)
        border.width: Tokens.outline
        border.color: Tokens.contrastInk
        gradient: Gradient {
            GradientStop { position: 0; color: piece.upper }
            GradientStop { position: 1; color: piece.lower }
        }

        // Light on its upper edge.
        Rectangle {
            visible: !Tokens.contrast && piece.width > 8
            x: 4
            y: 1
            width: parent.width - 8
            height: 1
            color: Qt.rgba(1, 1, 1, Tokens.dark ? 0.22 : 0.5)
        }
    }

    implicitHeight: 18
    Accessible.role: Accessible.Graphic

    Row {
        spacing: bar.gap

        Piece {
            visible: bar.known && bar.own > 0
            width: bar.room * bar.own
            upper: Tokens.contrast ? Tokens.contrastPick : Qt.lighter(Tokens.accent, 1.18)
            lower: Tokens.contrast ? Tokens.contrastPick : Tokens.accentFill
        }
        Piece {
            visible: bar.known && bar.other > 0
            width: bar.room * bar.other
            upper: Tokens.contrast || Tokens.dark ? Tokens.neutral : Qt.lighter(Tokens.neutral, 1.15)
            lower: Tokens.contrast || !Tokens.dark ? Tokens.neutral : Qt.darker(Tokens.neutral, 1.32)
        }
        // The free space is a hollow: darker where the light does not reach.
        Rectangle {
            width: bar.known ? bar.room * Math.max(0, 1 - bar.own - bar.other) : bar.width
            visible: width > 0
            height: bar.height
            radius: Math.min(5, width / 2)
            border.width: Tokens.outline
            border.color: Tokens.contrastInk
            gradient: Gradient {
                GradientStop { position: 0; color: Tokens.contrast ? Tokens.contrastBase : Tokens.dark ? Qt.rgba(1, 1, 1, 0.05) : Qt.rgba(0, 0, 0, 0.13) }
                GradientStop { position: 1; color: Tokens.contrast ? Tokens.contrastBase : Tokens.dark ? Qt.rgba(1, 1, 1, 0.11) : Qt.rgba(0, 0, 0, 0.06) }
            }
        }
    }
}
