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
    }

    signal opened(string slug, real number)
    // «Ver todo».
    signal allRequested()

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

    Button {
        objectName: "playPlaylist"
        enabled: root.list.playable
        text: "Reproducir"
        icon.source: Theme.source(Theme.icon.play)
        icon.width: 14
        icon.height: 14
        // Its name whole before the button's text.
        readonly property bool tight: root.width < 600
        display: tight ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
        Layout.preferredWidth: tight ? implicitHeight : implicitWidth
        leftPadding: tight ? 11 : 18
        rightPadding: leftPadding
        Accessible.name: "Reproducir la lista de reproducción"
        Accessible.description: root.list.blocked
        ToolTip.visible: hovered && tight
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: text
        onClicked: root.list.play()
    }
    Button {
        objectName: "openPlaylist"
        flat: true
        text: "Ver todo"
        leftPadding: 10
        rightPadding: 10
        Accessible.name: "Ver toda la lista de reproducción"
        onClicked: root.allRequested()
    }
    Label {
        visible: text !== "" && root.width >= 760
        text: root.list.blocked
        color: Tokens.muted
        font.pixelSize: Tokens.metaSize
    }
}
