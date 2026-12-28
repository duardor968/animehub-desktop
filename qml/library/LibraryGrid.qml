pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What the list beside it leaves with its filter, all of it on view: as posters or as a list with
// its figures, in the same order, counted as the filter counts them. Several can be chosen, to do
// the same with all of them.
FocusScope {
    id: root

    required property AppController app
    // Why the filter leaves nothing.
    property string emptyText

    readonly property LibraryModel library: app.library
    readonly property bool underTabs: true
    property string view: app.settings.value("library/view", "posters") === "list" ? "list" : "posters"
    readonly property bool listed: view === "list"
    readonly property bool blank: library.count === 0
    readonly property string title: library.archivedOnly ? "Archivo" : ({
        [LibraryModel.ToWatch]: "Para ver",
        [LibraryModel.Watching]: "Viendo",
        [LibraryModel.Airing]: "En emisión",
        [LibraryModel.NotStarted]: "Sin empezar",
        [LibraryModel.Watched]: "Vistos",
        [LibraryModel.Favorites]: "Favoritos",
        [LibraryModel.WatchLater]: "Ver más tarde"
    })[library.filter] ?? (library.onDiskOnly ? "En disco" : "Animes")

    // The chosen ones, by slug, and the row a span is chosen from.
    property var picked: ({})
    property string from: ""
    readonly property var slugs: Object.keys(picked)
    readonly property bool selecting: slugs.length > 0
    // What the bar says, also while it goes.
    property var said: []
    onSlugsChanged: if (slugs.length > 0) said = slugs

    signal activated(string slug)
    signal franchiseActivated(var id)
    signal browseCatalog()
    signal removeRequested(var slugs, string title)
    signal createFranchiseRequested(var slugs, string title)

    function choose(key, works, extend) {
        const next = Object.assign({}, picked)
        if (extend && from !== "" && selecting) {
            for (const slug of library.worksBetween(from, key))
                next[slug] = true
        } else {
            const whole = works.every(slug => next[slug] === true)
            for (const slug of works) {
                if (whole)
                    delete next[slug]
                else
                    next[slug] = true
            }
            from = key
        }
        picked = next
    }
    function pick(slugs) {
        const next = {}
        for (const slug of slugs)
            next[slug] = true
        picked = next
    }
    function chooseAll() { pick(library.allWorks()) }
    function clearSelection() {
        picked = {}
        from = ""
    }
    function open(slug, group) {
        if (group)
            franchiseActivated(group)
        else
            activated(slug)
    }
    function act(slug, action) {
        if (action === "play")
            app.continueWatching(slug)
        else
            library.act(slug)
    }
    function openMenu(row, anchor) {
        if (row.isGroup)
            groupMenu.openFor({ id: row.groupId, title: row.title, works: row.works, key: row.key }, anchor)
        else
            workMenu.openFor({ slug: row.slug, title: row.title, posterUrl: row.posterUrl,
                               episode: -1, key: row.key }, anchor)
    }

    Keys.onEscapePressed: event => {
        event.accepted = selecting
        clearSelection()
    }
    // As in Explorer: of what is on view, wherever the keyboard is but in a text. It comes here with
    // the works, for Esc to let go of them.
    Shortcut {
        enabled: root.visible && !root.blank
        sequences: [StandardKey.SelectAll]
        onActivated: {
            root.chooseAll()
            if (!root.activeFocus)
                root.forceActiveFocus(InputModality.reason)
        }
    }

    // Another filter is another place: from its beginning, with nothing chosen.
    function restart() {
        clearSelection()
        for (const pane of [posters.item, table.item])
            pane?.toStart()
    }
    Connections {
        target: root.library
        function onFilterChanged() { root.restart() }
        function onSearchChanged() { root.restart() }
        function onArchivedOnlyChanged() { root.restart() }
        function onOrderChanged() { root.restart() }
        // Only what is still there stays chosen.
        function onCountChanged() {
            if (!root.selecting)
                return
            const here = new Set(root.library.allWorks())
            const left = root.slugs.filter(slug => here.has(slug))
            if (left.length < root.slugs.length)
                root.pick(left)
        }
    }

    Component {
        id: gridHeading

        Column {
            id: head
            readonly property bool roomy: width >= 640

            topPadding: Tokens.topBarHeight + 24
            bottomPadding: root.listed && root.width - 2 * Theme.section >= 640 ? 6 : 22
            spacing: 12

            PageHeading {
                width: parent.width
                height: Tokens.controlHeight
                title: root.title
                count: Theme.count(root.library.shownCount)

                Item {
                    id: aside
                    visible: head.roomy
                    width: looks.width
                    height: looks.height

                    // In what order and how they are seen: with little room, under the title.
                    Bar {
                        id: looks
                        parent: head.roomy ? aside : under

                        ComboBox {
                            id: order
                            width: 236
                            model: [
                                { text: "Título", value: LibraryModel.Title },
                                { text: "Última actividad", value: LibraryModel.Activity },
                                { text: "Añadido", value: LibraryModel.Added },
                                { text: "Vistos", value: LibraryModel.Seen },
                                { text: "En disco", value: LibraryModel.Disk },
                                { text: "Emisión", value: LibraryModel.Status },
                                { text: "Tu puntuación", value: LibraryModel.Score }
                            ]
                            displayText: "Ordenar: " + currentText + (root.library.ascending ? " ↑" : " ↓")
                            textRole: "text"
                            valueRole: "value"
                            Accessible.name: "Ordenar por"
                            function sync() { currentIndex = Math.max(0, indexOfValue(root.library.order)) }
                            Component.onCompleted: sync()
                            // The one in force again turns it round, as the headings of the list.
                            onActivated: {
                                root.library.sortBy(currentValue)
                                forceActiveFocus(InputModality.reason) // the new rows take it
                            }
                            Connections {
                                target: root.library
                                function onOrderChanged() { order.sync() }
                            }
                        }
                        ViewSwitch {
                            options: [{ text: "Lista", value: "list" }, { text: "Portadas", value: "posters" }]
                            value: root.view
                            onChosen: value => {
                                root.view = value
                                root.app.settings.setValue("library/view", value)
                            }
                        }
                    }
                }
            }
            Item {
                id: under
                visible: !head.roomy
                width: looks.width
                height: looks.height
            }
            Label {
                visible: root.library.archivedOnly
                width: parent.width
                text: "Los animes que quitaste de la biblioteca, con lo visto y el progreso."
                color: Tokens.secondary
                wrapMode: Text.Wrap
            }
        }
    }

    // Each keeps its place once opened.
    component Pane: Loader {
        property bool shown: false
        property bool opened: false

        onShownChanged: if (shown) opened = true
        Component.onCompleted: if (shown) opened = true
        anchors.fill: parent
        active: opened
        visible: shown
        focus: shown
    }
    Pane {
        id: posters
        shown: !root.listed && !root.blank
        sourceComponent: LibraryPosters {
            library: root.library
            stacking: root.app.settings.franchisePosters
            heading: gridHeading
            picked: root.picked
            selecting: root.selecting
            onOpened: (slug, group) => root.open(slug, group)
            onActed: (slug, action) => root.act(slug, action)
            onChosen: (key, works, extend) => root.choose(key, works, extend)
            onMenuRequested: (row, anchor) => root.openMenu(row, anchor)
        }
    }
    Pane {
        id: table
        shown: root.listed && !root.blank
        sourceComponent: LibraryTable {
            library: root.library
            heading: gridHeading
            picked: root.picked
            selecting: root.selecting
            onOpened: (slug, group) => root.open(slug, group)
            onActed: (slug, action) => root.act(slug, action)
            onAdvanced: group => groupMenu.goOn(group)
            onChosen: (key, works, extend) => root.choose(key, works, extend)
            onMenuRequested: (row, anchor) => root.openMenu(row, anchor)
        }
    }

    // Why there is nothing, and the way on.
    Column {
        visible: root.blank
        x: Theme.section
        width: parent.width - 2 * Theme.section
        topPadding: Tokens.topBarHeight + 24

        PageHeading {
            width: parent.width
            height: Tokens.controlHeight
            title: root.title
        }
    }
    EmptyState {
        id: nothing
        readonly property bool searched: root.library.search !== ""
        readonly property bool bare: root.library.total === 0
        readonly property bool archive: root.library.archivedOnly

        visible: root.blank
        anchors.centerIn: parent
        width: Math.min(parent.width - 2 * Theme.section, 560)
        glyph: root.library.unreadable ? Theme.icon.warning : ""
        title: root.library.unreadable ? "No se pudo abrir la biblioteca"
               : searched ? "Sin resultados para «" + root.library.search + "»"
               : bare && !archive ? "Tu biblioteca está vacía" : root.emptyText
        detail: bare && archive && !searched && !root.library.unreadable
                ? "Al quitar un anime de la biblioteca puedes archivarlo: se guarda aquí con lo visto, "
                  + "el progreso y sus avisos." : ""
        action: root.library.unreadable ? "Reintentar" : searched ? "Borrar la búsqueda"
                : !bare ? "Mostrar todos"
                : archive ? "Volver a la biblioteca" : "Explorar el catálogo"
        primary: root.library.unreadable || (bare && !archive)
        onActed: {
            if (root.library.unreadable) {
                root.library.readAgain()
            } else if (searched) {
                root.library.search = ""
            } else if (!bare) {
                root.library.filter = LibraryModel.All
                root.library.onDiskOnly = false
            } else if (archive) {
                root.library.archivedOnly = false
            } else {
                root.browseCatalog()
            }
        }
    }

    TabsScrim {
        width: parent.width
        veil: root.blank ? 0 : root.listed ? table.item?.veil ?? 0 : posters.item?.veil ?? 0
    }

    // Made with the first choice. It rises from the foot of the page, as over the episodes.
    Loader {
        property real raised: root.selecting ? 1 : 0
        Behavior on raised { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

        active: false
        visible: raised > 0
        enabled: root.selecting
        onEnabledChanged: if (enabled) active = true
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: raised * 20 - (1 - raised) * (height + 10)
        sourceComponent: SelectionActions {
            available: root.width - 2 * Theme.section
            app: root.app
            slugs: root.said
            onCleared: root.clearSelection()
            onEverythingChosen: root.chooseAll()
            onFranchiseRequested: (slugs, title) => root.createFranchiseRequested(slugs, title)
            onRemovalRequested: (slugs, title) => root.removeRequested(slugs, title)
        }
    }

    WorkMenu {
        id: workMenu
        app: root.app
        onOpened: slug => root.activated(slug)

        MenuEntry {
            text: "Seleccionar"
            onTriggered: root.choose(workMenu.work.key, [workMenu.work.slug], false)
        }
    }
    FranchiseMenu {
        id: groupMenu
        app: root.app
        onOpened: id => root.franchiseActivated(id)

        MenuEntry {
            text: "Seleccionar"
            onTriggered: root.choose(groupMenu.group.key, groupMenu.group.works, false)
        }
    }
}
