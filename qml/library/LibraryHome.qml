pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The library's home in two zones: on the left what it goes on with, over its art, then what is to
// watch, to download and what follows what was seen; on the right the week's agenda, under all that
// where the window is narrow. With little of its own, what others follow too; with nothing, first of
// all where to begin.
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
    // A shelf at most of its own: the rest of the page would be empty.
    readonly property bool sparse: !empty && [app.upNext.count, library.readyShelf.count, library.downloadShelf.count,
                                              library.nextShelf.count].filter(count => count > 0).length < 2
    // The steps stand for the empty library, until they are put away.
    readonly property bool guided: empty && !library.unreadable && steps.item !== null
                                   && !(steps.item as FirstSteps).hidden
    readonly property bool twoZone: width >= 840 && !empty
    readonly property int railWidth: width >= 1000 ? 320 : 288
    readonly property bool hasBanner: !Tokens.contrast && String(library.featured.backdropUrl ?? "") !== ""
    readonly property bool showOffline: library.scheduleSince !== ""
    readonly property bool showStale: library.scheduleStale && !showOffline
    readonly property bool hasNotice: showOffline || showStale
    // Cinematic with wide art, keeping «Para ver» whole under it; tight with only a poster.
    readonly property int bannerHeight: Math.round(Math.max(lead.implicitHeight + Tokens.topBarHeight + 48,
                                                            Math.min(height * 0.36, 340)))
    readonly property real noticeSpace: showOffline ? offlineNotice.implicitHeight + leadSection.spacing
                                        : showStale ? staleNotice.implicitHeight + leadSection.spacing : 0
    readonly property int leadHeight: !hasBanner ? lead.implicitHeight
                                      : Math.max(lead.implicitHeight,
                                                 bannerHeight - content.topPadding - Math.round(noticeSpace))
    readonly property real leadBottom: content.topPadding + leadSection.height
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
        WheelScroll {}
    }

    // It goes with the page, fading: the rows come up over the plain canvas.
    Backdrop {
        x: -root.leftZone
        y: -page.contentY
        width: parent.width + root.leftZone
        height: root.leadBottom + 40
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
            topPadding: root.led && root.hasBanner && !root.hasNotice ? 0
                        : Tokens.topBarHeight + (!root.led && root.guided && !root.hasNotice ? 48 : 24)
            bottomPadding: Theme.section
            spacing: 30

            Column {
                id: leadSection
                width: parent.width
                spacing: 20
                visible: root.led || root.hasNotice

                OfflineNotice {
                    id: offlineNotice
                    visible: root.showOffline
                    width: parent.width
                    since: root.library.scheduleSince
                    busy: root.library.scheduleRefreshing
                    onActed: root.library.retrySchedule()
                }
                // There is connection, but AnimeHub itself could not bring it up to date.
                Notice {
                    id: staleNotice
                    visible: root.showStale
                    width: parent.width
                    text: "El horario no está al día: puede faltar lo más reciente."
                    action: "Reintentar"
                    busy: root.library.scheduleRefreshing
                    onActed: root.library.retrySchedule()
                }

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
            }

            // Once made it stays: the anime of the files found join the library while its question
            // is still open.
            Loader {
                id: steps
                readonly property bool wanted: root.empty && !root.library.unreadable
                anchors.horizontalCenter: parent.horizontalCenter
                width: parent.width < 840 ? parent.width : 720
                active: false
                onWantedChanged: if (wanted) active = true
                visible: root.guided
                sourceComponent: FirstSteps {
                    app: root.app
                    onBrowseCatalog: root.browseCatalog()
                }
            }

            EmptyState {
                visible: root.library.unreadable || (root.empty && !root.guided) || root.idle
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
                tileBelow: 3
                onReachedStart: if (root.led && !playlist.visible) lead.forceFocus(Qt.BacktabFocusReason)

                card: PosterCard {
                    id: watch

                    required property var model
                    required property int index

                    width: ListView.view ? ListView.view.cardWidth : implicitWidth // qmllint disable missing-property
                    focusPolicy: Qt.ClickFocus
                    text: model.title
                    caption: model.caption
                    brief: model.brief
                    posterUrl: model.posterUrl
                    progress: model.progress
                    fresh: model.fresh
                    quickAction: "play"
                    quickAtRest: true
                    quickName: model.actionText
                    onClicked: root.activated(model.slug)
                    onActed: root.app.continueWatching(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), watch)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(watch.model), null)
                    }
                }
                tile: WideTile {
                    id: wide

                    required property var model
                    required property int index

                    poster: true
                    text: model.title
                    caption: model.caption
                    brief: model.brief
                    pictureUrl: model.posterUrl
                    progress: model.progress
                    fresh: model.fresh
                    quickAction: "play"
                    quickName: model.actionText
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
                    brief: model.brief
                    posterUrl: model.posterUrl
                    fresh: model.fresh
                    quickAction: "download"
                    quickAtRest: true
                    onClicked: root.activated(model.slug)
                    onActed: root.library.downloadPendingOf(model.slug)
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
                    brief: model.brief
                    pictureUrl: model.posterUrl
                    fresh: model.fresh
                    quickAction: "download"
                    onClicked: root.activated(model.slug)
                    onActed: root.library.downloadPendingOf(model.slug)
                    Keys.onMenuPressed: menu.openFor(root.workOf(model), few)
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: menu.openFor(root.workOf(few.model), null)
                    }
                }

                Button {
                    id: all
                    readonly property string whole: Theme.downloadLabel(Theme.count(root.library.pendingCount) + " episodios")
                    // As much of it as leaves the title whole.
                    function fits(words) {
                        return all.leftPadding + all.icon.width + all.spacing + Math.ceil(measure.advanceWidth(words))
                               + all.rightPadding <= downloads.actionsRoom
                    }

                    visible: root.library.downloadCount > 1
                    text: [whole, Theme.downloadLabel(Theme.count(root.library.pendingCount))]
                          .concat(Theme.addsForLater ? "Añadir " + Theme.count(root.library.pendingCount) : []).find(words => fits(words))
                          ?? Theme.count(root.library.pendingCount)
                    Accessible.name: whole
                    ToolTip.visible: hovered && text !== whole
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: whole
                    icon.source: Theme.source(Theme.icon.download)
                    onClicked: root.library.downloadPending()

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
                    brief: model.brief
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
                readonly property bool wanted: (root.empty || root.sparse) && !root.library.unreadable

                width: parent.width
                // Once made it stays, out of sight: its cards may still be on their way.
                active: false
                onWantedChanged: if (wanted) active = true
                visible: wanted
                sourceComponent: HomeDiscovery {
                    app: root.app
                    airingToo: root.empty
                    onOpened: slug => root.openWork(slug)
                    onMenuRequested: (work, anchor) => menu.openFor(work, anchor)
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
