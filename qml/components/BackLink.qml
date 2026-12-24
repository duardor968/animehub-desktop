import QtQuick
import AnimeHub
import AnimeHub.Controls

// The place this one was opened from, by its name, and the way back to it as it was.
Button {
    id: root

    // Pressed, it has done its work: its name does not stay over the place it leads to.
    property bool used: false
    onPressed: used = true
    onHoveredChanged: if (!hovered) used = false

    flat: !onArt
    leftPadding: 10
    icon.source: Theme.source(Theme.icon.chevronLeft)
    icon.width: 12
    icon.height: 12
    visible: text !== ""
    Accessible.name: "Volver a " + text
    ToolTip.visible: hovered && visible && !used
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: "Volver a " + text + " (Alt+←)"
}
