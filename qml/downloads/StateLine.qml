import QtQuick
import AnimeHub.Controls

// What a series does, in one line: its `parts` in order, each [text], [text, colour] or, in short,
// [text, colour, the same in full].
Label {
    id: root

    property var parts: []
    readonly property string whole: parts.map(part => part[2] || part[0]).join(" · ")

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
    ToolTip.visible: over.hovered && (truncated || whole !== parts.map(part => part[0]).join(" · "))
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: whole

    HoverHandler { id: over }
}
