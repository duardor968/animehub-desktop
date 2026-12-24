import QtQuick
import AnimeHub.Controls

// What a series does, in one line: its `parts` in order, each [text] or [text, colour].
Label {
    id: root

    property var parts: []

    text: parts.map(part => {
        const text = part[0].replace(/&/g, "&amp;").replace(/</g, "&lt;")
        return part.length > 1 ? "<font color=\"" + part[1] + "\">" + text + "</font>" : text
    }).join(" · ")
    textFormat: Text.StyledText
    elide: Text.ElideRight
    color: Tokens.muted
    font.pixelSize: Tokens.metaSize
    font.features: ({ "tnum": 1 })
    // The row or the title it goes with says it.
    Accessible.ignored: true
    ToolTip.visible: over.hovered && truncated
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: parts.map(part => part[0]).join(" · ")

    HoverHandler { id: over }
}
