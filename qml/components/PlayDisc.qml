import QtQuick
import AnimeHub
import AnimeHub.Controls

// The frosted disc centred on a picture that does at once what the picture is for: play it,
// download it. `labelled`, it says so in a pill. The same in both themes: a picture is under it.
AbstractButton {
    id: root

    // "play", "download", "start" (one left for later), "pause", "resume" or "retry".
    property string kind: "play"
    property bool labelled: false
    // The card under it is pointed at or has the keyboard: the disc shows at full strength.
    property bool emphasized: false

    readonly property var look: ({
        play: { text: "Ver", glyph: Theme.icon.play },
        download: { text: Theme.downloadLabel(), glyph: Theme.icon.download },
        start: { text: "Descargar", glyph: Theme.icon.download },
        pause: { text: "Pausar", glyph: Theme.icon.pause },
        resume: { text: "Reanudar", glyph: Theme.icon.download },
        retry: { text: "Reintentar", glyph: Theme.icon.retry }
    })[kind] ?? { text: "", glyph: "" }

    implicitWidth: labelled ? words.implicitWidth + 28 : 44
    implicitHeight: labelled ? 36 : 44
    focusPolicy: Qt.NoFocus
    text: look.text
    Accessible.onPressAction: click()
    ToolTip.visible: hovered && !labelled
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: text

    background: Rectangle {
        radius: height / 2
        color: root.down ? Tokens.accentFillPressed
               : root.hovered ? (root.labelled ? Tokens.accentFill : Tokens.accent)
               : Qt.alpha(Tokens.artScrim, Tokens.contrast ? 1 : root.emphasized ? 0.86 : 0.62)
        border.width: 1
        border.color: root.hovered ? Tokens.accent
                      : Qt.alpha(Tokens.artInk, Tokens.contrast ? 1 : root.emphasized ? 0.30 : 0.20)
        Behavior on color { ColorAnimation { duration: Tokens.fast } }
    }
    contentItem: Item {
        Row {
            id: words
            anchors.centerIn: parent
            // The triangle sits optically centred, a hair right of the middle.
            anchors.horizontalCenterOffset: root.kind === "play" && !root.labelled ? 1 : 0
            spacing: 8

            Glyph {
                anchors.verticalCenter: parent.verticalCenter
                glyph: root.look.glyph
                size: root.labelled ? 14 : 18
                color: root.hovered || root.down ? Tokens.accentInk : Tokens.artInk
            }
            Label {
                visible: root.labelled
                anchors.verticalCenter: parent.verticalCenter
                text: root.text
                color: root.hovered || root.down ? Tokens.accentInk : Tokens.artInk
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
        }
    }
}
