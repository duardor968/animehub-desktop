import QtQuick
import AnimeHub
import AnimeHub.Controls

// A line of the diary: when it ended, what it was and how much was seen. What was marked by hand
// goes smaller and in one line.
ItemDelegate {
    id: root

    required property int index
    required property string slug
    required property string title
    required property url posterUrl
    required text // «Episodio 3»
    required property string detail
    required property string time
    required property bool marked
    required property real episode

    property real sidePadding: Theme.section
    // It has the keyboard: the list is the stop, not each line.
    property bool focused: false
    readonly property bool lit: hovered || remove.hovered || focused
    readonly property string what: [text, detail].filter(part => part !== "").join(" · ")
    // Marked, in its one line: the state whole, which episodes while the title still has room, and
    // the title in what is left.
    readonly property bool brief: marked && detail !== ""
                                  && whole.advanceWidth + 12 + Math.min(name.implicitWidth, room * 0.5) > room

    signal removeRequested()
    signal menuRequested()

    height: marked ? 40 : 60
    leftInset: sidePadding - 10
    rightInset: sidePadding - 10
    focusPolicy: Qt.NoFocus
    Accessible.role: Accessible.ListItem
    Accessible.name: [time, title, what].join(", ")
    Accessible.description: "Quitar del historial (Supr)"
    ToolTip.visible: hovered && !remove.hovered && (name.truncated || line.truncated || brief)
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: title + "\n" + what

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menuRequested()
    }

    contentItem: null

    background: Rectangle {
        radius: Tokens.controlRadius
        color: Tokens.layer(root.down ? 0.035 : root.lit ? 0.06 : 0)

        FocusRing {
            target: root
            visible: root.focused
            radiusInside: parent.radius
            inset: true
        }
    }

    Label {
        id: hour
        x: root.sidePadding
        width: 44
        anchors.verticalCenter: parent.verticalCenter
        text: root.time
        color: root.marked ? Tokens.muted : Tokens.secondary
        font.weight: root.marked ? Font.Normal : Font.DemiBold
        font.features: ({ "tnum": 1 })
        Accessible.ignored: true
    }
    Picture {
        id: poster
        anchors.horizontalCenter: hour.right
        anchors.horizontalCenterOffset: 26
        anchors.verticalCenter: parent.verticalCenter
        width: root.marked ? 20 : 34
        height: root.marked ? 28 : 48
        radius: root.marked ? 3 : 4
        source: root.posterUrl
        shade: root.lit ? 0 : Tokens.restShade
    }
    Label {
        id: name
        x: hour.x + hour.width + 58
        y: root.marked ? (root.height - height) / 2 : (root.height - height - line.height - 3) / 2
        width: Math.min(Math.ceil(implicitWidth), root.room - (root.marked ? line.width + 12 : 0))
        text: root.title
        color: root.marked ? Tokens.secondary : Tokens.ink
        elide: Text.ElideRight
        font.weight: root.marked ? Font.Normal : Font.DemiBold
        Accessible.ignored: true
    }
    Label {
        id: line
        x: root.marked ? name.x + name.width + 12 : name.x
        y: root.marked ? (root.height - height) / 2 + 1 : name.y + name.height + 3
        width: Math.min(Math.ceil(implicitWidth), root.room)
        text: root.brief ? root.text : root.what
        color: Tokens.muted
        elide: Text.ElideRight
        font.pixelSize: Tokens.metaSize
        Accessible.ignored: true
    }
    TextMetrics {
        id: whole
        font: line.font
        text: root.marked ? root.what : ""
    }
    readonly property real room: width - sidePadding - remove.width - 8 - name.x

    ToolButton {
        id: remove
        x: root.width - root.sidePadding - width + 4
        anchors.verticalCenter: parent.verticalCenter
        width: 32
        height: 32
        padding: 0
        visible: root.lit
        focusPolicy: Qt.NoFocus
        display: AbstractButton.IconOnly
        icon.source: Theme.source(Theme.icon.cancel)
        icon.width: 13
        icon.height: 13
        text: "Quitar del historial"
        Accessible.name: text + ", " + root.title + ", " + root.what
        onClicked: root.removeRequested()
    }
}
