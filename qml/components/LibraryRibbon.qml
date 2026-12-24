import QtQuick
import AnimeHub
import AnimeHub.Controls

// The blue bookmark on the poster of an anime that is in the library, a little shadow behind it.
// It goes at the poster's top right: `anchors.right`, 14 px in, `y: -2`.
Item {
    implicitWidth: 26
    implicitHeight: 26
    Accessible.ignored: true
    ToolTip.visible: hover.hovered
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: "En tu biblioteca"

    HoverHandler { id: hover }

    Glyph {
        x: 1
        y: 1
        glyph: Theme.icon.bookmarkRibbon
        size: 26
        color: Qt.rgba(0.03, 0.04, 0.06, 0.55)
    }
    Glyph {
        glyph: Theme.icon.bookmarkRibbon
        size: 26
        color: Tokens.accent
    }
}
