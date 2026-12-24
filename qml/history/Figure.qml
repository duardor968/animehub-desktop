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

    spacing: 2
    Accessible.role: Accessible.StaticText
    Accessible.name: [caption + ", " + value.replace("≈", "unas"), detail].filter(part => part !== "").join(", ")

    Row {
        spacing: 6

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
            width: 24
            height: 24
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
        text: root.caption
        color: Tokens.secondary
        Accessible.ignored: true
    }
    Label {
        visible: text !== ""
        text: root.detail
        color: Tokens.muted
        font.pixelSize: Tokens.metaSize
        Accessible.ignored: true
    }
}
