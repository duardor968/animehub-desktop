pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What the list beside it leaves with its filter, all of it on view: as posters or as a list with
// its figures, in the same order, counted as the filter counts them. Several can be chosen, to do
// the same with all of them.
Item {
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
        if (action === "play") {
            app.continueWatching(slug)
        } else if (action === "retry") {
            library.retryDownloads(slug)
        } else {
            const failure = library.downloadPendingOf(slug)
            if (failure)
                app.message(failure, true)
        }
    }
    function openMenu(row, anchor) {
        if (row.isGroup)
            groupMenu.openFor(row, anchor)
        else
            workMenu.openFor({ slug: row.slug, title: row.title, posterUrl: row.posterUrl,
                               episode: -1, key: row.key }, anchor)
    }

    Keys.onEscapePressed: event => {
        event.accepted = selecting
        clearSelection()
    }
    Shortcut {
        enabled: root.visible && root.activeFocus && !root.blank
        sequences: [StandardKey.SelectAll]
        onActivated: root.chooseAll()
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

    component Order: ComboBox {
        width: 180
        model: [
            { text: "Título", value: LibraryModel.Title },
            { text: "Última actividad", value: LibraryModel.Activity },
            { text: "Tu puntuación", value: LibraryModel.Score }
        ]
        textRole: "text"
        valueRole: "value"
        Accessible.name: "Ordenar por"
        function sync() { currentIndex = Math.max(0, indexOfValue(root.library.order)) }
        Component.onCompleted: sync()
        onActivated: root.library.order = currentValue
        Connections {
            target: root.library
            function onOrderChanged() { sync() } // qmllint disable unqualified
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
                count: root.library.shownCount

                Order { visible: head.roomy }
                ViewSwitch {
                    options: [{ text: "Lista", value: "list" }, { text: "Portadas", value: "posters" }]
                    value: root.view
                    onChosen: value => {
                        root.view = value
                        root.app.settings.setValue("library/view", value)
                    }
                }
            }
            Order { visible: !head.roomy }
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
        readonly property bool bare: root.library.total === 0 && !root.library.archivedOnly

        visible: root.blank
        anchors.centerIn: parent
        width: Math.min(parent.width - 2 * Theme.section, 560)
        glyph: root.library.unreadable ? Theme.icon.warning : ""
        title: root.library.unreadable ? "No se pudo abrir la biblioteca"
               : searched ? "Sin resultados para «" + root.library.search + "»"
               : bare ? "Tu biblioteca está vacía" : root.emptyText
        detail: root.library.archivedOnly && !searched && !root.library.unreadable
                ? "Al quitar un anime de la biblioteca puedes archivarlo: se guarda aquí con lo visto, "
                  + "el progreso y sus avisos." : ""
        action: root.library.unreadable ? "Reintentar" : searched ? "Borrar la búsqueda"
                : root.library.archivedOnly ? "Volver a la biblioteca"
                : bare ? "Explorar el catálogo" : "Mostrar todos"
        primary: root.library.unreadable || bare
        onActed: {
            if (root.library.unreadable) {
                root.library.readAgain()
            } else if (searched) {
                root.library.search = ""
            } else if (root.library.archivedOnly) {
                root.library.archivedOnly = false
            } else if (bare) {
                root.browseCatalog()
            } else {
                root.library.filter = LibraryModel.All
                root.library.onDiskOnly = false
            }
        }
    }

    TabsScrim {
        width: parent.width
        veil: root.blank ? 0 : root.listed ? table.item?.veil ?? 0 : posters.item?.veil ?? 0
    }

    SelectionActions {
        visible: root.selecting
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 20
        available: root.width - 2 * Theme.section
        app: root.app
        slugs: root.slugs
        onCleared: root.clearSelection()
        onEverythingChosen: root.chooseAll()
        onFranchiseRequested: (slugs, title) => root.createFranchiseRequested(slugs, title)
        onRemovalRequested: (slugs, title) => root.removeRequested(slugs, title)
    }

    WorkMenu {
        id: workMenu
        app: root.app
        organises: true
        onOpened: slug => root.activated(slug)
        onCreateFranchiseRequested: (slug, title) => root.createFranchiseRequested([slug], title)

        MenuEntry {
            text: "Seleccionar"
            onTriggered: root.choose(workMenu.work.key, [workMenu.work.slug], false)
        }
    }
    ActionMenu {
        id: groupMenu
        objectName: "franchiseMenu"
        property var group: ({ works: [] })

        entries: [openGroup, selectGroup, restoreGroup, groupLine, removeGroup]

        function openFor(row, anchor) {
            group = { id: row.groupId, title: row.title, key: row.key, works: row.works }
            if (anchor)
                show(anchor)
            else
                showAtPointer()
        }

        MenuEntry {
            id: openGroup
            text: "Ver franquicia"
            onTriggered: root.franchiseActivated(groupMenu.group.id)
        }
        MenuEntry {
            id: selectGroup
            text: "Seleccionar"
            onTriggered: root.choose(groupMenu.group.key, groupMenu.group.works, false)
        }
        MenuSeparator {
            id: groupLine
            property bool separator: true
        }
        MenuEntry {
            id: restoreGroup
            wanted: root.library.archivedOnly
            text: "Restaurar a la biblioteca"
            onTriggered: {
                if (!root.library.archive(groupMenu.group.works, false))
                    root.app.message(root.library.error, true)
            }
        }
        MenuEntry {
            id: removeGroup
            text: root.library.archivedOnly ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: root.removeRequested(groupMenu.group.works, groupMenu.group.title)
        }
    }
}
