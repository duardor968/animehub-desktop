import QtQuick
import QtQuick.Layouts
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
    // The list goes down from the tabs and the art of the page beside it may reach under both.
    readonly property bool underTabs: true
    // Where the anime on view was opened from: "library", "history", "schedule", or "downloads".
    property string from: "library"

    signal browseCatalog()
    signal searchCatalog(string text)
    signal actionFailed(string text)
    // Esc on a page: the window goes back as its ← does.
    signal back()
    signal showDownloads()
    signal openSchedule()
    signal openGenre(string slug)

    // The breadcrumb over an anime: the place it was opened from, and its franchise in the
    // library. Read again when the library changes.
    readonly property var animeSteps: {
        if (from === "downloads")
            return [{ text: "Descargas", go: () => page.showDownloads() }]
        if (from === "schedule")
            return [{ text: "Horario", go: () => page.openSchedule() }]
        if (from === "history")
            return [{ text: "Historial", go: () => page.openHistory(page.historyTab) }]
        const steps = [{ text: "Biblioteca", go: () => page.select("") }]
        const franchise = app.library.total >= 0 ? app.library.franchiseStep(selected) : ({})
        if (franchise.id)
            steps.push({ text: franchise.title, go: () => page.openFranchise(franchise.id) })
        return steps
    }

    // Why the list filter leaves nothing, by filter.
    readonly property string emptyText: app.library.archivedOnly ? "El Archivo está vacío" : ({
        [LibraryModel.ToWatch]: "Nada sin ver en disco",
        [LibraryModel.Watching]: "No estás viendo ningún anime",
        [LibraryModel.Airing]: "Ningún anime en emisión",
        [LibraryModel.NotStarted]: "Ningún anime sin empezar",
        [LibraryModel.Watched]: "Ningún anime visto",
        [LibraryModel.Favorites]: "Ningún favorito",
        [LibraryModel.WatchLater]: "Nada en Ver más tarde"
    })[app.library.filter] ?? (app.library.onDiskOnly ? "Ningún anime en disco" : "")

    // The list comes back as it was left; the model corrects an unknown value. INI settings
    // come back as text.
    Component.onCompleted: {
        app.library.filter = Number(app.settings.value("library/filter", 0)) || 0
        app.library.onDiskOnly = String(app.settings.value("library/onDiskOnly", false)) === "true"
        app.library.grouped = String(app.settings.value("library/grouped", true)) === "true"
        app.library.order = Number(app.settings.value("library/order", 0)) || 0
    }
    Connections {
        target: page.app.library
        function onFilterChanged() {
            // As a number: the enum itself reads back as nothing when the settings are rewritten
            // before its type is known, and the filter was lost.
            page.app.settings.setValue("library/filter", Number(page.app.library.filter))
            page.app.settings.setValue("library/onDiskOnly", page.app.library.onDiskOnly)
            page.app.settings.setValue("library/grouped", page.app.library.grouped)
        }
        function onOrderChanged() {
            page.app.settings.setValue("library/order", Number(page.app.library.order))
        }
    }

    // Something floats over the foot of the page.
    readonly property bool selectionBarVisible: beside.pane === 3 && (gridPane.item as LibraryGrid)?.selecting === true
    readonly property AnimePage animePage: animePane.item as AnimePage
    readonly property FranchisePage franchisePage: franchisePane.item as FranchisePage

    // An anime's page, opened from `origin` ("library" unless said). Unless `quiet` (the list's
    // arrows, ← and →), the keyboard goes to its title, framed when the keyboard opened it.
    function select(slug, origin, quiet) {
        const reason = ApplicationWindow.window ? ApplicationWindow.window.openingReason()
                                                : InputModality.reason
        // In this order the pane goes straight to it.
        from = origin || "library"
        selected = slug
        showGrid = false
        showHistory = false
        selectedGroup = 0
        if (!slug)
            return
        app.openLibraryAnime(slug)
        if (!quiet)
            animePage.focusTitle(reason)
    }

    function openFranchise(id, quiet) {
        const reason = ApplicationWindow.window ? ApplicationWindow.window.openingReason()
                                                : InputModality.reason
        selectedGroup = id
        showGrid = false
        showHistory = false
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
    // From a line of it: the anime, at that episode when it is about one.
    function openWatched(slug, episode) {
        if (!app.library.contains(slug)) {
            ApplicationWindow.window.openAnime(slug)
            return
        }
        select(slug, "history")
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

    function focusSearch() { list.focusSearch() }

    // Where it is, for the window's back and forward: an anime, a franchise, the grid, a part of
    // the history or home.
    function location() {
        return { slug: selected, group: selectedGroup, grid: showGrid, from: from,
                 history: showHistory ? historyTab : "" }
    }
    function restore(place) {
        if (place.group)
            openFranchise(place.group, true)
        else
            select(place.slug, place.from, true)
        showGrid = place.grid
        if (place.history)
            openHistory(place.history)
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
            SplitView.preferredWidth: chosen !== 300 ? chosen : page.width >= 1100 ? 288 : 248
            SplitView.minimumWidth: 240
            SplitView.maximumWidth: 480
            model: page.app.library
            selectedSlug: page.selected
            selectedGroup: page.selectedGroup
            homeShown: !page.selected && !page.selectedGroup && !page.showGrid
                       && !page.showHistory && !page.app.library.archivedOnly
            gridShown: page.showGrid
            historyShown: page.showHistory
            emptyText: page.emptyText
            // The home is the library's: the archive is left for it.
            onHomeRequested: {
                page.app.library.archivedOnly = false
                page.select("")
            }
            onArchiveRequested: {
                page.app.library.archivedOnly = true
                page.select("")
            }
            onGridRequested: {
                page.select("")
                page.showGrid = true
            }
            onHistoryRequested: page.openHistory(page.historyTab)
            onActivated: (slug, quiet) => page.select(slug, "library", quiet)
            onFranchiseActivated: (id, quiet) => page.openFranchise(id, quiet)
            onActionFailed: text => page.actionFailed(text)
            onRemoveRequested: (slug, title) => removal.show([slug], title, page.app.library.archivedOnly)
            onCreateFranchiseRequested: (slug, title) => createGroup.askFor([slug], title)
            onSearchCatalog: text => page.searchCatalog(text)
            onWidthChanged: if (split.resizing) page.app.settings.setValue("library/listWidth", Math.round(width))
        }

        Item {
            id: beside
            SplitView.fillWidth: true
            SplitView.minimumWidth: 480
            // The archive shows itself beside the list: the home and its agenda are the library's.
            readonly property int pane: page.selectedGroup ? 2 : page.selected ? 1
                                        : page.showHistory ? 4 : page.showGrid || page.app.library.archivedOnly ? 3 : 0

            LazyPage {
                shown: beside.pane === 0
                sourceComponent: LibraryHome {
                    app: page.app
                    onActivated: slug => page.select(slug)
                    onBrowseCatalog: page.browseCatalog()
                    onOpenSchedule: page.openSchedule()
                }
            }
            LazyPage {
                id: animePane
                shown: beside.pane === 1
                sourceComponent: AnimePage {
                    view: page.app.libraryAnime
                    steps: page.animeSteps
                    onBack: page.back()
                    onGenreSelected: slug => page.openGenre(slug)
                }
            }
            LazyPage {
                id: franchisePane
                shown: beside.pane === 2
                sourceComponent: FranchisePage {
                    app: page.app
                    steps: [{ text: "Biblioteca", go: () => page.select("") }]
                    onActivated: slug => page.select(slug)
                    onBack: page.back()
                    onRemoveRequested: (slugs, title) => removal.show(slugs, title, page.app.library.archivedOnly)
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
                    leftZone: list.width
                    onTabRequested: tab => page.historyTab = tab
                    onOpened: (slug, episode) => page.openWatched(slug, episode)
                }
            }
        }
    }

    LibraryRemovalDialog {
        id: removal
        model: page.app.library
        onCompleted: page.select("")
    }
    // Asked from the grid, which stays where it is.
    LibraryRemovalDialog {
        id: gridRemoval
        model: page.app.library
    }
    ModalDialog {
        id: createGroup
        objectName: "createFranchiseDialog"
        property var slugs: []
        property string failure: ""
        width: 480
        title: "Crear franquicia"
        function askFor(works, name) {
            slugs = works
            groupTitle.text = name
            open()
        }
        function submit() {
            if (!groupTitle.text.trim().length) return
            if (page.app.library.createFranchise(groupTitle.text, slugs)) {
                page.openFranchise(page.app.library.franchise.id)
                close()
            } else {
                failure = page.app.library.error
            }
        }
        // The title of a single anime is a suggestion: typing replaces it.
        onAboutToShow: {
            failure = ""
            groupTitle.forceActiveFocus(InputModality.reason)
            groupTitle.selectAll()
        }
        ColumnLayout {
            width: 432
            spacing: 12
            TextField {
                id: groupTitle
                objectName: "createFranchiseTitle"
                Layout.fillWidth: true
                placeholderText: "Nombre de la franquicia"
                Accessible.name: "Nombre de la franquicia"
                onAccepted: createGroup.submit()
            }
            RowLayout {
                Layout.fillWidth: true
                visible: createGroup.failure !== ""
                spacing: 6

                Glyph {
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: 2
                    glyph: Theme.icon.warning
                    size: 13
                    color: Tokens.danger
                }

                Label {
                    Layout.fillWidth: true
                    text: createGroup.failure
                    wrapMode: Text.Wrap
                    color: Tokens.danger
                    font.pixelSize: Tokens.metaSize
                }
            }
        }
        footer: DialogButtonBox {
            defaultButton: createButton
            Button {
                id: createButton
                objectName: "createFranchiseConfirm"
                text: "Crear franquicia"
                enabled: groupTitle.text.trim().length > 0
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: createGroup.submit()
            }
            Button {
                text: "Cancelar"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
    }
}
