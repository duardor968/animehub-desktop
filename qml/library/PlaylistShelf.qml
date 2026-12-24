pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The playlist on the library's home, in its order: absent with nothing in it.
Shelf {
    id: root

    required property AppController app

    readonly property UpNextView list: app.upNext

    // Kept out of the heading, where what is declared here goes.
    readonly property PlaylistMenu menu: PlaylistMenu {
        parent: root
        list: root.list
        onOpened: (slug, number) => root.opened(slug, number)
        // Its card may have left the list meanwhile.
        onClosed: root.keep(row)
    }

    signal opened(string slug, real number)
    // «Ver todo».
    signal allRequested()

    function keep(place) {
        held = place
        hold()
    }
    // Emptied with the keyboard on one of its buttons.
    onVisibleChanged: {
        if (!visible && list.count === 0 && (playing.focus || whole.focus))
            keep(0)
    }

    title: "Lista de reproducción"
    count: list.count
    model: list
    itemTarget: 230
    ratio: 9 / 16
    textHeight: 73
    tileBelow: 3

    card: EpisodeCard {
        id: episode

        required property var model
        required property int index

        width: ListView.view ? ListView.view.cardWidth : implicitWidth // qmllint disable missing-property
        focusPolicy: Qt.ClickFocus
        text: model.title
        caption: model.caption
        stillUrl: model.stillUrl
        progress: model.progress
        mood: model.problem ? "bad" : ""
        titleLines: 2
        quickAction: model.action
        onClicked: root.opened(model.slug, model.number)
        onActed: root.list.act(index)
        Keys.onMenuPressed: root.menu.openFor(model, episode)
        Keys.onDeletePressed: root.list.remove(index)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: root.menu.openFor(episode.model, null)
        }
    }
    tile: WideTile {
        id: wide

        required property var model
        required property int index

        text: model.title
        caption: model.caption
        pictureUrl: model.stillUrl
        progress: model.progress
        quickAction: model.action
        onClicked: root.opened(model.slug, model.number)
        onActed: root.list.act(index)
        Keys.onMenuPressed: root.menu.openFor(model, wide)
        Keys.onDeletePressed: root.list.remove(index)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: root.menu.openFor(wide.model, null)
        }
    }

    // Why nothing plays is said beside it where it fits; else on it. The keyboard's stop is this one
    // and never the button in it, which goes off: a button that is off tells nothing by itself, and
    // what can be played comes and goes with the keyboard here.
    Control {
        id: playing
        readonly property bool blocked: root.list.blocked !== ""

        function press() {
            if (root.list.playable)
                root.list.play()
        }

        Layout.preferredWidth: play.tight ? implicitHeight : implicitWidth
        focusPolicy: Qt.TabFocus
        hoverEnabled: true
        Accessible.role: Accessible.Button
        Accessible.name: "Reproducir la lista de reproducción"
        Accessible.description: root.list.blocked
        Accessible.onPressAction: press()
        Keys.onReturnPressed: press()
        Keys.onEnterPressed: press()
        Keys.onSpacePressed: press()
        ToolTip.visible: blocked && !reason.visible && (hovered || activeFocus && InputModality.keyboard)
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: root.list.blocked

        contentItem: Button {
            id: play
            objectName: "playPlaylist"
            enabled: root.list.playable
            focusPolicy: Qt.NoFocus
            text: "Reproducir"
            icon.source: Theme.source(Theme.icon.play)
            icon.width: 14
            icon.height: 14
            // Its name whole before the button's text.
            readonly property bool tight: root.width < 600
            display: tight ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
            leftPadding: tight ? 11 : 18
            rightPadding: leftPadding
            Accessible.ignored: true
            ToolTip.visible: hovered && tight
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text
            onPressed: playing.forceActiveFocus(Qt.MouseFocusReason)
            onClicked: playing.press()
        }

        FocusRing { target: playing; radiusInside: playing.height / 2 }
    }
    Button {
        id: whole
        objectName: "openPlaylist"
        flat: true
        text: "Ver todo"
        leftPadding: 10
        rightPadding: 10
        Accessible.name: "Ver toda la lista de reproducción"
        onClicked: root.allRequested()
    }
    Label {
        id: reason
        visible: text !== "" && playing.implicitWidth + whole.implicitWidth + implicitWidth + 16 <= root.actionsRoom
        text: root.list.blocked
        color: Tokens.muted
        font.pixelSize: Tokens.metaSize
    }
}
