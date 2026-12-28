import QtQuick
import AnimeHub
import AnimeHub.Controls

// A figure and what it counts. One that is partly an estimate («≈») says how where it is read.
Column {
    id: root

    property string value
    property string caption
    property string detail
    property bool large: false
    // What it needs for its figure and its caption, each in one line; the detail wraps.
    readonly property real least: Math.max(head.implicitWidth, name.implicitWidth)

    spacing: 2
    Accessible.role: Accessible.StaticText
    Accessible.name: [caption + ", " + value, detail].filter(part => part !== "").join(", ").replace(/≈/g, "unas")

    Row {
        id: head
        spacing: 2

        Label {
            id: number
            text: root.value
            font.family: Tokens.display
            font.pixelSize: root.large ? Tokens.displaySize : Tokens.titleSize
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        ToolButton {
            id: mark

            property bool kept: false

            anchors.verticalCenter: parent.verticalCenter
            visible: root.value.startsWith("≈")
            width: 32
            height: 32
            padding: 0
            icon.source: Theme.source(Theme.icon.info)
            icon.width: 14
            icon.height: 14
            icon.color: hovered || activeFocus ? Tokens.ink : Tokens.muted
            Accessible.name: "Cómo se calcula el tiempo"
            Accessible.description: ToolTip.text
            ToolTip.visible: hovered || kept || (activeFocus && Tokens.keyboardInUse)
            ToolTip.delay: kept || (activeFocus && Tokens.keyboardInUse) ? 0 : Tokens.tooltipDelay
            ToolTip.timeout: 0
            ToolTip.text: "Tiempo aproximado: de los episodios que no se vieron desde AnimeHub se cuenta su duración habitual."
            onActiveFocusChanged: if (!activeFocus) kept = false
            onClicked: kept = !kept
        }
    }
    Label {
        id: name
        text: root.caption
        color: Tokens.secondary
        Accessible.ignored: true
    }
    Label {
        visible: text !== ""
        width: Math.min(implicitWidth, root.width)
        text: root.detail
        wrapMode: Text.Wrap
        color: Tokens.muted
        font.pixelSize: Tokens.metaSize
        Accessible.ignored: true
    }
}
