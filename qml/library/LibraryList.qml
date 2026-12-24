import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The library as a list, as Steam's, straight on the canvas where the art of the page beside it
// glows: its two views, a search, one filter, and a line per anime, bright with something unwatched
// on disk and dim with nothing to watch, saying under it only what is happening.
// Franchises fold their anime under them. For the keyboard the list is one stop: the arrows
// open what they reach, franchise or anime, without taking the keyboard from the list.
Item {
    id: root

    required property LibraryModel model
    property string selectedSlug
    property var selectedGroup: 0
    // What the pane beside it shows: the home, the grid, the history, or an anime or a franchise.
    property bool homeShown: true
    property bool gridShown: false
    property bool historyShown: false
    // Why the filter leaves nothing to list.
    property string emptyText

    signal homeRequested()
    signal archiveRequested()
    signal gridRequested()
    signal historyRequested()
    // `quiet`: reached with the arrows, the keyboard stays in the list.
    signal activated(string slug, bool quiet)
    signal franchiseActivated(var groupId, bool quiet)
    signal removeRequested(string slug, string title)
    signal createFranchiseRequested(string slug, string title)
    signal actionFailed(string text)
    signal searchCatalog(string text)

    // By LibraryModel.Filter.
    readonly property var filterNames: ["Todos", "Viendo", "En emisión", "Sin empezar", "Vistos",
                                        "Favoritos", "Para ver", "Ver más tarde"]

    function selectFilter(value) {
        root.model.archivedOnly = false
        root.model.filter = value
        root.homeRequested()
    }

    function activateRow(index, quiet) {
        const group = model.groupAt(index)
        if (group)
            franchiseActivated(group, quiet)
        else if (model.slugAt(index))
            activated(model.slugAt(index), quiet)
    }

    property bool syncing: false
    property bool mutatingModel: false
    property real savedContentY: 0
    // Where what the pane beside shows is in the list, whatever row the keyboard is on.
    property int selectedRow: -1

    // The row of what the pane beside shows, set here rather than bound: the arrow keys move it
    // too, and a binding would be lost at the first.
    function syncCurrent(reveal) {
        const nextIndex = selectedGroup ? model.indexOfGroup(selectedGroup) : model.rowFor(selectedSlug)
        syncing = true
        list.currentIndex = nextIndex
        selectedRow = nextIndex
        syncing = false
        if (reveal && nextIndex >= 0)
            list.positionViewAtIndex(nextIndex, ListView.Contain)
    }
    onSelectedSlugChanged: syncCurrent(true)
    onSelectedGroupChanged: syncCurrent(true)
    Connections {
        target: root.model
        // Once all of them are done: asked for a row in the middle, the list would make it from
        // what that place held before.
        function onRowsAboutToChange() { root.mutatingModel = true }
        function onRowsChanged() {
            // With nothing open, the list keeps the row the keyboard was on.
            if (root.selectedSlug || root.selectedGroup)
                root.syncCurrent(false)
            root.mutatingModel = false
        }
        function onModelAboutToBeReset() { root.savedContentY = list.contentY }
        function onModelReset() {
            const targetY = root.savedContentY
            Qt.callLater(() => {
                const maxY = Math.max(0, list.contentHeight - list.height)
                list.contentY = Math.max(0, Math.min(targetY, maxY))
            })
        }
    }

    // Nothing to search or to filter yet.
    readonly property bool bare: model.total === 0 && model.archivedCount === 0

    function focusSearch() {
        if (!bare)
            search.forceActiveFocus(InputModality.reason)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: Tokens.topBarHeight + 4
        spacing: 8

        RowLayout {
            id: views
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 2
            spacing: 4

            // Their icons, while the three fit with them.
            readonly property bool roomy: width >= 270

            component View: ItemDelegate {
                property string glyph

                Layout.fillWidth: true
                implicitHeight: 36
                horizontalPadding: 9
                spacing: 7
                focusPolicy: Qt.StrongFocus
                icon.source: views.roomy ? Theme.source(glyph) : ""
            }
            View {
                text: "Inicio"
                glyph: Theme.icon.home
                highlighted: root.homeShown
                onClicked: root.homeRequested()
            }
            View {
                text: "Animes"
                glyph: Theme.icon.grid
                highlighted: root.gridShown
                onClicked: root.gridRequested()
            }
            View {
                text: "Historial"
                glyph: "e81c"
                highlighted: root.historyShown
                onClicked: root.historyRequested()
            }
        }

        SearchField {
            id: search
            visible: !root.bare
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            placeholderText: "Buscar en la biblioteca"
            text: root.model.search
            onTextChanged: root.model.search = text
            Keys.onDownPressed: list.forceActiveFocus(InputModality.reason)
        }

        // What the list shows and how, in one place: the filter, then the smart expand/collapse all toggle.
        RowLayout {
            visible: !root.bare
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            spacing: 6

            MenuField {
                id: filterButton
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: root.model.archivedOnly ? "Archivo"
                      : root.filterNames[root.model.filter] + (root.model.onDiskOnly ? " · En disco" : "")
                count: root.model.archivedOnly ? root.model.archivedCount
                                               : root.model.filterCounts[root.model.filter]
                menu: filterMenu
                Accessible.name: "Filtrar la biblioteca: " + text + ", " + count

                ActionMenu {
                    id: filterMenu
                    width: Math.max(implicitWidth, filterButton.width)
                    entries: [
                        filterAll, filterToWatch, filterWatching, filterAiring,
                        filterNotStarted, filterWatched, filterFavorites, filterLater,
                        filterArchived, filterSeparator, filterOnDisk, filterGrouped
                    ]

                    MenuEntry {
                        id: filterAll
                        text: root.filterNames[LibraryModel.All]
                        detail: root.model.filterCounts[LibraryModel.All]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.All
                        onTriggered: root.selectFilter(LibraryModel.All)
                    }

                    MenuEntry {
                        id: filterToWatch
                        text: root.filterNames[LibraryModel.ToWatch]
                        detail: root.model.filterCounts[LibraryModel.ToWatch]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.ToWatch
                        onTriggered: root.selectFilter(LibraryModel.ToWatch)
                    }

                    MenuEntry {
                        id: filterWatching
                        text: root.filterNames[LibraryModel.Watching]
                        detail: root.model.filterCounts[LibraryModel.Watching]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.Watching
                        onTriggered: root.selectFilter(LibraryModel.Watching)
                    }

                    MenuEntry {
                        id: filterAiring
                        text: root.filterNames[LibraryModel.Airing]
                        detail: root.model.filterCounts[LibraryModel.Airing]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.Airing
                        onTriggered: root.selectFilter(LibraryModel.Airing)
                    }

                    MenuEntry {
                        id: filterNotStarted
                        text: root.filterNames[LibraryModel.NotStarted]
                        detail: root.model.filterCounts[LibraryModel.NotStarted]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.NotStarted
                        onTriggered: root.selectFilter(LibraryModel.NotStarted)
                    }

                    MenuEntry {
                        id: filterWatched
                        text: root.filterNames[LibraryModel.Watched]
                        detail: root.model.filterCounts[LibraryModel.Watched]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.Watched
                        onTriggered: root.selectFilter(LibraryModel.Watched)
                    }

                    MenuEntry {
                        id: filterFavorites
                        text: root.filterNames[LibraryModel.Favorites]
                        detail: root.model.filterCounts[LibraryModel.Favorites]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.Favorites
                        onTriggered: root.selectFilter(LibraryModel.Favorites)
                    }

                    MenuEntry {
                        id: filterLater
                        text: root.filterNames[LibraryModel.WatchLater]
                        detail: root.model.filterCounts[LibraryModel.WatchLater]
                        ticks: true
                        on: !root.model.archivedOnly && root.model.filter === LibraryModel.WatchLater
                        onTriggered: root.selectFilter(LibraryModel.WatchLater)
                    }

                    MenuEntry {
                        id: filterArchived
                        wanted: root.model.archivedCount > 0
                        text: "Archivo"
                        detail: root.model.archivedCount
                        ticks: true
                        on: root.model.archivedOnly
                        onTriggered: root.archiveRequested()
                    }

                    MenuSeparator {
                        id: filterSeparator
                        property bool separator: true
                    }

                    MenuEntry {
                        id: filterOnDisk
                        text: "Solo en disco"
                        ticks: true
                        on: root.model.onDiskOnly
                        onTriggered: root.model.onDiskOnly = !root.model.onDiskOnly
                    }

                    MenuEntry {
                        id: filterGrouped
                        text: "Agrupar por franquicia"
                        ticks: true
                        on: root.model.grouped
                        onTriggered: root.model.grouped = !root.model.grouped
                    }
                }
            }

            // The double chevron, so that it is not taken for the filter's.
            ToolButton {
                id: toggleGroupsButton
                objectName: "toggleGroupsButton"
                visible: root.model.grouped && root.model.hasGroups
                display: AbstractButton.IconOnly
                text: root.model.allExpanded ? "Contraer todas las franquicias"
                                             : "Expandir todas las franquicias"
                onClicked: root.model.allExpanded ? root.model.collapseAll() : root.model.expandAll()

                contentItem: Item {
                    Column {
                        anchors.centerIn: parent
                        spacing: -4

                        Repeater {
                            model: 2
                            Glyph {
                                glyph: root.model.allExpanded ? Theme.icon.collapseAll : Theme.icon.expandAll
                                size: 11
                                color: toggleGroupsButton.hovered ? Tokens.ink : Tokens.secondary
                            }
                        }
                    }
                }
            }
        }

        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.model
            // The rows keep the margins of the fields above; the keyboard's frame, around a row,
            // stays inside the pane.
            leftMargin: 8
            rightMargin: 8
            topMargin: 2
            bottomMargin: 8
            keyNavigationEnabled: true
            activeFocusOnTab: true
            highlightFollowsCurrentItem: false
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            Accessible.name: "Biblioteca"
            Component.onCompleted: root.syncCurrent(false)

            // Enter takes the keyboard to the page it opens.
            Keys.onReturnPressed: event => {
                if (currentIndex >= 0) {
                    event.accepted = true
                    root.activateRow(currentIndex, false)
                }
            }
            Keys.onEnterPressed: event => {
                if (currentIndex >= 0) {
                    event.accepted = true
                    root.activateRow(currentIndex, false)
                }
            }
            Keys.onRightPressed: event => {
                const group = root.model.groupAt(currentIndex)
                if (group && currentItem && !currentItem.expanded) {
                    event.accepted = true
                    root.model.toggleGroup(group)
                }
            }
            Keys.onLeftPressed: event => {
                const group = root.model.groupAt(currentIndex)
                if (group && currentItem && currentItem.expanded) {
                    event.accepted = true
                    root.model.toggleGroup(group)
                }
            }
            // With nothing open there is no current row: the first on view takes the keyboard, and
            // shows it, without opening.
            onActiveFocusChanged: {
                if (!activeFocus || currentIndex >= 0 || count === 0)
                    return
                root.syncing = true
                currentIndex = Math.max(0, indexAt(width / 2, contentY + 20))
                root.syncing = false
            }
            // The row with the keyboard comes into view; the arrows open what they reach, as a
            // native list selects it. Programmatic syncs and model mutations (expand/collapse,
            // filter, reload) never hijack selection or teleport scroll.
            onCurrentIndexChanged: {
                if (root.syncing || root.mutatingModel)
                    return
                if (currentIndex >= 0)
                    positionViewAtIndex(currentIndex, ListView.Contain)
                if (!activeFocus || !InputModality.keyboard || currentIndex < 0)
                    return
                const group = root.model.groupAt(currentIndex)
                const slug = root.model.slugAt(currentIndex)
                if (group ? group !== root.selectedGroup : slug && slug !== root.selectedSlug)
                    root.activateRow(currentIndex, true)
            }

            delegate: ItemDelegate {
                id: row

                required property int index
                required property string slug
                required property string title
                required property url posterUrl
                required property string caption
                required property bool fresh
                required property bool ready
                required property string problem
                required property bool isGroup
                required property var groupId
                required property int depth
                required property bool expanded

                width: ListView.view.width - 16
                height: 38
                // A folded franchise stands for the anime of its own that is open.
                highlighted: isGroup ? groupId === root.selectedGroup
                                       || (!expanded && !root.selectedGroup && root.selectedSlug !== ""
                                           && index === root.selectedRow)
                                     : slug === root.selectedSlug
                // The list is the keyboard's stop; a click focuses the list on this row.
                focusPolicy: Qt.NoFocus
                onClicked: {
                    list.forceActiveFocus(Qt.MouseFocusReason)
                    root.activateRow(index, false)
                }
                // Under the title, only what is happening.
                readonly property string notice: problem !== "" ? problem
                                                 : !fresh ? "" : isGroup ? "Episodios nuevos" : caption
                Accessible.name: [title, caption, notice !== caption ? notice : ""]
                                 .filter(part => part !== "").join(", ")
                ToolTip.visible: hovered && !chevronBtn.hovered && titleLabel.truncated
                ToolTip.delay: Theme.tooltipDelay
                ToolTip.timeout: Theme.tooltipTimeout
                ToolTip.text: title + "\n" + caption

                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: rowMenu.openFor(row.index, row.slug, row.title, row.isGroup, null)
                }
                Keys.onMenuPressed: rowMenu.openFor(row.index, row.slug, row.title, row.isGroup, row)

                contentItem: Item {
                    // Which way the franchise is, at the start of its line, and the way to turn it
                    // without opening it: the posters stay aligned.
                    AbstractButton {
                        id: chevronBtn
                        visible: row.isGroup
                        x: -row.leftPadding
                        width: 28
                        height: parent.height
                        focusPolicy: Qt.NoFocus
                        text: row.expanded ? "Contraer " + row.title : "Expandir " + row.title
                        Accessible.onPressAction: click()
                        onClicked: root.model.toggleGroup(row.groupId)

                        contentItem: Item {
                            Glyph {
                                anchors.centerIn: parent
                                glyph: row.expanded ? Theme.icon.chevronDown : Theme.icon.chevronRight
                                size: 10
                                color: chevronBtn.hovered ? Tokens.ink : Tokens.muted
                            }
                        }
                    }
                    Picture {
                        id: poster
                        x: 28 - row.leftPadding + row.depth * 18
                        anchors.verticalCenter: parent.verticalCenter
                        width: 23
                        height: 32
                        source: row.posterUrl
                    }
                    Column {
                        anchors.left: poster.right
                        anchors.leftMargin: 10
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: -1

                        Label {
                            id: titleLabel
                            width: parent.width
                            text: row.title
                            elide: Text.ElideRight
                            color: row.ready || row.highlighted ? Tokens.ink : Tokens.secondary
                            Accessible.ignored: true
                        }
                        Label {
                            width: parent.width
                            visible: text !== ""
                            text: row.notice
                            elide: Text.ElideRight
                            color: row.problem !== "" ? Tokens.danger : Tokens.ink
                            font.pixelSize: Tokens.metaSize
                            font.weight: Font.DemiBold
                            Accessible.ignored: true
                        }
                    }
                }
            }

            // Nothing to list: why, and the way out.
            ColumnLayout {
                anchors.horizontalCenter: parent.horizontalCenter
                y: 24
                width: parent.width - 2 * Theme.pad
                spacing: 12
                visible: list.count === 0 && root.model.total > 0

                readonly property bool searching: root.model.search !== ""

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: Tokens.muted
                    // A search looks through the whole library, whatever the filter.
                    text: parent.searching ? "Nada en la biblioteca coincide con «" + root.model.search + "»"
                                           : root.emptyText
                }

                Button {
                    Layout.alignment: Qt.AlignHCenter
                    text: parent.searching ? "Buscar en el catálogo" : "Mostrar todos"
                    onClicked: {
                        if (parent.searching) {
                            root.searchCatalog(root.model.search)
                        } else {
                            root.model.onDiskOnly = false
                            root.selectFilter(LibraryModel.All)
                        }
                    }
                }
            }
        }
    }

    // One shared row context menu for the entire library list (avoids N*5 QML objects per reload).
    ActionMenu {
        id: rowMenu
        objectName: "libraryRowMenu"

        property int rowIndex: -1
        property string rowSlug: ""
        property string rowTitle: ""
        property bool rowIsGroup: false

        entries: [openRow, createRow, groupsSeparator, toggleAllGroupsRow, removeSeparator, restoreRow, removeRow]

        function openFor(index, slug, title, isGroup, anchor) {
            rowIndex = index
            rowSlug = slug
            rowTitle = title
            rowIsGroup = isGroup
            if (anchor)
                show(anchor)
            else
                showAtPointer()
        }

        function openForSlug(slug) {
            const index = root.model.indexOf(slug)
            if (index < 0)
                return false
            list.positionViewAtIndex(index, ListView.Contain)
            const item = list.itemAtIndex(index)
            openFor(index, slug, item ? item.title : slug, false, item || list)
            return true
        }

        MenuEntry {
            id: openRow
            text: rowMenu.rowIsGroup ? "Ver franquicia" : "Ver ficha"
            onTriggered: root.activateRow(rowMenu.rowIndex, false)
        }

        MenuEntry {
            id: createRow
            wanted: !rowMenu.rowIsGroup
            text: "Crear franquicia…"
            onTriggered: root.createFranchiseRequested(rowMenu.rowSlug, rowMenu.rowTitle)
        }

        MenuSeparator {
            id: groupsSeparator
            property bool separator: true
        }

        MenuEntry {
            id: toggleAllGroupsRow
            wanted: root.model.grouped && root.model.hasGroups
            text: root.model.allExpanded ? "Contraer todas las franquicias"
                                         : "Expandir todas las franquicias"
            onTriggered: root.model.allExpanded ? root.model.collapseAll() : root.model.expandAll()
        }

        MenuSeparator {
            id: removeSeparator
            property bool separator: true
        }

        MenuEntry {
            id: restoreRow
            objectName: "restoreArchivedEntry"
            wanted: !rowMenu.rowIsGroup && root.model.archivedOnly
            text: "Restaurar a la biblioteca"
            onTriggered: {
                if (!root.model.archive([rowMenu.rowSlug], false))
                    root.actionFailed(root.model.error)
            }
        }

        MenuEntry {
            id: removeRow
            wanted: !rowMenu.rowIsGroup
            text: root.model.archivedOnly ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: root.removeRequested(rowMenu.rowSlug, rowMenu.rowTitle)
        }
    }
}
