pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The person's score as ten stars: a press gives it, the same one again takes it away, and with
// the keyboard ← and → change it.
Control {
    id: root

    // 1 to 10, or 0 without one.
    property int score: 0
    property string scoreText
    readonly property int aimed: pointer.hovered ? Math.min(10, Math.floor(pointer.point.position.x / 26) + 1) : 0

    signal scored(int score)

    implicitWidth: 260
    implicitHeight: 28
    focusPolicy: Qt.TabFocus
    Accessible.role: Accessible.Slider
    Accessible.name: "Tu puntuación"
    Accessible.description: scoreText
    Accessible.onIncreaseAction: if (score < 10) scored(score + 1)
    Accessible.onDecreaseAction: if (score > 0) scored(score - 1)
    Keys.onRightPressed: if (score < 10) scored(score + 1)
    Keys.onLeftPressed: if (score > 0) scored(score - 1)
    Keys.onDeletePressed: scored(0)

    HoverHandler {
        id: pointer
        cursorShape: Qt.PointingHandCursor
    }
    TapHandler {
        gesturePolicy: TapHandler.ReleaseWithinBounds
        onTapped: point => {
            const value = Math.max(1, Math.min(10, Math.floor(point.position.x / 26) + 1))
            root.scored(value === root.score ? 0 : value)
        }
    }

    contentItem: Row {
        Repeater {
            model: 10

            Item {
                id: star
                required property int index
                readonly property bool lit: index < (root.aimed || root.score)
                width: 26
                height: 28

                Glyph {
                    anchors.centerIn: parent
                    glyph: star.lit ? Theme.icon.starFilled : Theme.icon.star
                    size: 18
                    color: star.lit ? Tokens.warning : Tokens.muted
                }
            }
        }
    }
    background: Item { FocusRing { target: root; radiusInside: 4 } }
}
