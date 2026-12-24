pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The search over everything (Ctrl+K), over whatever is on screen. The keyboard stays in its field
// all the time: the arrows walk the results from there, Enter does what the current one says and
// Esc gives the keyboard back to what had it. It keeps its size, so that nothing in it moves with
// what it finds.
ModalDialog {
    id: root

    required property AppController app
    // The window, whose pages the results open.
    required property var shell
    readonly property SearchView search: app.search
    readonly property int margin: 8

    // The first word of an action's id is its kind.
    function verbOf(kind, id) {
        return kind === "work" ? "Ver ficha"
               : ({ page: "Ir a la página", filter: "Filtrar la biblioteca", settings: "Abrir ajustes" })[id.split(".")[0]] ?? ""
    }
    function glyphOf(id) {
        return ({ "page.library": Theme.icon.library, "page.catalog": Theme.icon.grid,
                  "page.schedule": Theme.icon.schedule, "page.downloads": Theme.icon.download,
                  "page.storage": "eda2", "page.history": "e81c", "page.statistics": "e9d2",
                  "page.year": Theme.icon.star, "filter.archive": "e7b8", "downloads.folder": Theme.icon.folder,
                  "queue.toggle": app.downloads.queueRunning ? Theme.icon.pause : Theme.icon.play,
                  "catalog.search": "e721" })[id]
               ?? (id.startsWith("filter.") ? Theme.icon.list : Theme.icon.settings)
    }

    // What was typed, on the catalog's own page.
    function searchCatalog() {
        const text = search.query.trim()
        close()
        shell.searchCatalog(text)
    }
    // The library as posters, by one of its filters.
    function showFilter(filter) {
        shell.showPage(0)
        app.library.archivedOnly = false
        app.library.filter = filter
        shell.libraryPage.select("")
        shell.libraryPage.showGrid = true
    }
    function run(id, text) {
        const page = ({ "page.catalog": 1, "page.schedule": 2, "page.downloads": 3 })[id]
        if (page !== undefined) {
            shell.showPage(page)
        } else if (id === "page.library") {
            shell.showPage(0)
            shell.libraryPage.select("")
        } else if (id === "page.history" || id === "page.statistics" || id === "page.year") {
            shell.showPage(0)
            shell.libraryPage.openHistory(id.slice(5))
        } else if (id === "page.storage") {
            shell.settings().openAt("storage")
        } else if (id === "filter.towatch") {
            showFilter(LibraryModel.ToWatch)
        } else if (id === "filter.watchlater") {
            showFilter(LibraryModel.WatchLater)
        } else if (id === "filter.archive") {
            shell.showPage(0)
            app.library.archivedOnly = true
            shell.libraryPage.select("")
        } else if (id.startsWith("settings.")) {
            shell.settings().openAt(id.slice(9))
        } else if (id === "catalog.search") {
            shell.searchCatalog(text)
        } else if (id === "queue.toggle") {
            // Done already, by the app: this says it.
            app.message(app.downloads.queueRunning ? "Cola reanudada" : "Cola en pausa", false)
        }
    }
    // Closed first: the place that opens is reached from the one under the panel, and goes back to it.
    Connections {
        target: root.search
        function onWorkRequested(slug) {
            root.close()
            root.shell.openAnime(slug)
        }
        function onActionRequested(id, text) {
            root.close()
            root.run(id, text)
        }
        function onCurrentChanged() { list.show(root.search.current) }
        function onQueryChanged() { list.positionViewAtBeginning() }
    }

    objectName: "searchPanel"
    width: Math.min(640, (parent?.width ?? 820) - 64)
    height: Math.min(560, (parent?.height ?? 600) - 80)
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
        field.text = ""
        root.search.open()
        list.forceLayout()
    }
    Component.onCompleted: ready()
    onClosed: ready()
    onAboutToShow: {
        ready()
        list.positionViewAtBeginning()
        field.forceActiveFocus(Qt.PopupFocusReason)
    }

    contentItem: Item {
        TextField {
            id: field

            function press(row) {
                if (row >= 0)
                    root.search.activate(row)
                else if (root.search.emptyText !== "")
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
            placeholderText: "Buscar anime, páginas y acciones"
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
                source: "image://glyph/e721"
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
                currentIndex = row
                if (row <= 0) // with its section's name
                    positionViewAtBeginning()
                else
                    positionViewAtIndex(row, ListView.Contain)
            }

            objectName: "searchResults"
            y: field.height + 1
            width: parent.width
            height: parent.height - y - (problem.visible ? problem.height : 0)
            clip: true
            model: root.search
            // In the list, and not its margin: the view goes back to its beginning with it.
            header: Item { height: 4 }
            bottomMargin: root.margin
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: false
            highlightFollowsCurrentItem: false
            ScrollBar.vertical: ScrollBar {}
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
                glyph: kind === "work" ? "" : root.glyphOf(resultId)
                onClicked: root.search.activate(index)
            }
        }

        EmptyState {
            anchors.horizontalCenter: parent.horizontalCenter
            y: field.height + Math.max(32, (parent.height - field.height - height) * 0.4)
            width: Math.min(parent.width - 64, 440)
            visible: root.search.emptyText !== ""
            title: root.search.emptyText
            detail: root.search.problem
            action: "Buscar en el catálogo"
            onActed: root.searchCatalog()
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
