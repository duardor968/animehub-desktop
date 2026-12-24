import QtQuick
import AnimeHub
import AnimeHub.Controls

// What it is about: its first lines, and all of it when asked for, and whether it is for adults.
// Whole, it can be selected.
Column {
    id: root

    required property AnimeView view
    property int lines: 6
    property bool whole: false
    readonly property bool told: view.synopsis !== "" || view.mature

    // Each anime opens folded; a download's progress never folds it again.
    readonly property string slug: view.slug
    onSlugChanged: whole = false

    spacing: 4

    Label {
        id: summary
        width: parent.width
        visible: !root.whole && truncated
        text: root.view.synopsis
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        maximumLineCount: root.lines
        elide: Text.ElideRight
        lineHeight: 1.2
        color: Tokens.secondary
    }
    TextEdit {
        width: parent.width
        visible: !summary.visible && root.view.synopsis !== ""
        // Its lines as far apart as those of the folded text, which only rich text can say.
        text: visible ? "<p style=\"line-height:120%; margin:0\">"
                        + root.view.synopsis.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/\n/g, "<br>") + "</p>"
                      : ""
        textFormat: TextEdit.RichText
        readOnly: true
        selectByMouse: true
        activeFocusOnTab: false
        wrapMode: TextEdit.Wrap
        color: Tokens.secondary
        selectionColor: Tokens.accentFill
        selectedTextColor: Tokens.accentInk
        font.family: Tokens.text
        font.pixelSize: Tokens.bodySize
        Accessible.role: Accessible.StaticText
        Accessible.name: root.view.synopsis

        HoverHandler { cursorShape: Qt.IBeamCursor }
    }
    Button {
        visible: summary.truncated || root.whole
        x: -leftPadding
        flat: true
        text: root.whole ? "Mostrar menos" : "Mostrar más"
        onClicked: root.whole = !root.whole
    }
    StateChip {
        text: root.view.mature ? "Contenido sensible" : ""
        mood: "late"
    }
}
