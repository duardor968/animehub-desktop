import QtQuick
import AnimeHub.Controls

// The state of an airing or of an anime in a soft pill: green for what is out («Emitido», «Final»,
// «En emisión»), amber for «Retrasado», red for a problem, neutral for the rest. The accent keeps
// meaning action, selection and progress. `onArt` gives it a dark backing over a picture.
Rectangle {
    id: root

    property string text
    // "good", "late", "bad" or "": by default, what the known states mean.
    property string mood: ["Emitido", "Final", "En emisión"].includes(text) ? "good"
                          : text === "Retrasado" ? "late" : ""
    property bool onArt: false

    readonly property color tone: onArt && !Tokens.contrast
        ? ({ good: "#58c58f", late: "#e0ad48", bad: "#f48a90" })[mood] ?? "#d2d2d6"
        : ({ good: Tokens.success, late: Tokens.warning, bad: Tokens.danger })[mood] ?? Tokens.secondary

    visible: text !== ""
    implicitWidth: label.implicitWidth + 16
    implicitHeight: 20
    radius: height / 2
    color: Tokens.contrast ? Tokens.canvas
           : onArt ? Qt.tint(Qt.rgba(0.04, 0.04, 0.043, 0.8), Qt.alpha(tone, 0.20))
           : Qt.alpha(tone, Tokens.dark ? 0.16 : 0.12)
    border.width: Tokens.outline
    border.color: Tokens.contrastInk
    Accessible.role: Accessible.StaticText
    Accessible.name: text

    Label {
        id: label
        anchors.centerIn: parent
        text: root.text
        color: root.tone
        font.pixelSize: Tokens.metaSize
        font.weight: Font.DemiBold
        Accessible.ignored: true
    }
}
