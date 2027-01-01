import QtQuick
import AnimeHub
import AnimeHub.Controls

ApplicationWindow {
    id: window

    required property AppController app
    property bool smokeHidden: false

    function showPage(index) {
        tabs.currentIndex = index
    }
    // Once it is known which page it opens on.
    property bool placed: false
    // The pages, each there from the first time it is on view and kept as it was left.
    readonly property LibraryPage libraryPage: libraryPlace.item as LibraryPage
    readonly property CatalogPage catalogPage: catalogPlace.item as CatalogPage
    readonly property DownloadsPage downloadsPage: downloadsPlace.item as DownloadsPage

    // The art on view (Backdrop.qml): the page that opens goes on from it.
    property Backdrop artOnView: null

    // Where the user has been, for ← and → as in Steam: the tab and what it showed. A new place
    // drops the places ahead of the current one, as a browser does.
    property var history: []
    property int historyIndex: -1
    property bool travelling: false
    // True while openAnime() is switching to Catálogo for a specific anime, so tab-switch smart
    // re-entry does not pop CatalogPage beforehand.
    property bool openingCatalogAnime: false
    // What had the keyboard in each place when it was left, to give it back on returning:
    // {item, reason} by history index.
    property var focusAt: ({})
    // What had it when something opened a new place, until that place is recorded.
    property var leaving: null
    function here() {
        const inCatalogAnime = catalogPage !== null && catalogPage.depth > 1
        return { page: tabs.currentIndex,
                 library: libraryPage?.location() ?? { slug: "", group: 0, grid: false, history: "", playlist: false,
                                                       archive: false },
                 catalog: inCatalogAnime ? app.catalogAnime.slug : "",
                 catalogExternal: inCatalogAnime && catalogPage.externalEntry }
    }
    function remember() {
        if (travelling)
            return
        const now = here()
        if (historyIndex >= 0 && JSON.stringify(history[historyIndex]) === JSON.stringify(now)) {
            leaving = null
            return
        }
        if (leaving && historyIndex >= 0)
            focusAt[historyIndex] = leaving
        leaving = null
        history = history.slice(0, historyIndex + 1).concat([now])
        historyIndex = history.length - 1
    }
    // The next place that way: past what is empty by now (a franchise taken out of the library, the
    // playlist or the Archivo with nothing left in it) and past the one on view. -1, none.
    function placeAt(step) {
        const now = JSON.stringify(history[historyIndex])
        for (let index = historyIndex + step; index >= 0 && index < history.length; index += step) {
            if (stands(history[index]) && JSON.stringify(history[index]) !== now)
                return index
        }
        return -1
    }
    function stands(place) {
        const library = place.library
        if (place.page !== 0 || library.slug || library.history)
            return true
        if (library.playlist)
            return app.upNext.count > 0
        return library.group ? app.library.franchiseTitle(library.group, library.archive) !== ""
                             : !library.archive || app.library.archivedCount > 0
    }
    // Where ← goes, by its name, for a page to say it: {text, catalogHome, go}. Null with nowhere to go back to.
    readonly property var origin: {
        const index = app.library.total >= 0 ? placeAt(-1) : -1 // again as the library changes
        const place = index >= 0 ? history[index] : null
        const name = place ? nameOf(place) : ""
        return name !== "" ? { text: name, catalogHome: place.page === 1 && !place.catalog,
                               go: () => window.travel(-1) } : null
    }
    function nameOf(place) {
        const library = place.library
        switch (place.page) {
        case 0:
            return library.group ? app.library.franchiseTitle(library.group, library.archive)
                 : library.slug ? app.libraryAnime.titleOf(library.slug)
                 : library.history ? "Historial" : library.playlist ? "Lista de reproducción"
                 : library.archive ? "Archivo"
                 : library.grid ? "Animes" : "Inicio"
        case 1:
            return place.catalog ? app.catalogAnime.titleOf(place.catalog) : "Catálogo"
        case 2:
            return "Horario"
        case 3:
            return "Descargas"
        }
        return ""
    }
    function travel(step) {
        const index = placeAt(step)
        if (index < 0)
            return
        const reason = openingReason()
        focusAt[historyIndex] = { item: activeFocusItem }
        travelling = true
        const place = history[index]
        const sameTab = tabs.currentIndex === place.page
        tabs.currentIndex = place.page
        libraryPage?.restore(place.library)
        if (place.catalog)
            catalogPage?.openWork(place.catalog, true, Boolean(place.catalogExternal))
        else
            catalogPage?.home(!sameTab)
        historyIndex = index
        travelling = false
        arrive(index, reason)
    }
    // The keyboard back where it was in that place; else on the title of the page there.
    function arrive(index, reason) {
        const last = focusAt[index]
        try {
            if (last && last.item && last.item.visible) {
                last.item.forceActiveFocus(reason)
                return
            }
        } catch (gone) {
            // The item went with its page.
        }
        if (tabs.currentIndex === 0)
            libraryPage.focusTitle(reason)
        else if (tabs.currentIndex === 1)
            catalogPage.focusTitle(reason)
    }
    // Esc: back where the user was; at the first place, up to the tab's start.
    function goBack() {
        if (placeAt(-1) >= 0)
            travel(-1)
        else if (tabs.currentIndex === 0)
            libraryPage.home()
        else if (tabs.currentIndex === 1)
            catalogPage.home()
    }
    // How a place is being opened, and what had the keyboard: the new page shows its focus frame
    // only while the keyboard is in use (InputModality).
    function openingReason() {
        const item = activeFocusItem
        if (!travelling && !leaving && item) {
            leaving = { item: item }
            rememberLater.restart()
        }
        return InputModality.reason
    }
    // The keyboard from what goes out of view to the tab of the page there, until something in it
    // asks for it.
    function takeKeyboard() {
        tabs.itemAt(tabs.currentIndex).forceActiveFocus(openingReason())
    }
    // The keyboard in the page that was asked for by its name (Ctrl+K), where it says (`enter`) or at the
    // first thing in it, unless it is in there already.
    function enterPage() {
        const place = [libraryPlace, catalogPlace, schedulePlace, downloadsPlace][tabs.currentIndex]
        const page = tabs.currentIndex === 0 ? libraryPage.besideItem() : place.item
        const holds = item => {
            while (item && item !== page)
                item = item.parent
            return item === page
        }
        if (!page || activeFocusItem?.visible && holds(activeFocusItem))
            return
        const first = page.nextItemInFocusChain(true)
        if (page.enter)
            page.enter(InputModality.reason)
        else if (first && holds(first))
            first.forceActiveFocus(InputModality.reason)
    }
    // Places change after the click that changes them: one record per move, not per property.
    Timer {
        id: rememberLater
        interval: 0
        onTriggered: window.remember()
    }

    // An anime's page: in the library if it is there, otherwise in the catalog.
    function openAnime(slug) {
        if (app.library.contains(slug)) {
            showPage(0)
            libraryPage.select(slug)
        } else {
            const fromOutside = tabs.currentIndex !== 1
                                || (catalogPage !== null && catalogPage.depth > 1 && catalogPage.externalEntry)
            openingCatalogAnime = true
            showPage(1)
            openingCatalogAnime = false
            catalogPage.openWork(slug, false, fromOutside)
        }
    }

    // A franchise's page, from wherever it was made.
    function openFranchise(id) {
        showPage(0)
        libraryPage.openFranchise(id)
    }

    function openCatalogGenre(slug) {
        showPage(1)
        catalogPage.filterByGenre(slug)
    }

    function searchCatalog(text) {
        showPage(1)
        catalogPage.search(text)
    }

    function focusSearch() {
        if (tabs.currentIndex === 1) {
            catalogPage.focusSearch()
        } else {
            showPage(0)
            libraryPage.focusSearch()
        }
    }

    width: app.settings.value("window/width", 1280)
    height: app.settings.value("window/height", 820)
    minimumWidth: 820
    minimumHeight: 600
    // main() supplies visibility; construction itself never exposes a native window.
    visible: false
    title: "AnimeHub"

    // Post-update version deferred while started hidden in the tray so the toast/dialog is seen.
    property string pendingPostUpdateVersion: ""
    function deliverPostUpdate(version) {
        if (!version)
            return
        if (window.app.settings.autoOpenReleaseNotes) {
            changelog().open()
        } else {
            toast.show("AnimeHub se ha actualizado a " + version, false, "Ver novedades",
                       () => changelog().open())
        }
    }
    onVisibleChanged: {
        if (visible && pendingPostUpdateVersion !== "") {
            const v = pendingPostUpdateVersion
            pendingPostUpdateVersion = ""
            deliverPostUpdate(v)
        }
    }

    // Open modal dialogs. Their veil covers the content, not the native title bar, which is
    // darkened by the same amount.
    property int modalLayers: 0
    readonly property color dimming: Qt.rgba(0, 0, 0, 1 - Math.pow(1 - Tokens.veil.a, modalLayers))
    readonly property color titleBarColor: Qt.tint(Tokens.canvas, dimming)
    readonly property color titleBarInk: Qt.tint(Tokens.ink, dimming)
    onTitleBarColorChanged: tintTitleBar()
    onTitleBarInkChanged: tintTitleBar()
    function tintTitleBar() { app.tintTitleBar(window, titleBarColor, titleBarInk) }

    Binding {
        target: Tokens
        property: "keyboardInUse"
        value: InputModality.keyboard
    }

    // On the screen, as far as this can know. The hidden window of a capture is looked at.
    readonly property bool shown: visible && visibility !== Window.Minimized
    Binding {
        target: Tokens
        property: "unseen"
        value: !window.shown && !window.smokeHidden
    }

    // INI settings come back as text.
    function showAsLeft() {
        if (smokeHidden)
            return
        if (String(app.settings.value("window/maximized", false)) === "true")
            showMaximized()
        else
            show()
    }

    Component.onCompleted: {
        // It opens on the page it was left on.
        const page = Number(app.settings.value("window/page", 0))
        tabs.currentIndex = page >= 0 && page <= 3 ? page : 0
        placed = true
        rememberLater.restart()
        tintTitleBar()
        // Started in the tray, it stays hidden until asked for.
        if (visible)
            showAsLeft()
    }

    onClosing: close => {
        app.settings.setValue("window/maximized", visibility === Window.Maximized)
        if (visibility !== Window.Maximized) {
            app.settings.setValue("window/width", width)
            app.settings.setValue("window/height", height)
        }
        if (app.quitting) {
            close.accepted = true
            return
        }
        close.accepted = false
        app.requestClose()
    }

    Connections {
        target: window.app
        function onShowRequested() {
            if (window.smokeHidden)
                return
            if (!window.visible)
                window.showAsLeft()
            window.raise()
            window.requestActivate()
        }
        function onHideRequested() { window.hide() }
        function onCloseDecisionNeeded() { closeDialog.open() }
        function onQuitDecisionNeeded() {
            quitDialog.ask("¿Salir de AnimeHub?", window.app.quitNote, "Salir", "Cancelar",
                           () => window.app.quit())
        }
        function onAnimeRequested(slug) { window.openAnime(slug) }
        function onPageRequested(page) {
            window.showPage(page)
            if (page === 0)
                libraryPage.home()
        }
    }

    // The tab of the page on view takes that page back to its start, as in Steam.
    component PageTab: TabButton {
        property bool wasChecked: false
        signal reselected()
        onPressed: wasChecked = checked
        onCheckedChanged: if (!checked) wasChecked = false
        onClicked: {
            if (wasChecked)
                reselected()
            wasChecked = false
        }
    }

    // The tabs lie over the page, which begins under them, or at the window's top when it says so
    // (`underTabs`, with TabsScrim over what scrolls there).
    TabBar {
        id: tabs
        z: 2
        x: 16
        y: 2
        width: Math.min(implicitWidth, parent.width - corner.width - x - 16)
        onCurrentIndexChanged: {
            // Re-entering Catálogo from another tab returns straight to the catalog grid when it
            // was left holding an anime opened from outside Catálogo.
            if (currentIndex === 1 && !window.travelling && !window.openingCatalogAnime
                && window.catalogPage?.externalEntry)
                window.catalogPage.home(true)
            window.app.settings.setValue("window/page", currentIndex)
            rememberLater.restart()
        }
        PageTab {
            text: "Biblioteca"
            onReselected: window.libraryPage.home()
        }
        PageTab {
            text: "Catálogo"
            onReselected: window.catalogPage.home()
        }
        PageTab { text: "Horario" }
        PageTab { text: "Descargas" }
    }

    Row {
        id: corner
        z: 2
        anchors.right: parent.right
        anchors.rightMargin: 10
        y: (Tokens.topBarHeight - height) / 2
        spacing: 6

        Button {
            id: updateHeaderPill
            objectName: "updateHeaderPill"
            visible: window.app.updater.pillVisible
            anchors.verticalCenter: parent.verticalCenter
            implicitHeight: 30
            leftPadding: 12
            rightPadding: 14
            font.pixelSize: Tokens.metaSize
            icon.width: 14
            icon.height: 14
            icon.source: Theme.source(window.app.updater.pillIcon)
            text: window.app.updater.pillLabel
            ToolTip.visible: (hovered || visualFocus) && window.app.updater.pillTooltip !== ""
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: window.app.updater.pillTooltip
            onClicked: window.app.updater.handlePillClick()
        }
        ToolButton {
            objectName: "searchButton"
            anchors.verticalCenter: parent.verticalCenter
            icon.source: Theme.source("e721")
            icon.color: Tokens.ink
            display: AbstractButton.IconOnly
            text: "Buscar (Ctrl+K)"
            Accessible.name: "Buscar"
            onClicked: window.everywhere().open()
        }
        ToolButton {
            id: settingsButton
            readonly property bool news: window.app.updater.hasUnreadReleaseNotes

            anchors.verticalCenter: parent.verticalCenter
            icon.source: Theme.source(Theme.icon.settings)
            icon.color: Tokens.ink
            display: AbstractButton.IconOnly
            text: news ? "Ajustes · Novedades" : "Ajustes (Ctrl+,)"
            Accessible.name: news ? "Ajustes, novedades sin leer" : "Ajustes"
            onClicked: window.settings().open()

            Rectangle {
                visible: settingsButton.news
                x: parent.width - 13
                y: 5
                width: 8
                height: 8
                radius: 4
                color: Tokens.accent
            }
        }
    }

    component Place: LazyPage {
        required property int index
        shown: window.placed && tabs.currentIndex === index
    }

    Place {
        id: libraryPlace
        index: 0
        sourceComponent: LibraryPage {
            objectName: "libraryPage"
            app: window.app
            onBrowseCatalog: window.showPage(1)
            onSearchCatalog: text => window.searchCatalog(text)
            onBack: window.goBack()
            onOpenSchedule: window.showPage(2)
            onSelectedChanged: rememberLater.restart()
            onSelectedGroupChanged: rememberLater.restart()
            onShowGridChanged: rememberLater.restart()
            onShowHistoryChanged: rememberLater.restart()
            onHistoryTabChanged: rememberLater.restart()
            onShowPlaylistChanged: rememberLater.restart()
            onOpenGenre: slug => window.openCatalogGenre(slug)
        }
    }
    Place {
        id: catalogPlace
        index: 1
        sourceComponent: CatalogPage {
            objectName: "catalogPage"
            app: window.app
            active: catalogPlace.shown
            onDepthChanged: rememberLater.restart()
            onExternalEntryChanged: rememberLater.restart()
            onBack: window.goBack()
        }
    }
    Place {
        id: schedulePlace
        index: 2
        sourceComponent: SchedulePage {
            objectName: "schedulePage"
            app: window.app
            active: schedulePlace.shown
            onOpenAnime: slug => window.openAnime(slug)
        }
    }
    Place {
        id: downloadsPlace
        index: 3
        sourceComponent: DownloadsPage {
            objectName: "downloadsPage"
            app: window.app
            onBrowseCatalog: window.showPage(1)
            onOpenAnime: slug => window.openAnime(slug)
        }
    }

    // The mouse's side buttons go back and forward, as in Explorer; other buttons pass through.
    MouseArea {
        anchors.fill: parent
        z: 100
        enabled: window.modalLayers === 0
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        onClicked: mouse => window.travel(mouse.button === Qt.BackButton ? -1 : 1)
    }

    footer: DownloadBar {
        id: downloadBar
        downloads: window.app.downloads
        visible: presence > 0 && tabs.currentIndex !== 3
        onVisibleChanged: if (!visible && activeFocus) window.takeKeyboard()
        onClicked: window.showPage(3)
    }

    Toast {
        id: toast
        onYielded: window.takeKeyboard()
        readonly property bool selectionBarVisible:
            (tabs.currentIndex === 0 && libraryPage?.selectionBarVisible === true)
            || (tabs.currentIndex === 1 && catalogPage?.selectionBarVisible === true)
            || (tabs.currentIndex === 3 && downloadsPage?.selectionBarVisible === true)
        // Over a dialog it goes to the top of the window: a dialog has its buttons at its foot.
        readonly property bool above: window.modalLayers > 0
        onAboveChanged: reappear()
        bottomInset: above ? (parent?.height ?? 0) - height - 8
                           : (downloadBar.visible ? downloadBar.height : 0) + (selectionBarVisible ? 68 : 0) + 24
    }

    Connections {
        target: window.app
        function onMessage(text, problem) {
            window.undoAnswered = true
            toast.show(text, problem)
        }
        // What was just asked for needs a disk that sleeps: what comes of it takes its place.
        function onDiskAwaited(waits) {
            const text = "Esperando al disco…"
            if (waits)
                toast.stay(text, false)
            else if (toast.staying && toast.text === text)
                toast.hide()
        }
        function onUndoDelayed() { window.declined() }
        function onUndone(text) { toast.show("Deshecho · " + text) }
        function onDiskOffered(text, file) {
            window.undoAnswered = true
            toast.show(text, true, "Usar este disco", () => window.app.downloads.useDiskOf(file))
        }
        function onPostUpdateReady(version) {
            if (!window.visible) {
                window.pendingPostUpdateVersion = version
                return
            }
            window.deliverPostUpdate(version)
        }
    }
    Connections {
        target: window.app.updater
        function onOpenAboutRequested() { window.settings().openAt("about") }
        function onRestartConfirmationRequested() { updateRestartDialog.open() }
    }
    // The last change that can be taken back, for Ctrl+Z: also once its notice has gone, or without
    // one. `lastLayers`: the dialogs it was made under, as long as they are there; from one of
    // those it is taken back too, and from any other it is not.
    property var lastChange: null // {model, text}
    property int lastLayers: 0
    onModalLayersChanged: lastLayers = Math.min(lastLayers, modalLayers)
    function changed(model, text) {
        if (lastChange && lastChange.model !== model && typeof lastChange.model.forgetUndo === "function")
            lastChange.model.forgetUndo()
        lastChange = { model: model, text: text }
        lastLayers = modalLayers
    }
    // From its notice, which is always of the last one.
    function takeBack(model) {
        lastChange = null
        if (downloadsPage && [app.downloads, app.downloads.requests, app.later.requests].includes(model))
            downloadsPage.takeBack(() => model.undo())
        else
            model.undo()
    }
    // The notice of a change that is no longer the last one.
    function withdraw() {
        if (toast.undoable)
            toast.hide()
    }
    // Nothing before it is taken back any more.
    function doneForGood() {
        if (lastChange && typeof lastChange.model.forgetUndo === "function")
            lastChange.model.forgetUndo()
        lastChange = null
        withdraw()
    }
    function undoLast() {
        const { model, text } = lastChange
        if (model === window.app.storage && model.busy)
            return // still moving what came before
        undoAnswered = false
        takeBack(model)
        // Almacenamiento tells what came back once it has.
        if (!undoAnswered && model !== window.app.storage)
            toast.show("Deshecho · " + text)
    }
    // The change being taken back has said how it went, or that nothing was left of it.
    property bool undoAnswered: false
    function declined() {
        undoAnswered = true
        withdraw()
    }

    // What waits for its disk to be undone has its notice whenever there is no other, apart from
    // the last change: until it is done, or given up.
    function sayUndoWaiting() {
        const text = app.undoWaiting
        if (text !== "" && (!toast.shown || (toast.staying && toast.actionText !== "" && toast.text !== text)))
            toast.stay(text, true, "Cancelar", () => app.giveUpUndoWaiting())
        else if (toast.staying && toast.actionText !== "" && text === "")
            toast.hide()
    }
    Connections {
        target: window.app
        function onUndoWaitingChanged() { window.sayUndoWaiting() }
    }
    Connections {
        target: toast
        function onShownChanged() { if (!toast.shown) Qt.callLater(window.sayUndoWaiting) }
    }

    // What a model tells the user: how something went, with the way to undo it or to open what was
    // added (watched, starred).
    component Voice: Connections {
        required property var model
        // Its page is in front and says it itself.
        property bool quiet: false

        target: model
        ignoreUnknownSignals: true
        function onMessage(text, problem) {
            window.undoAnswered = true
            if (!quiet)
                toast.show(text, problem)
        }
        function onUndoable(text) {
            const changed = model
            window.changed(changed, text)
            if (quiet)
                window.withdraw()
            else
                toast.show(text, false, "Deshacer", () => window.takeBack(changed))
        }
        function onQuietlyUndoable(text) {
            window.changed(model, text)
            window.withdraw()
        }
        function onDoneForGood() { window.doneForGood() }
        function onUndoDeclined() { window.declined() }
        function onAddedToLibrary(slug, text) {
            if (window.app.place !== "anime/" + slug)
                toast.show(text, false, "Abrir", () => window.openAnime(slug))
            else if (model === window.app.library)
                toast.show(text)
            // From its own page: that one says it, with the way back.
        }
    }
    Voice { model: window.app.library }
    Voice { model: window.app.libraryAnime }
    Voice { model: window.app.catalogAnime }
    Voice { model: window.app.downloads }
    Voice { model: window.app.upNext }
    Voice { model: window.app.history }
    Voice { model: window.app.stats }
    Voice { model: window.app.yearInReview }
    Voice { model: window.app.storage; quiet: window.settingsDialog?.place === "storage" }
    // These are taken back where they were asked for, in Ajustes, and only there.
    Connections {
        target: window.app.backup
        function onLinked() { window.doneForGood() }
    }
    Connections {
        target: window.app.anilist
        function onIncomingDone() { window.doneForGood() }
    }
    Connections {
        target: window.app.storage
        // Taken back from Ajustes; one more is told after this.
        function onUndoChanged() {
            if (window.lastChange?.model === target)
                window.lastChange = null
        }
    }
    // The notice of what was asked to download, the same from every page, and the question before many.
    component Asked: Connections {
        required property DownloadRequests model

        target: model
        function onTold(text, wayOut, change, problem, again) {
            const asked = model
            window.undoAnswered = true
            if (change !== "" && !again)
                window.changed(asked, change)
            const last = change !== "" && window.lastChange?.model === asked
            toast.show(text, problem, last ? "Deshacer" : "", () => window.takeBack(asked),
                       wayOut, () => asked.proceed())
        }
        function onUndoDeclined() { window.declined() }
        function onConfirmationNeeded(title, text, action) {
            const asked = model
            downloadsDialog.ask(title, text, action, "Cancelar", () => asked.confirm())
        }
        function onStorageAsked() { window.settings().openAt("storage") }
    }
    Asked { model: window.app.library.requests }
    Asked { model: window.app.libraryAnime.requests }
    Asked { model: window.app.catalogAnime.requests }
    Asked { model: window.app.downloads.requests }
    Asked { model: window.app.later.requests }
    Asked { model: window.app.upNext.requests }
    ConfirmDialog { id: downloadsDialog }
    Binding {
        target: Theme
        property: "addsForLater"
        value: !window.app.settings.enqueueStartsQueue
    }

    Connections {
        target: window.app.catalogAnime
        function onSlugChanged() { rememberLater.restart() }
    }
    Connections {
        target: window.app.library
        function onArchivedOnlyChanged() { rememberLater.restart() }
    }

    // The search over everything, made while nobody waits for it: it opens in one frame.
    property SearchPanel searchPanel: null
    function everywhere() {
        if (!searchPanel)
            searchPanel = searchComponent.createObject(window) as SearchPanel
        return searchPanel
    }
    Component {
        id: searchComponent
        SearchPanel { app: window.app; shell: window }
    }
    Timer {
        interval: 1500
        running: window.visible
        onTriggered: window.everywhere()
    }

    // The three that hold much are made the first time they are asked for.
    property SettingsDialog settingsDialog: null
    property ChangelogDialog changelogDialog: null
    property JDownloaderSetup jdSetup: null
    function settings() {
        if (!settingsDialog)
            settingsDialog = settingsComponent.createObject(window) as SettingsDialog
        return settingsDialog
    }
    function changelog() {
        if (!changelogDialog)
            changelogDialog = changelogComponent.createObject(window) as ChangelogDialog
        return changelogDialog
    }
    function setup() {
        if (!jdSetup)
            jdSetup = setupComponent.createObject(window) as JDownloaderSetup
        return jdSetup
    }
    // For the captures and walks, which look them up by name.
    function makeDialogs() {
        settings()
        changelog()
        setup()
        everywhere()
    }
    Component {
        id: settingsComponent
        SettingsDialog {
            app: window.app
            onOpenChangelogRequested: window.changelog().open()
        }
    }
    Component {
        id: changelogComponent
        ChangelogDialog {
            updater: window.app.updater
            releasesUrl: window.app.releasesUrl
            onOpenExternalRequested: target => window.app.openUrl(target)
        }
    }
    Component {
        id: setupComponent
        JDownloaderSetup { app: window.app }
    }

    CloseDialog {
        id: closeDialog
        app: window.app
    }

    // Asked only with downloads in progress.
    ConfirmDialog { id: quitDialog }

    UpdateRestartDialog {
        id: updateRestartDialog
        app: window.app
    }

    // What follows an episode no enabled server has; it waits while the window is hidden.
    Binding {
        target: window.app.downloads
        property: "windowShown"
        value: window.shown
    }
    // What is on view, so that no notice repeats it.
    Binding {
        target: window.app
        property: "place"
        value: {
            if (tabs.currentIndex === 3)
                return "downloads"
            if (tabs.currentIndex === 1 && catalogPage && catalogPage.depth > 1)
                return "anime/" + window.app.catalogAnime.slug
            if (tabs.currentIndex !== 0 || !libraryPage || libraryPage.selectedGroup || libraryPage.showGrid
                || libraryPage.showHistory || libraryPage.showPlaylist)
                return ""
            return libraryPage.selected ? "anime/" + libraryPage.selected : "library"
        }
    }
    DownloadOffer {
        id: downloadOffer
        downloads: window.app.downloads
        onSetupRequested: window.setup().begin(0, false)
    }

    Shortcut { sequence: "Alt+Left"; enabled: window.modalLayers === 0; onActivated: window.travel(-1) }
    Shortcut { sequence: "Alt+Right"; enabled: window.modalLayers === 0; onActivated: window.travel(1) }
    Shortcut { sequence: "Ctrl+1"; enabled: window.modalLayers === 0; onActivated: window.showPage(0) }
    Shortcut { sequence: "Ctrl+2"; enabled: window.modalLayers === 0; onActivated: window.showPage(1) }
    Shortcut { sequence: "Ctrl+3"; enabled: window.modalLayers === 0; onActivated: window.showPage(2) }
    Shortcut { sequence: "Ctrl+4"; enabled: window.modalLayers === 0; onActivated: window.showPage(3) }
    Shortcut { sequence: "Ctrl+K"; enabled: window.modalLayers === 0; onActivated: window.everywhere().open() }
    Shortcut { sequences: [StandardKey.Find]; enabled: window.modalLayers === 0; onActivated: window.focusSearch() }
    Shortcut {
        sequences: [StandardKey.Undo]
        enabled: window.lastChange !== null ? window.modalLayers <= window.lastLayers
                                            : window.app.undoWaiting !== "" && window.modalLayers === 0
        onActivated: window.lastChange !== null ? window.undoLast() : window.app.tryUndoWaiting()
    }
    Shortcut { sequence: "Ctrl+,"; enabled: window.modalLayers === 0; onActivated: window.settings().open() }
    // From a dialog too.
    Shortcut { sequence: "Ctrl+Q"; onActivated: window.app.requestQuit() }
}
