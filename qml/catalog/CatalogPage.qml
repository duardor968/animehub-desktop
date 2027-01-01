pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What AnimeHub has: the episodes added last, then the whole catalog with search, filters and
// its own order. Opening an anime pushes its page; Esc or the way back returns to the same scroll
// position. While something loads, its place already has its shape; a refresh leaves what was on
// view, dimmed, until the new results arrive.
StackView {
    id: stack

    required property AppController app
    property bool active: false
    // True while the open anime (depth > 1) came from outside Catálogo (another tab, a
    // notification, or Ctrl+K from another tab) rather than from browsing the catalog itself.
    property bool externalEntry: false

    readonly property CatalogView catalog: app.catalog
    readonly property bool selectionBarVisible: depth > 1 && currentItem !== null
                                                && Boolean(currentItem.selecting)
    // As the page on view says (LazyPage).
    readonly property bool underTabs: currentItem !== null && currentItem["underTabs"] === true

    // Esc on an anime: the window goes back as its ← does.
    signal back()

    // Crisp fast transitions avoid the long default push/pop slide that can leave a blank
    // frame on rapid back-and-reopen sequences.
    pushEnter: Transition {
        PropertyAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast; easing.type: Easing.OutCubic }
    }
    pushExit: Transition {
        PropertyAnimation { property: "opacity"; from: 1; to: 0; duration: Tokens.fast }
    }
    popEnter: Transition {
        PropertyAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast; easing.type: Easing.OutCubic }
    }
    popExit: Transition {
        PropertyAnimation { property: "opacity"; from: 1; to: 0; duration: Tokens.fast }
    }

    onActiveChanged: if (active) catalog.start()
    onDepthChanged: if (depth <= 1) externalEntry = false

    // Back to the catalog itself, from any anime opened in it.
    function home(immediate = false) {
        externalEntry = false
        if (depth > 1) {
            const hadFocus = stack.activeFocus
            if (hadFocus && ApplicationWindow.window && !ApplicationWindow.window.travelling)
                ApplicationWindow.window.takeKeyboard()
            pop(null, immediate ? StackView.Immediate : StackView.PopTransition)
            if (immediate && currentItem)
                currentItem.opacity = 1
        }
    }

    // Unless `quiet` (← and →), the keyboard goes to the anime's title, framed when the keyboard
    // opened it. `openAnime` keeps its 2-arg signature for in-catalog callers and C++ smoke tests.
    function openAnime(slug, quiet) {
        openWork(slug, Boolean(quiet), false)
    }

    function openWork(slug, quiet, external) {
        externalEntry = Boolean(external)
        const reason = ApplicationWindow.window ? ApplicationWindow.window.openingReason()
                                                : Qt.OtherFocusReason
        app.openCatalogAnime(slug)
        if (depth === 1)
            push(animePage)
        if (currentItem)
            currentItem.opacity = 1
        if (!quiet)
            focusTitle(reason)
    }

    function focusTitle(reason) {
        if (depth > 1)
            currentItem.focusTitle(reason)
    }

    // The whole catalog searched for `text` (from the library's search).
    function search(text) {
        home()
        catalog.searchFor(text)
    }

    // Pop to catalog browse and filter by a genre chip's slug (from AnimePage in Catalog or Library).
    function filterByGenre(slug) {
        home()
        catalog.start()
        catalog.showGenre(slug)
    }

    function focusSearch() {
        home()
        browse.focusSearch()
    }

    Component {
        id: animePage

        AnimePage {
            view: stack.app.catalogAnime
            home: ({ text: "Catálogo", catalogHome: true, go: () => stack.home() })
            onBack: stack.back()
            onGenreSelected: slug => stack.filterByGenre(slug)
        }
    }

    initialItem: Item {
        id: browse

        readonly property bool underTabs: true
        // The search and the filters, under the tabs: in two lines where one is too short for them.
        readonly property real barHeight: filters.apart ? 108 : 56
        readonly property int side: Theme.section

        function focusSearch() { search.forceActiveFocus(InputModality.reason) }

        // A list of {value, text} that shows the page's choice, whoever makes it.
        component Choice: ComboBox {
            property var current

            function sync() { currentIndex = Math.max(0, indexOfValue(current)) }

            textRole: "text"
            valueRole: "value"
            // Its list says each one whole, however short the field is.
            property real listWidth: width
            popup.width: listWidth
            onCurrentChanged: sync()
            onModelChanged: sync()
            Component.onCompleted: sync()
        }
        component Panel: Popup {
            y: (parent?.height ?? 0) + 6
            focus: true
            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        }

        // With nothing found, it is where that is said.
        component ClearFilters: Button {
            readonly property bool due: stack.catalog.filtered && !grid.empty
            text: "Quitar filtros"
            icon.source: Theme.source(Theme.icon.cancel)
            icon.width: 12
            icon.height: 12
        }

        // Always at hand: the page scrolls under them.
        Item {
            id: toolbar
            z: 1
            width: parent.width
            height: Tokens.topBarHeight + browse.barHeight

            // What scrolls by is not there for the pointer.
            MouseArea {
                anchors.fill: parent
                enabled: grid.veil > 0
                hoverEnabled: enabled
                acceptedButtons: Qt.AllButtons
            }
            Rectangle {
                width: parent.width
                height: parent.height + 16
                visible: opacity > 0
                opacity: grid.veil
                gradient: Gradient {
                    GradientStop { position: 0; color: Tokens.canvas }
                    GradientStop { position: 0.84; color: Tokens.canvas }
                    GradientStop { position: 1; color: Qt.alpha(Tokens.canvas, 0) }
                }
            }
            SearchField {
                id: search
                x: browse.side
                y: Tokens.topBarHeight + 10
                width: Math.min(380, filters.apart ? filters.available : filters.beside)
                placeholderText: "Buscar en el catálogo"
                text: stack.catalog.search
                onTextChanged: stack.catalog.search = text
            }
            ClearFilters {
                x: search.x + search.width + 10
                y: search.y
                visible: filters.apart && due
                onClicked: {
                    browse.focusSearch()
                    stack.catalog.clearFilters()
                }
            }
            Bar {
                id: filters

                // What it leaves for the search, the way out of the filters counted: nothing moves
                // when that one comes.
                readonly property real beside: parent.width - 2 * browse.side - 10 - formatField.width
                                               - status.width - genreBox.width - yearField.width
                                               - clearFiltersButton.fullWidth
                readonly property bool apart: beside < 180

                x: apart ? browse.side : search.x + search.width + 10
                y: search.y + (apart ? 52 : 0)
                available: parent.width - 2 * browse.side

                MenuField {
                    id: formatField

                    readonly property var chosen: stack.catalog.allFormats.filter(
                                                      format => stack.catalog.formats.includes(format.slug))

                    width: 190
                    text: chosen.length === 0 ? "Todos los formatos"
                          : chosen.length === 1 ? chosen[0].name : chosen.length + " formatos"
                    panel: formatPanel
                    Accessible.name: "Formato: " + (chosen.map(format => format.name).join(", ") || text)

                    Panel {
                        id: formatPanel

                        contentItem: Column {
                            spacing: 4

                            Repeater {
                                model: stack.catalog.allFormats

                                CheckBox {
                                    id: format
                                    required property var modelData
                                    required property int index

                                    // The panel opens with the keyboard on the first.
                                    focus: index === 0
                                    text: modelData.name
                                    onToggled: stack.catalog.setFormat(modelData.slug, checked)

                                    Binding on checked {
                                        value: stack.catalog.formats.includes(format.modelData.slug)
                                    }
                                }
                            }
                        }
                    }
                }
                Choice {
                    id: status
                    // AnimeAV1's "próximamente" also holds series between seasons.
                    readonly property bool narrow: filters.available < 780
                    width: narrow ? 190 : 226
                    listWidth: 226
                    displayText: narrow && current === 3 ? "Próximamente" : currentText
                    model: [
                        { value: 0, text: "Cualquier estado" },
                        { value: 1, text: "En emisión" },
                        { value: 2, text: "Finalizado" },
                        { value: 3, text: "Próximamente o en pausa" }
                    ]
                    current: stack.catalog.status
                    onActivated: stack.catalog.status = currentValue
                    Accessible.name: "Estado"
                }
                Choice {
                    id: genreBox
                    width: 210
                    listWidth: 226
                    model: [{ value: "", text: "Todos los géneros" }]
                           .concat(stack.catalog.genres.map(genre => ({ value: genre.slug, text: genre.name })))
                    current: stack.catalog.genre
                    onActivated: stack.catalog.genre = currentValue
                    Accessible.name: "Género"
                }
                MenuField {
                    id: yearField

                    readonly property int from: stack.catalog.fromYear
                    readonly property int to: stack.catalog.toYear

                    readonly property bool since: from > stack.catalog.firstYear
                    readonly property bool until: to < stack.catalog.lastYear

                    width: 152
                    text: !since && !until ? "Cualquier año" : from === to ? String(from) : since && until ? from + "–" + to
                          : since ? "Desde " + from : "Hasta " + to
                    panel: yearPanel
                    Accessible.name: "Año: " + text

                    Panel {
                        id: yearPanel

                        // `any`, which leaves that end open, and the others from the last one back:
                        // the most looked for.
                        function years(any) {
                            const all = Array.from(
                                { length: stack.catalog.lastYear - stack.catalog.firstYear + 1 },
                                (_, back) => stack.catalog.lastYear - back)
                            return [{ value: any, text: "Cualquiera" }]
                                .concat(all.filter(year => year !== any).map(year => ({ value: year, text: String(year) })))
                        }

                        contentItem: Grid {
                            columns: 2
                            columnSpacing: 12
                            rowSpacing: 6

                            Label { text: "Desde"; color: Tokens.secondary }
                            Label { text: "Hasta"; color: Tokens.secondary }
                            Choice {
                                focus: true
                                width: 136
                                model: yearPanel.years(stack.catalog.firstYear)
                                current: yearField.from
                                onActivated: stack.catalog.setYears(currentValue, yearField.to)
                                Accessible.name: "Desde"
                            }
                            Choice {
                                width: 136
                                model: yearPanel.years(stack.catalog.lastYear)
                                current: yearField.to
                                onActivated: stack.catalog.setYears(yearField.from, currentValue)
                                Accessible.name: "Hasta"
                            }
                        }
                    }
                }
                ClearFilters {
                    id: clearFiltersButton
                    wanted: due && !filters.apart
                    onClicked: stack.catalog.clearFilters()
                }
            }
        }

        GridView {
            id: grid

            readonly property real span: width - 2 * browse.side
            // Near one width in every window, as the row of recent episodes above.
            readonly property int columns: Math.max(1, Math.round((span + Theme.posterGap) / (175 + Theme.posterGap)))
            readonly property int cardWidth: Math.floor((span - (columns - 1) * Theme.posterGap) / columns)
            // Up to the last card's edge: the headings end where the posters do.
            readonly property int rowWidth: columns * cellWidth - Theme.posterGap
            // How solid the bar over it is, as content slides under.
            readonly property real veil: Math.max(0, Math.min(1, (contentY + topMargin - originY) / 60))
            // For FocusPath: what lies over it.
            readonly property real pinnedTop: toolbar.height
            // Nothing on view yet: the grid shows its shape instead.
            readonly property bool waiting: count === 0 && stack.catalog.loading
            // The first page failed: the reason above what stayed on view.
            readonly property bool failed: stack.catalog.problem !== "" && !stack.catalog.problemBelow
            readonly property bool empty: count === 0 && !stack.catalog.loading
                                          && !stack.catalog.refreshing && stack.catalog.problem === ""

            anchors.fill: parent
            model: stack.catalog.results
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            acceptedButtons: Qt.NoButton
            topMargin: toolbar.height
            leftMargin: browse.side
            cellWidth: cardWidth + Theme.posterGap
            cellHeight: Theme.posterCardHeight(cardWidth) + Theme.posterGap
            reuseItems: true
            keyNavigationEnabled: true
            highlightFollowsCurrentItem: false
            Accessible.name: "Catálogo"
            ScrollBar.vertical: ScrollBar { topPadding: toolbar.height + 3 }
            WheelScroll { id: wheelScroll }

            function toStart() {
                wheelScroll.cancelAnimation()
                cancelFlick()
                forceLayout()
                contentY = originY - topMargin
            }
            // The next page, before the end is on view; in a tall window, until it is full.
            function more() {
                if (count > 0 && !stack.catalog.problemBelow
                    && contentY + 2.5 * height > originY + contentHeight)
                    stack.catalog.loadMore()
            }

            // The posters under the bar stay there when the window changes size and with it the
            // columns: which one was first, how far it had gone, and in what grid.
            property int first: -1
            property real passed: 0
            property int seenColumns: 0
            property real seenHeight: 0
            property bool placing: false
            // Where the first row is: the grid moves its origin as it grows and shrinks.
            readonly property real rowsTop: originY + (headerItem?.height ?? 0)

            function notePlace() {
                if (placing || columns !== seenColumns || cellHeight !== seenHeight)
                    return
                const top = contentY + topMargin - rowsTop
                // The same one while its row stays: going back to a width goes back to the place.
                if (top < 0)
                    first = -1
                else if (first < 0 || Math.floor(first / columns) !== Math.floor(top / cellHeight))
                    first = Math.floor(top / cellHeight) * columns
                passed = top < 0 ? 0 : top % cellHeight / cellHeight
            }
            function keepPlace() {
                seenColumns = columns
                seenHeight = cellHeight
                if (first < 0)
                    return
                placing = true
                forceLayout()
                contentY = rowsTop + (Math.floor(first / columns) + passed) * cellHeight - topMargin
                placing = false
            }

            onContentYChanged: {
                notePlace()
                more()
            }
            onContentHeightChanged: more()
            onHeightChanged: more()
            onColumnsChanged: Qt.callLater(keepPlace)
            onCellHeightChanged: Qt.callLater(keepPlace)

            // What is above the posters grows upwards: whoever was at the top stays there.
            property real lastOriginY: 0
            onOriginYChanged: {
                if (contentY <= lastOriginY - topMargin + 1)
                    contentY = originY - topMargin
                lastOriginY = originY
            }

            Connections {
                target: stack.catalog
                function onResultsReplaced() { grid.toStart() }
            }
            // Why nothing came is above what stayed on view.
            onFailedChanged: if (failed) toStart()

            header: Column {
                width: grid.rowWidth
                topPadding: 20
                bottomPadding: 14
                spacing: 26
                // Down from here is the first posters, not the row after them.
                Keys.onDownPressed: event => {
                    event.accepted = grid.currentItem !== null
                    if (event.accepted)
                        grid.currentItem.forceActiveFocus(Qt.TabFocusReason)
                }

                OfflineNotice {
                    width: parent.width
                    visible: stack.catalog.since !== ""
                    since: stack.catalog.since
                    busy: stack.catalog.loading
                    onActed: stack.catalog.reload()
                }
                // There is connection, but AnimeHub itself could not bring it up to date.
                Notice {
                    width: parent.width
                    visible: stack.catalog.stale
                    text: "El catálogo no está al día: puede faltar lo más reciente."
                    action: "Reintentar"
                    busy: stack.catalog.loading
                    onActed: stack.catalog.reload()
                }

                Shelf {
                    width: parent.width
                    visible: !stack.catalog.browsing && stack.catalog.recentEpisodes.count > 0
                    itemTarget: grid.cardWidth
                    title: "Episodios recientes"
                    model: stack.catalog.recentEpisodes
                    card: CatalogCard {
                        width: ListView.view ? ListView.view.cardWidth : grid.cardWidth // qmllint disable missing-property
                        onClicked: {
                            ListView.view.currentIndex = index
                            stack.openAnime(model.slug)
                        }
                        onMenuRequested: (work, anchor) => menu.openFor(work, anchor)
                    }
                }

                // The recent episodes on their way.
                Column {
                    visible: !stack.catalog.browsing && stack.catalog.homeLoading
                             && stack.catalog.recentEpisodes.count === 0
                    width: parent.width
                    spacing: 14

                    PageHeading {
                        width: parent.width
                        height: Tokens.controlHeight
                        section: true
                        title: "Episodios recientes"
                    }
                    CardBones {
                        lines: 1
                        perRow: grid.columns
                        cardWidth: grid.cardWidth
                    }
                }

                EmptyState {
                    visible: grid.failed && grid.count === 0
                    width: parent.width
                    topPadding: 76
                    glyph: Theme.icon.warning
                    title: "No se pudo cargar el catálogo"
                    detail: stack.catalog.problem
                    action: "Reintentar"
                    onActed: stack.catalog.reload()
                }

                PageHeading {
                    visible: !(grid.failed && grid.count === 0)
                    width: parent.width
                    height: Tokens.controlHeight
                    section: true
                    title: stack.catalog.browsing ? "Resultados" : "Todo el catálogo"
                    count: stack.catalog.loading && (stack.catalog.refreshing || grid.count === 0)
                           ? (stack.catalog.browsing ? "Buscando…" : "")
                           : grid.failed || (grid.count === 0 && !stack.catalog.browsing) ? ""
                           : (stack.catalog.capped ? "más de " : "") + Theme.count(stack.catalog.total)

                    Choice {
                        id: orderBox
                        // Nothing came: nothing to order.
                        visible: !grid.empty
                        width: 180
                        model: [
                            { text: "Recién añadidos", value: 4 },
                            { text: "Último episodio", value: 5 },
                            { text: "Mejor puntuados", value: 1 },
                            { text: "Más populares", value: 2 },
                            { text: "Por título", value: 3 }
                        ]
                        current: stack.catalog.order
                        onActivated: stack.catalog.order = currentValue
                        Accessible.name: "Orden"
                    }
                }

                // Why nothing new came, and the way out; what was on view stays under it.
                Notice {
                    visible: grid.failed && grid.count > 0
                    width: parent.width
                    tone: Tokens.danger
                    text: (stack.catalog.browsing ? "No se pudieron cargar los resultados. "
                                                  : "No se pudo cargar el catálogo. ") + stack.catalog.problem
                    action: "Reintentar"
                    onActed: stack.catalog.reload()
                }

                EmptyState {
                    readonly property string wanted: stack.catalog.search.trim()

                    visible: grid.empty
                    width: parent.width
                    topPadding: 40
                    title: !stack.catalog.browsing ? "El catálogo no tiene animes todavía"
                           : wanted === "" ? "Ningún anime coincide con los filtros"
                           : "Ningún anime coincide con «" + wanted + "»"
                             + (stack.catalog.filtered ? " y los filtros" : "")
                    action: stack.catalog.filtered ? "Quitar filtros"
                            : stack.catalog.browsing ? "Limpiar búsqueda" : "Reintentar"
                    primary: false
                    onActed: {
                        if (stack.catalog.filtered)
                            stack.catalog.clearFilters()
                        else if (stack.catalog.browsing) {
                            stack.catalog.search = ""
                            browse.focusSearch()
                        } else
                            stack.catalog.reload()
                    }
                }
            }

            delegate: CatalogCard {
                width: grid.cardWidth
                // One stop for the keyboard, after what is above the posters; the arrows walk them.
                // Qt keeps the stop of the one that has the focus: it goes with it.
                focusPolicy: GridView.isCurrentItem || activeFocus ? Qt.StrongFocus : Qt.ClickFocus
                // Waiting to be used again it is nowhere, for a screen reader too.
                GridView.onPooled: visible = false
                GridView.onReused: visible = true
                // The previous results stay, dimmed, until the new ones arrive.
                opacity: stack.catalog.refreshing ? 0.5 : 1
                Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
                onClicked: {
                    grid.currentIndex = index
                    stack.openAnime(model.slug)
                }
                onMenuRequested: (work, anchor) => menu.openFor(work, anchor)
            }

            footer: Item {
                width: grid.rowWidth
                height: grid.waiting ? shape.height : 72

                // The first results on their way.
                CardBones {
                    id: shape
                    visible: grid.waiting
                    perRow: grid.columns
                    cardWidth: grid.cardWidth
                }
                // More of the same on their way.
                BusyIndicator {
                    anchors.centerIn: parent
                    running: stack.catalog.loading && !grid.waiting && !stack.catalog.refreshing
                    visible: running
                }
            }
        }

        // The next page failed: the reason where the list stopped, and after it for the keyboard.
        Notice {
            x: browse.side
            y: grid.footerItem ? grid.footerItem.y - grid.contentY + (grid.footerItem.height - height) / 2 : 0
            width: grid.rowWidth
            visible: stack.catalog.problemBelow
            tone: Tokens.danger
            text: "No se pudieron cargar más animes. " + stack.catalog.problem
            action: "Reintentar"
            onActed: stack.catalog.loadMore()
        }

        WorkMenu {
            id: menu
            app: stack.app
            onOpened: slug => stack.openAnime(slug)
        }
    }

    // Esc from anywhere in the tab, as on the anime's own page: a selection of episodes is
    // emptied first. Alt+← is the window's.
    Shortcut {
        sequence: "Esc"
        enabled: stack.active && stack.depth > 1
                 && (!stack.ApplicationWindow.window || stack.ApplicationWindow.window.modalLayers === 0)
        onActivated: stack.currentItem.selecting ? stack.currentItem.clearSelection() : stack.back()
    }
}
