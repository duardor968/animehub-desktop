pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The search over everything (Ctrl+K), over whatever is on screen. The keyboard stays in its field
// all the time: the arrows walk the results from there, Enter does what the current one says and
// Esc gives the keyboard back to what had it. It is as tall as what it finds, with its top edge
// always in the same place: nothing in it moves with what comes.
ModalDialog {
    id: root

    required property AppController app
    // The window, whose pages the results open.
    required property var shell
    readonly property SearchView search: app.search
    readonly property int margin: 8

    // The first word of an action's id is its kind.
    function verbOf(kind, id) {
        return kind === "work" ? "Ver ficha" : kind === "franchise" ? "Ver franquicia"
               : ({ page: "Ir a la página", filter: "Filtrar la biblioteca", genre: "Filtrar el catálogo",
                    settings: "Abrir ajustes" })[id.split(".")[0]] ?? ""
    }
    function glyphOf(id) {
        return ({ "page.library": Theme.icon.library, "page.catalog": Theme.icon.grid,
                  "page.schedule": Theme.icon.schedule, "page.downloads": Theme.icon.download,
                  "page.storage": "eda2", "page.history": Theme.icon.history, "page.statistics": "e9d2",
                  "page.year": Theme.icon.star, "filter.archive": "e7b8", "downloads.folder": Theme.icon.folder,
                  "queue.toggle": app.downloads.queueRunning ? Theme.icon.pause : Theme.icon.play,
                  "catalog.search": Theme.icon.search })[id]
               ?? (id.startsWith("filter.") ? Theme.icon.list : id.startsWith("genre.") ? Theme.icon.grid
                   : Theme.icon.settings)
    }

    // What was typed, on the catalog's own page.
    function searchCatalog() {
        const text = search.query.trim()
        close()
        shell.searchCatalog(text)
    }
    // The library as posters, by one of its filters, on disk or in its Archivo: all of it, whatever
    // its list was narrowed to.
    readonly property var filters: ({
        "filter.watching": LibraryModel.Watching, "filter.airing": LibraryModel.Airing,
        "filter.notstarted": LibraryModel.NotStarted, "filter.watched": LibraryModel.Watched,
        "filter.favorites": LibraryModel.Favorites, "filter.towatch": LibraryModel.ToWatch,
        "filter.watchlater": LibraryModel.WatchLater
    })
    function showWhole(id) {
        const archive = id === "filter.archive"
        shell.showPage(0)
        app.library.search = ""
        app.library.archivedOnly = archive // first: the library's own filter is kept for its return
        app.library.onDiskOnly = id === "filter.ondisk"
        app.library.filter = filters[id] ?? LibraryModel.All
        shell.libraryPage.select("")
        shell.libraryPage.showGrid = !archive
    }
    function run(id, text) {
        const page = ({ "page.catalog": 1, "page.schedule": 2, "page.downloads": 3 })[id]
        if (page !== undefined) {
            shell.showPage(page)
            // A tab goes back to where it was left; its name, to its start.
            if (page === 1)
                shell.catalogPage.home()
        } else if (id === "page.library") {
            shell.showPage(0)
            app.library.archivedOnly = false
            shell.libraryPage.select("")
        } else if (id === "page.history" || id === "page.statistics" || id === "page.year") {
            const period = ({ week: StatsView.Week, month: StatsView.Month, year: StatsView.Year })[text]
            if (period !== undefined) {
                // Its page, made for the first time, opens on the one that is saved.
                app.settings.setValue("statistics/period", Number(period))
                app.stats.showCurrent(period)
            }
            shell.showPage(0)
            shell.libraryPage.openHistory(id.slice(5))
        } else if (id === "page.storage") {
            shell.settings().openAt("storage")
        } else if (id.startsWith("filter.")) {
            showWhole(id)
        } else if (id.startsWith("genre.")) {
            shell.openCatalogGenre(id.slice(6))
        } else if (id.startsWith("settings.")) {
            shell.settings().openAt(id.slice(9))
        } else if (id === "catalog.search") {
            shell.searchCatalog(text)
        } else if (id === "queue.toggle") {
            // The app does it once this has been heard; then it is said, if the queue did it (it
            // says itself why not).
            const running = text !== "Pausar cola"
            const told = !running ? "Cola en pausa" : text === "Iniciar ahora" ? "Cola iniciada" : "Cola reanudada"
            Qt.callLater(() => {
                if (app.settings.queueRunning === running)
                    app.message(told, false)
            })
        }
        if (/^(page|filter|genre|catalog)\./.test(id) && id !== "page.storage")
            shell.enterPage()
    }
    // Closed first: the place that opens is reached from the one under the panel, and goes back to it.
    Connections {
        target: root.search

        property bool changing: false
        property bool atTop: false

        function onWorkRequested(slug) {
            root.close()
            root.shell.openAnime(slug)
        }
        function onFranchiseRequested(id) {
            root.close()
            root.shell.openFranchise(id)
        }
        function onActionRequested(id, text) {
            root.close()
            root.run(id, text)
        }
        function onCurrentChanged() {
            if (!changing)
                list.show(root.search.current)
        }
        function onRowsAboutToChange() {
            changing = true
            atTop = list.atYBeginning
        }
        // The list has moved its own current row by those that came above it. What comes late
        // scrolls nothing: at the top, the first row is still seen.
        function onRowsChanged(anew) {
            changing = false
            list.currentIndex = root.search.current
            if (anew || atTop) {
                wheelScroll.cancelAnimation()
                list.positionViewAtBeginning()
            }
        }
    }
    Connections {
        target: root.app.downloads
        function onControlsChanged() { root.search.nameQueue() }
    }

    objectName: "searchPanel"
    width: Math.min(640, (parent?.width ?? 820) - 64)
    readonly property int most: Math.min(560, (parent?.height ?? 600) - 80)
    // What it holds with nothing found: why, with room around it.
    readonly property int needed: field.height + 1
                                  + (nothing.visible ? nothing.height + 80 : list.contentHeight + list.bottomMargin)
                                  + (problem.visible ? problem.height : 0)
    anchors.centerIn: undefined
    x: Math.round(((parent?.width ?? width) - width) / 2)
    y: Math.round(((parent?.height ?? most) - most) / 2)
    height: Math.min(most, needed)
    padding: 0
    topPadding: 0
    bottomPadding: 0
    header: null
    footer: null
    title: "Buscar"
    // There from the first frame, and gone before what it opens.
    enter: Transition {}
    exit: Transition {}

    // The rows it opens with are made beforehand, here and each time it closes.
    function ready() {
        wheelScroll.cancelAnimation()
        field.text = ""
        root.search.open()
        list.forceLayout()
    }
    Component.onCompleted: ready()
    onClosed: ready()
    onAboutToShow: {
        ready()
        field.forceActiveFocus(Qt.PopupFocusReason)
    }

    contentItem: Item {
        clip: true // the list goes on under a panel shorter than the tallest

        TextField {
            id: field

            function press(row) {
                if (row >= 0)
                    root.search.activate(row)
                else if (root.search.emptyText !== "")
                    goOn()
            }
            // With nothing found: the catalog, asked again if it did not answer.
            function goOn() {
                forceActiveFocus(Qt.OtherFocusReason)
                if (root.search.problem !== "")
                    root.search.retry()
                else
                    root.searchCatalog()
            }

            objectName: "searchField"
            width: parent.width
            height: 60
            leftPadding: 54
            rightPadding: 54
            font.family: Tokens.display
            font.pixelSize: 18
            background: null
            placeholderText: "Buscar animes, páginas y acciones"
            Accessible.name: "Buscar"
            Accessible.description: result.text
            onTextChanged: root.search.query = text
            Keys.onPressed: event => {
                const page = Math.max(1, Math.floor(list.height / 52) - 1)
                const last = root.search.count - 1
                const to = ({ [Qt.Key_Home]: 0, [Qt.Key_End]: last,
                              [Qt.Key_PageUp]: Math.max(0, root.search.current - page),
                              [Qt.Key_PageDown]: Math.min(last, root.search.current + page) })[event.key]
                // With Mayús they select the text, as in any field.
                if (event.key === Qt.Key_K && event.modifiers === Qt.ControlModifier) {
                    event.accepted = true
                    root.close()
                    return
                }
                const plain = !(event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier | Qt.AltModifier))
                if (!plain)
                    return
                event.accepted = true
                if (event.key === Qt.Key_Up)
                    root.search.moveCurrent(-1)
                else if (event.key === Qt.Key_Down)
                    root.search.moveCurrent(1)
                else if (to !== undefined)
                    root.search.current = to
                else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                    press(root.search.current)
                else
                    event.accepted = false
            }

            // What a screen reader is told of the row in hand, that never takes the focus.
            QtObject {
                id: result
                readonly property SearchRow row: list.currentItem as SearchRow
                readonly property string text: row ? row.Accessible.name : root.search.emptyText
                onTextChanged: if (root.opened && text !== "") field.Accessible.announce(text)
            }
            Icon {
                x: 20
                anchors.verticalCenter: parent.verticalCenter
                size: 18
                source: Theme.source(Theme.icon.search)
                color: Tokens.secondary
            }
            BusyIndicator {
                x: parent.width - width - 20
                anchors.verticalCenter: parent.verticalCenter
                implicitWidth: 18
                implicitHeight: 18
                running: opacity > 0
                opacity: asking.late ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: Tokens.fast } }

                // Past the pause that waits for the next letter.
                Late { id: asking; interval: 500; waiting: root.search.searching }
            }
        }
        Rectangle {
            y: field.height
            width: parent.width
            height: 1
            color: Tokens.hairline
        }

        ListView {
            id: list

            function show(row) {
                wheelScroll.cancelAnimation()
                currentIndex = row
                if (row <= 0) // with its section's name
                    positionViewAtBeginning()
                else
                    positionViewAtIndex(row, ListView.Contain)
            }

            objectName: "searchResults"
            y: field.height + 1
            width: parent.width
            // That of the tallest panel, for all that fits in it to be measured whole.
            height: root.most - y - (problem.visible ? problem.height : 0)
            clip: true
            model: root.search
            // In the list, and not its margin: the view goes back to its beginning with it.
            header: Item { height: 4 }
            bottomMargin: root.margin
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: false
            highlightFollowsCurrentItem: false
            ScrollBar.vertical: ScrollBar {}
            WheelScroll {
                id: wheelScroll
                onWheeled: {
                    if (!animating && pointer.hovered)
                        root.search.touch(list.indexAt(pointer.point.position.x, pointer.point.position.y + list.contentY))
                }
            }
            Accessible.role: Accessible.List
            Accessible.name: "Resultados"
            Component.onCompleted: currentIndex = root.search.current

            // Only a pointer that moves points at a row: what scrolls under one at rest does not.
            HoverHandler {
                id: pointer
                property point at: Qt.point(-1, -1)

                onPointChanged: {
                    const now = point.position
                    if (hovered && at.x >= 0 && (now.x !== at.x || now.y !== at.y))
                        root.search.touch(list.indexAt(now.x, now.y + list.contentY))
                    at = hovered ? Qt.point(now.x, now.y) : Qt.point(-1, -1)
                }
                // Or the wheel, that takes another row under it.
                readonly property bool scrolling: list.moving || wheelScroll.animating
                onScrollingChanged: {
                    if (!scrolling && hovered)
                        root.search.touch(list.indexAt(point.position.x, point.position.y + list.contentY))
                }
                onHoveredChanged: {
                    if (!hovered) {
                        at = Qt.point(-1, -1)
                        root.search.touch(-1)
                    }
                }
            }

            section.property: "section"
            section.delegate: Label {
                required property string section

                x: root.margin + 12
                height: 32
                text: section
                verticalAlignment: Text.AlignBottom
                bottomPadding: 6
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
            }

            delegate: SearchRow {
                width: ListView.view.width
                leftInset: root.margin
                rightInset: root.margin
                horizontalPadding: root.margin + 12
                highlighted: ListView.isCurrentItem
                verb: root.verbOf(kind, resultId)
                glyph: kind === "action" ? root.glyphOf(resultId) : ""
                onClicked: root.search.activate(index)
            }
        }

        EmptyState {
            id: nothing
            anchors.horizontalCenter: parent.horizontalCenter
            y: field.height + 41
            width: Math.min(parent.width - 64, 440)
            visible: root.search.emptyText !== ""
            title: root.search.emptyText
            detail: root.search.problem
            action: root.search.problem !== "" ? "Reintentar" : "Buscar en el catálogo"
            busy: root.search.searching
            onActed: field.goOn()
        }

        // Why the catalog is not among the results.
        Item {
            id: problem
            y: parent.height - height
            width: parent.width
            height: 44
            visible: root.search.problem !== "" && root.search.emptyText === ""
            Accessible.role: Accessible.AlertMessage
            Accessible.name: root.search.problem

            Rectangle {
                width: parent.width
                height: 1
                color: Tokens.hairline
            }
            Glyph {
                id: sign
                x: 20
                anchors.verticalCenter: parent.verticalCenter
                glyph: Theme.icon.offline
                color: Tokens.warning
            }
            Label {
                x: sign.x + sign.width + 12
                width: parent.width - x - 20
                anchors.verticalCenter: parent.verticalCenter
                text: root.search.problem
                elide: Text.ElideRight
                color: Tokens.secondary
                Accessible.ignored: true
            }
        }
    }
}
