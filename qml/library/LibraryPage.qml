pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// Steam-style library: the list on the left; on the right, the home by task when nothing is
// selected, the list as a grid, or the selected anime or franchise.
Item {
    id: page

    required property AppController app
    property string selected
    property var selectedGroup: 0
    // The right pane shows the list as posters.
    property bool showGrid: false
    // Or what was watched, by this part of it: "history", "statistics" or "year".
    property bool showHistory: false
    property string historyTab: "history"
    // Or the playlist.
    property bool showPlaylist: false
    // The list goes down from the tabs and the art of the page beside it may reach under both.
    readonly property bool underTabs: true

    signal browseCatalog()
    signal searchCatalog(string text)
    // Esc on a page: the window goes back as its ← does.
    signal back()
    signal openSchedule()
    signal openGenre(string slug)

    // The franchise of the anime on view in the library, or null. Read again when the library changes.
    readonly property var animeFranchise: {
        const franchise = app.library.total >= 0 ? app.library.franchiseStep(selected) : ({})
        return franchise.id ? { text: franchise.title, go: () => page.openFranchise(franchise.id) } : null
    }

    // Why the list filter leaves nothing: what it asks for, and "solo en disco" when it is that.
    readonly property string emptyText: {
        const library = app.library
        if (library.archivedOnly && library.search !== "")
            return "Nada en el Archivo coincide con «" + library.search + "»"
        if (library.archivedOnly)
            return library.total === 0 ? "El Archivo está vacío" : "Ningún anime del Archivo en disco"
        if (library.filter === LibraryModel.ToWatch)
            return "Nada sin ver en disco"
        if (library.onDiskOnly)
            return library.filter === LibraryModel.All ? "Ningún anime en disco"
                   : "Ningún anime de «" + list.filterNames[library.filter] + "» en disco"
        return ({
            [LibraryModel.Watching]: "No estás viendo ningún anime",
            [LibraryModel.Airing]: "Ningún anime en emisión",
            [LibraryModel.NotStarted]: "Ningún anime sin empezar",
            [LibraryModel.Watched]: "Ningún anime visto",
            [LibraryModel.Favorites]: "Ningún favorito",
            [LibraryModel.WatchLater]: "Nada en Ver más tarde"
        })[library.filter] ?? ""
    }

    // The list comes back as it was left; the model corrects an unknown value. INI settings
    // come back as text.
    Component.onCompleted: {
        app.library.filter = Number(app.settings.value("library/filter", 0)) || 0
        app.library.onDiskOnly = String(app.settings.value("library/onDiskOnly", false)) === "true"
        app.library.grouped = String(app.settings.value("library/grouped", true)) === "true"
        // Read before the order is set, which is saved the right way round again.
        const reversed = String(app.settings.value("library/orderReversed", false)) === "true"
        app.library.order = Number(app.settings.value("library/order", 0)) || 0
        app.library.reversed = reversed
    }
    Connections {
        target: page.app.library
        function onFilterChanged() {
            page.app.settings.setValue("library/grouped", page.app.library.grouped)
            // The Archivo opens whole: the filter that comes back is the library's.
            if (page.app.library.archivedOnly)
                return
            // As a number: the enum itself reads back as nothing when the settings are rewritten
            // before its type is known, and the filter was lost.
            page.app.settings.setValue("library/filter", Number(page.app.library.filter))
            page.app.settings.setValue("library/onDiskOnly", page.app.library.onDiskOnly)
        }
        function onOrderChanged() {
            page.app.settings.setValue("library/order", Number(page.app.library.order))
            page.app.settings.setValue("library/orderReversed", page.app.library.reversed)
        }
    }

    // Something floats over the foot of the page.
    readonly property bool selectionBarVisible: beside.pane === 3 && (gridPane.item as LibraryGrid)?.selecting === true
                                                || beside.pane === 1 && animePage?.selecting === true
    readonly property AnimePage animePage: animePane.item as AnimePage
    readonly property FranchisePage franchisePage: franchisePane.item as FranchisePage

    // An anime's page. Unless `quiet` (the list's arrows, ← and →), the keyboard goes to its title,
    // framed when the keyboard opened it.
    function select(slug, quiet) {
        const reason = ApplicationWindow.window ? ApplicationWindow.window.openingReason()
                                                : InputModality.reason
        // In this order the pane goes straight to it.
        selected = slug
        showGrid = false
        showHistory = false
        showPlaylist = false
        selectedGroup = 0
        if (!slug)
            return
        app.openLibraryAnime(slug)
        if (!quiet)
            animePage.focusTitle(reason)
    }

    // The home is the library's: the Archivo is left for it.
    function home() {
        app.library.archivedOnly = false
        select("")
    }
    function openFranchise(id, quiet) {
        const reason = ApplicationWindow.window ? ApplicationWindow.window.openingReason()
                                                : InputModality.reason
        selectedGroup = id
        showGrid = false
        showHistory = false
        showPlaylist = false
        selected = ""
        app.library.openFranchise(id)
        if (!quiet)
            franchisePage.focusTitle(reason)
    }

    function openHistory(tab) {
        select("")
        historyTab = tab
        showHistory = true
    }
    function openPlaylist(quiet) {
        const reason = ApplicationWindow.window ? ApplicationWindow.window.openingReason()
                                                : InputModality.reason
        select("")
        showPlaylist = true
        if (!quiet)
            (playlistPane.item as PlaylistPage).enter(reason)
    }
    // From a line of the history or of the playlist: the anime, at that episode when it is about one.
    function openEpisode(slug, episode) {
        if (!app.library.contains(slug)) {
            ApplicationWindow.window.openAnime(slug)
            return
        }
        select(slug)
        if (episode >= 0)
            animePage.showEpisode(episode)
    }

    // The title of the page on view, if it has one: where → takes the keyboard.
    function focusTitle(reason) {
        if (selectedGroup)
            franchisePage.focusTitle(reason)
        else if (selected)
            animePage.focusTitle(reason)
    }

    // What is on view beside the list.
    function besideItem() { return Array.from(beside.children).find(place => place.shown)?.item ?? null }

    function focusSearch() {
        if (list.visible)
            list.focusSearch()
    }

    // Where it is, for the window's back and forward: an anime, a franchise, the grid, a part of
    // the history or home; in the library or in its Archivo.
    function location() {
        return { slug: selected, group: selectedGroup, grid: showGrid,
                 history: showHistory ? historyTab : "", playlist: showPlaylist, archive: app.library.archivedOnly }
    }
    function restore(place) {
        app.library.archivedOnly = place.archive
        if (place.group && app.library.franchiseTitle(place.group, place.archive) !== "")
            openFranchise(place.group, true)
        else
            select(place.slug, true)
        showGrid = place.grid
        if (place.history)
            openHistory(place.history)
        if (place.playlist)
            openPlaylist(true)
    }

    SplitView {
        id: split
        anchors.fill: parent
        orientation: Qt.Horizontal
        lineStart: Tokens.topBarHeight

        LibraryList {
            id: list
            // Over the page beside it.
            z: 1
            // As it was dragged; until then, narrower in a narrow window. Versions up to 0.7 saved
            // their own 300 without being asked.
            readonly property int chosen: page.app.settings.value("library/listWidth", 300)
            // At the first start there is nothing in it, and the home has the whole width to say
            // where to begin.
            visible: !(page.app.library.unused && beside.pane === 0)
            SplitView.preferredWidth: chosen !== 300 ? chosen : page.width >= 1100 ? 288 : 248
            SplitView.minimumWidth: 240
            SplitView.maximumWidth: 480
            app: page.app
            selectedSlug: page.selected
            selectedGroup: page.selectedGroup
            homeShown: !page.selected && !page.selectedGroup && !page.showGrid
                       && !page.showHistory && !page.showPlaylist && !page.app.library.archivedOnly
            // Under the Archivo too, which gives it back.
            gridShown: page.showGrid
            historyShown: page.showHistory
            emptyText: page.emptyText
            onHomeRequested: page.home()
            // Left, it leads back to the posters it was opened from.
            onArchiveRequested: {
                const grid = page.showGrid
                page.app.library.archivedOnly = true
                page.select("")
                page.showGrid = grid
            }
            onGridRequested: {
                page.app.library.archivedOnly = false
                page.select("")
                page.showGrid = true
            }
            onHistoryRequested: page.openHistory(page.historyTab)
            onActivated: (slug, quiet) => page.select(slug, quiet)
            onFranchiseActivated: (id, quiet) => page.openFranchise(id, quiet)
            // Its own page has nothing more to say of it; any other stays.
            onRemoved: slug => {
                if (page.selected === slug)
                    page.select("")
            }
            onFranchiseRemoved: id => {
                if (page.selectedGroup === id)
                    page.select("")
            }
            onSearchCatalog: text => page.searchCatalog(text)
            onWidthChanged: if (split.resizing) page.app.settings.setValue("library/listWidth", Math.round(width))
        }

        Item {
            id: beside
            SplitView.fillWidth: true
            SplitView.minimumWidth: 480
            // The archive shows itself beside the list: the home and its agenda are the library's.
            readonly property int pane: page.selectedGroup ? 2 : page.selected ? 1
                                        : page.showPlaylist ? 5 : page.showHistory ? 4
                                        : page.showGrid || page.app.library.archivedOnly ? 3 : 0

            LazyPage {
                shown: beside.pane === 0
                sourceComponent: LibraryHome {
                    app: page.app
                    onActivated: slug => page.select(slug)
                    onEpisodeActivated: (slug, number) => page.openEpisode(slug, number)
                    onPlaylistRequested: page.openPlaylist()
                    onBrowseCatalog: page.browseCatalog()
                    onOpenSchedule: page.openSchedule()
                }
            }
            LazyPage {
                id: animePane
                shown: beside.pane === 1
                sourceComponent: AnimePage {
                    view: page.app.libraryAnime
                    home: ({ text: "Biblioteca", go: () => page.select("") })
                    franchise: page.animeFranchise
                    onBack: page.back()
                    onGenreSelected: slug => page.openGenre(slug)
                }
            }
            LazyPage {
                id: franchisePane
                shown: beside.pane === 2
                sourceComponent: FranchisePage {
                    app: page.app
                    home: ({ text: "Biblioteca", go: () => page.select("") })
                    onActivated: slug => page.select(slug)
                    onBack: page.back()
                    onRemoved: page.select("")
                }
            }
            LazyPage {
                id: gridPane
                shown: beside.pane === 3
                sourceComponent: LibraryGrid {
                    app: page.app
                    emptyText: page.emptyText
                    onActivated: slug => page.select(slug)
                    onFranchiseActivated: id => page.openFranchise(id)
                    onBrowseCatalog: page.browseCatalog()
                    onRemoveRequested: (slugs, title) => gridRemoval.show(slugs, title, page.app.library.archivedOnly)
                    onCreateFranchiseRequested: (slugs, title) => createGroup.askFor(slugs, title)
                }
            }
            LazyPage {
                shown: beside.pane === 4
                sourceComponent: HistoryPage {
                    app: page.app
                    tab: page.historyTab
                    leftZone: list.visible ? list.width : 0
                    onTabRequested: tab => page.historyTab = tab
                    onOpened: (slug, episode) => page.openEpisode(slug, episode)
                }
            }
            LazyPage {
                id: playlistPane
                shown: beside.pane === 5
                sourceComponent: PlaylistPage {
                    app: page.app
                    onHomeRequested: page.home()
                    onBack: page.back()
                    onOpened: (slug, number) => page.openEpisode(slug, number)
                }
            }
            // What is on disk is looked at again as it comes into view.
            Binding {
                target: page.app.upNext
                property: "active"
                value: page.visible && (beside.pane === 0 || beside.pane === 5)
            }
        }
    }

    // What is asked for several works at once, from the grid, which stays where it is.
    LibraryRemovalDialog {
        id: gridRemoval
        model: page.app.library
    }
    CreateFranchiseDialog {
        id: createGroup
        model: page.app.library
        onCreated: id => page.openFranchise(id)
    }
}
