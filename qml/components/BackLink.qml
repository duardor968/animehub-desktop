import QtQuick
import AnimeHub
import AnimeHub.Controls

// The place this one was opened from, by its name, and the way back to it as it was.
Button {
    flat: !onArt
    leftPadding: 10
    icon.source: Theme.source(Theme.icon.chevronLeft)
    icon.width: 12
    icon.height: 12
    visible: text !== ""
    Accessible.name: "Volver a " + text
    ToolTip.visible: hovered
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: "Volver a " + text + " (Alt+←)"
}
