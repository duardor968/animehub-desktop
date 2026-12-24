pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// Where to begin, for a home with nothing of its own: what airs today and the episodes added last.
Column {
    id: root

    required property AppController app
    // The agenda beside it already says what airs.
    property bool airingToo: true

    signal opened(string slug)
    signal menuRequested(var work, Item anchor)

    // Kept while it says the same: the schedule speaks up for more than this.
    property var airing: []
    function readAiring() {
        const today = airingToo ? app.library.weeklySchedule.filter(item => item.isToday) : []
        const same = today.length === airing.length
                     && today.every((item, index) => item.slug === airing[index].slug
                                                     && item.stateLabel === airing[index].stateLabel)
        if (!same)
            airing = today
    }

    spacing: 30
    Component.onCompleted: {
        app.catalog.start()
        readAiring()
    }
    Connections {
        target: root.app.library
        function onScheduleChanged() { root.readAiring() }
    }

    component Work: PosterCard {
        id: tile

        property var work
        // The episode it is about, once it is out.
        property real episode: -1

        function menu(anchor) {
            root.menuRequested({ slug: work.slug, title: work.title, posterUrl: work.posterUrl,
                                 episode: episode }, anchor)
        }

        width: ListView.view ? ListView.view.cardWidth : implicitWidth // qmllint disable missing-property
        focusPolicy: Qt.ClickFocus
        text: work.title
        posterUrl: work.posterUrl
        onClicked: root.opened(work.slug)
        Keys.onMenuPressed: menu(tile)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: tile.menu(null)
        }
    }

    Shelf {
        width: parent.width
        title: "Hoy se emite"
        model: root.airing
        card: Work {
            required property var modelData

            work: modelData
            episode: modelData.state === "aired" || modelData.state === "finale" ? modelData.episodeNumber : -1
            caption: modelData.time + " · Ep. " + modelData.episode
                     + (modelData.state !== "upcoming" && modelData.stateLabel !== "" ? " · " + modelData.stateLabel : "")
        }
    }
    Shelf {
        width: parent.width
        title: "Episodios recientes"
        model: root.app.catalog.recentEpisodes
        card: Work {
            required property var model

            work: model
            episode: model.episode
            caption: model.caption
        }
    }
    CardBones {
        visible: root.app.catalog.homeLoading && root.app.catalog.recentEpisodes.count === 0
        lines: 1
        perRow: Theme.posterColumns(root.width)
        cardWidth: (root.width - (perRow - 1) * Theme.posterGap) / perRow
    }
}
