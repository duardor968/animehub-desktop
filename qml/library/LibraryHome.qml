pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The library's home in two zones: on the left what it goes on with, over its art, then what is to
// watch, to download and what follows what was seen; on the right the week's agenda, under all that
// where the window is narrow. With nothing of its own yet, where to begin.
Item {
    id: root

    required property AppController app

    readonly property LibraryModel library: app.library
    // It starts under the window's tabs, for the art to reach the top.
    readonly property bool underTabs: true
    readonly property bool empty: library.total === 0
    readonly property bool led: Boolean(library.featured.slug)
    readonly property bool idle: !empty && !led && library.readyCount === 0 && library.downloadCount === 0
                                 && library.nextShelf.count === 0 && app.upNext.count === 0
    readonly property bool twoZone: width >= 840 && !empty
    readonly property int railWidth: width >= 1000 ? 320 : 288
    // Cinematic, with «Para ver» whole under it in a 768 px window.
    readonly property int leadHeight: Math.round(Math.max(280, Math.min(height * 0.43, 460)))
    // The list beside the page: the art's colours reach under it.
    readonly property real leftZone: Math.max(0, (ApplicationWindow.window?.width ?? width) - width)

    signal activated(string slug)
    // An episode of the playlist, and all of it.
    signal episodeActivated(string slug, real number)
    signal playlistRequested()
    signal browseCatalog()
    signal openSchedule()

    // One out of the library (a sequel, what airs today) has its page in the catalog.
    function openWork(slug) {
        if (library.contains(slug))
            activated(slug)
        else if (ApplicationWindow.window)
            ApplicationWindow.window.openAnime(slug) // qmllint disable missing-property
    }

    function downloadOf(slug) {
        const failure = library.downloadPendingOf(slug)
        if (failure)
            app.message(failure, true)
    }

    // Large batches are confirmed first, as on the web; smaller ones go straight to the queue.
    function downloadAll() {
        const episodes = library.pendingCount
        const series = library.downloadCount
        const start = () => {
            const failure = library.downloadPending()
            if (failure)
                app.message(failure, true)
            else
                app.message(episodes === 1 ? "1 episodio en cola" : episodes + " episodios en cola", false)
        }
        if (episodes < 25) {
            start()
            return
        }
        confirm.ask("¿Descargar " + episodes + " episodios?",
                    "De " + series + (series === 1 ? " anime" : " animes") + ", en "
                    + app.settings.nativeDownloadDirectory + ".",
                    "Descargar", "Cancelar", start)
    }

    ConfirmDialog { id: confirm }
    WorkMenu {
        id: menu
        app: root.app
        onOpened: slug => root.openWork(slug)
    }

    component Pane: Flickable {
        // How solid the shade under the tabs is, as content slides there.
        readonly property real veil: Math.max(0, Math.min(1, contentY / 60))

        contentWidth: width
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        acceptedButtons: Qt.NoButton
        clip: true
        ScrollBar.vertical: ScrollBar { topPadding: Tokens.topBarHeight + 3 }
    }

    // It goes with the page, fading: the rows come up over the plain canvas.
    Backdrop {
        x: -root.leftZone
        y: -page.contentY
        width: parent.width + root.leftZone
        height: root.leadHeight + 40
        source: root.library.featured.backdropUrl ?? ""
        fallback: root.library.featured.posterUrl ?? ""
        leftZone: root.leftZone
        rightZone: root.twoZone ? root.railWidth : 0
        strength: Math.max(0, 1 - page.contentY / 150)
        visible: root.led && strength > 0 && !Tokens.contrast
    }

    Pane {
        id: page
        objectName: "homePane"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: root.twoZone ? rail.left : parent.right
        contentHeight: content.height

        Column {
            id: content
            x: Theme.section
            width: Math.max(0, Math.min(1280, page.width - 2 * Theme.section))
            topPadding: root.led ? 0 : Tokens.topBarHeight + 24
            bottomPadding: Theme.section
            spacing: 30

            Item {
                visible: root.led
                width: parent.width
                height: root.leadHeight

                FeaturedCard {
                    id: lead
                    anchors.bottom: parent.bottom
                    width: parent.width
                    featured: root.library.featured
                    onOpened: slug => root.openWork(slug)
                    onActed: {
                        if (featured.action === "play")
                            root.app.continueWatching(featured.slug)
                        else
                            root.openWork(featured.slug)
                    }
                    onNext: (playlist.visible ? playlist : ready).focusRow()
                    onMenuRequested: anchor => menu.openFor(featured, anchor)
                }
            }

            EmptyState {
                visible: root.library.unreadable || root.empty || root.idle
                width: parent.width
                topPadding: root.empty && !root.library.unreadable ? 24 : 72
                bottomPadding: 24
                glyph: root.library.unreadable ? Theme.icon.warning : ""
                title: root.library.unreadable ? "No se pudo abrir la biblioteca"
                       : root.empty ? "Tu biblioteca está vacía" : "Estás al día"
                action: root.library.unreadable ? "Reintentar" : "Explorar el catálogo"
                onActed: {
                    if (root.library.unreadable)
                        root.library.readAgain()
                    else
                        root.browseCatalog()
                }
            }

            OfflineNotice {
                visible: root.library.scheduleSince !== ""
                width: parent.width
                since: root.library.scheduleSince
                busy: root.library.scheduleRefreshing
                onActed: root.library.retrySchedule()
            }
            // There is connection, but AnimeHub itself could not bring it up to date.
            Notice {
                visible: root.library.scheduleStale && root.library.scheduleSince === ""
                width: parent.width
                text: "El horario no está al día: puede faltar lo más reciente."
                action: "Reintentar"
                busy: root.library.scheduleRefreshing
                onActed: root.library.retrySchedule()
            }

            PlaylistShelf {
                id: playlist
                width: parent.width
                app: root.app
                onOpened: (slug, number) => root.episodeActivated(slug, number)
                onAllRequested: root.playlistRequested()
                onReachedStart: if (root.led) lead.forceFocus(Qt.BacktabFocusReason)
                onEmptied: {
                    if (ready.visible)
                        ready.focusRow()
                    else if (root.led)
                        lead.forceFocus(InputModality.reason)
                    else
                        ApplicationWindow.window.takeKeyboard()
                }
            }
            Shelf {
                id: ready
                width: parent.width
                title: "Para ver"
                // As the list's filter counts them, the one that leads the page included.
                count: root.library.readyCount
                model: root.library.readyShelf
                itemTarget: 230
                ratio: 9 / 16
                textHeight: 73
                tileBelow: 3
                onReachedStart: if (root.led && !playlist.visible) lead.forceFocus(Qt.BacktabFocusReason)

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
                    fresh: model.fresh
                    titleLines: 2
                    quickAction: "play"
                    onClicked: root.activated(model.slug)
                    onActed: root.app.continueWatching(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), episode)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(episode.model), null)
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
                    fresh: model.fresh
                    quickAction: "play"
                    onClicked: root.activated(model.slug)
                    onActed: root.app.continueWatching(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), wide)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(wide.model), null)
                    }
                }
            }

            Shelf {
                id: downloads
                width: parent.width
                title: "Para descargar"
                count: root.library.downloadCount
                model: root.library.downloadShelf
                tileBelow: 4

                card: PosterCard {
                    id: pending

                    required property var model
                    required property int index

                    width: ListView.view ? ListView.view.cardWidth : implicitWidth // qmllint disable missing-property
                    focusPolicy: Qt.ClickFocus
                    text: model.title
                    caption: model.caption
                    posterUrl: model.posterUrl
                    fresh: model.fresh
                    quickAction: "download"
                    quickAtRest: true
                    onClicked: root.activated(model.slug)
                    onActed: root.downloadOf(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), pending)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(pending.model), null)
                    }
                }
                tile: WideTile {
                    id: few

                    required property var model
                    required property int index

                    poster: true
                    text: model.title
                    caption: model.caption
                    pictureUrl: model.posterUrl
                    fresh: model.fresh
                    quickAction: "download"
                    onClicked: root.activated(model.slug)
                    onActed: root.downloadOf(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), few)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(few.model), null)
                    }
                }

                Button {
                    id: all
                    readonly property string whole: "Descargar " + root.library.pendingCount + " episodios"
                    // As much of it as leaves the title whole.
                    function fits(words) {
                        return all.leftPadding + all.icon.width + all.spacing + Math.ceil(measure.advanceWidth(words))
                               + all.rightPadding <= downloads.actionsRoom
                    }

                    visible: root.library.downloadCount > 1
                    text: [whole, "Descargar " + root.library.pendingCount].find(words => fits(words))
                          ?? String(root.library.pendingCount)
                    Accessible.name: whole
                    ToolTip.visible: hovered && text !== whole
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: whole
                    icon.source: Theme.source(Theme.icon.download)
                    onClicked: root.downloadAll()

                    FontMetrics { id: measure; font: all.font }
                }
            }

            Shelf {
                width: parent.width
                title: "Secuelas por ver"
                count: root.library.nextShelf.count
                model: root.library.nextShelf

                card: PosterCard {
                    id: sequel

                    required property var model
                    required property int index

                    width: ListView.view ? ListView.view.cardWidth : implicitWidth // qmllint disable missing-property
                    focusPolicy: Qt.ClickFocus
                    text: model.title
                    caption: model.caption
                    posterUrl: model.posterUrl
                    onClicked: root.openWork(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), sequel)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(sequel.model), null)
                    }
                }
            }

            Loader {
                width: parent.width
                active: (root.empty || root.idle) && !root.library.unreadable
                visible: active
                sourceComponent: Column {
                    spacing: 30

                    HomeDiscovery {
                        width: parent.width
                        app: root.app
                        airingToo: root.empty
                        onOpened: slug => root.openWork(slug)
                        onMenuRequested: (work, anchor) => menu.openFor(work, anchor)
                    }
                    FirstSteps {
                        width: Math.min(parent.width, 640)
                        visible: root.empty && !hidden
                        app: root.app
                    }
                }
            }

            Loader {
                width: parent.width
                active: !root.twoZone && !root.empty
                visible: active
                sourceComponent: agenda
            }
        }
    }

    Pane {
        id: rail
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: root.railWidth
        visible: root.twoZone
        contentHeight: railAgenda.y + railAgenda.height + 10

        Loader {
            id: railAgenda
            x: 20
            y: Tokens.topBarHeight + 24
            width: rail.width - 40
            active: root.twoZone
            sourceComponent: agenda
        }
    }

    Component {
        id: agenda

        UpcomingAgenda {
            library: root.library
            onActivated: slug => root.activated(slug)
            onOpenSchedule: root.openSchedule()
            onMenuRequested: (work, anchor) => menu.openFor(root.workOf(work), anchor)
        }
    }

    TabsScrim {
        x: -root.leftZone
        width: parent.width + root.leftZone
        veil: Math.max(page.veil, rail.visible ? rail.veil : 0)
    }

    // What WorkMenu takes, from a card's model or the agenda's. About its episode is one still to
    // download, and one of the agenda once out.
    function workOf(item) {
        const out = item.state === "aired" || item.state === "finale"
        return { slug: item.slug, title: item.title, posterUrl: item.posterUrl,
                 episode: out ? item.episodeNumber : item.action === "download" ? item.episode : -1 }
    }
}
