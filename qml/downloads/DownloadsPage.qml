pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// Descargas, by series as in Steam: the queue's own controls, the series on top over its art with
// the speed of the last minutes, the other ones transferring, the ones in line, what was left for
// later and the finished ones. Each unfolds into its episodes, with their stills or in one line each.
Item {
    id: page

    required property AppController app
    readonly property bool underTabs: true
    readonly property DownloadsView downloads: app.downloads
    readonly property LaterView later: app.later
    readonly property LibraryModel library: app.library
    readonly property bool compact: app.settings.downloadEpisodesStyle === "compact"
    readonly property bool led: downloads.headerMode !== DownloadsView.Idle
    readonly property bool empty: !led && downloads.active.count === 0 && downloads.queue.count === 0
                                  && later.count === 0 && downloads.completed.count === 0
    // With nothing in line, what the library is missing.
    readonly property bool pending: downloads.queue.count === 0 && library.pendingCount > 0

    signal browseCatalog()
    signal openAnime(string slug)

    // INI settings come back as text.
    property bool activeFolded: String(app.settings.value("downloads/activeFolded", false)) === "true"
    property bool queueFolded: String(app.settings.value("downloads/queueFolded", false)) === "true"
    property bool laterFolded: String(app.settings.value("downloads/laterFolded", false)) === "true"
    property bool completedFolded: String(app.settings.value("downloads/completedFolded", false)) === "true"
    property bool pendingFolded: false
    onPendingFoldedChanged: release()
    onCompactChanged: release()
    onActiveFoldedChanged: app.settings.setValue("downloads/activeFolded", activeFolded)
    onQueueFoldedChanged: app.settings.setValue("downloads/queueFolded", queueFolded)
    onLaterFoldedChanged: app.settings.setValue("downloads/laterFolded", laterFolded)
    onCompletedFoldedChanged: app.settings.setValue("downloads/completedFolded", completedFolded)

    // Unfolded series, by slug; kept while a series moves between sections.
    property var expanded: ({})
    function toggle(slug) {
        release()
        const next = Object.assign({}, expanded)
        if (next[slug])
            delete next[slug]
        else
            next[slug] = true
        expanded = next
    }

    // Asked only when something downloaded is lost with it.
    function askCancel(slug, name, consequence, count) {
        if (!consequence) {
            downloads.cancelSeries(slug)
            return
        }
        const what = count === 1 ? "Cancelar 1 episodio" : "Cancelar " + Theme.count(count) + " episodios"
        confirm.ask("¿" + what + " de " + name + "?", consequence, what, "Seguir descargando",
                    () => page.downloads.cancelSeries(slug), true)
    }
    function askCancelEpisode(taskId, label, name, partial) {
        if (!partial) {
            downloads.cancel(taskId)
            return
        }
        const what = "Cancelar el " + label.toLowerCase()
        confirm.ask("¿" + what + " de " + name + "?", "Se borrarán los " + partial + " descargados.", what,
                    "Seguir descargando", () => page.downloads.cancel(taskId), true)
    }
    function askRemove(slug, name, files, diskText) {
        if (files === 0) {
            downloads.forgetSeries(slug)
            return
        }
        removeDialog.ask("¿Quitar " + name + " de Descargas?", diskText + " en disco.",
                         bin => bin ? downloads.trashSeries(slug) : downloads.forgetSeries(slug))
    }

    // ---- Choosing several series, for one action on all of them

    readonly property bool selecting: picks.count > 0
    readonly property bool selectionBarVisible: selecting
    DownloadsSelection {
        id: picks
        downloads: page.downloads
        later: page.later
        onRemovalAsked: (question, detail, action) => {
            if (section === DownloadsSelection.Line)
                confirm.ask(question, detail, action, "Seguir descargando", () => confirmRemoval(), true)
            else
                removeDialog.ask(question, detail, bin => confirmRemoval(bin))
        }
    }
    // By the menu of a series: the keyboard stays on it, for Esc and the space bar.
    function chooseBy(part, slug) {
        picks.choose(part, slug)
        const reason = InputModality.reason
        if (part === DownloadsSelection.Line && slug === downloads.headerSlug)
            lead.focusTitle(reason)
        else
            parts.some(section => section.part === part && section.focusSeries(slug, reason))
    }
    // All of the section with the keyboard or, without it there, of the one that is being chosen
    // from or the first one with something.
    function chooseAll() {
        const open = parts.filter(section => section.open)
        const within = open.find(section => holds(focused, section))
        const leads = led && (within === undefined ? holds(focused, lead) || holds(focused, leadFold) || !selecting : false)
        picks.chooseAll(within !== undefined ? within.part : leads ? DownloadsSelection.Line
                            : selecting ? picks.section : open[0]?.part ?? DownloadsSelection.None)
        // For Esc to let go of them.
        if (!holds(focused, page))
            page.forceActiveFocus(InputModality.reason)
    }
    Keys.onEscapePressed: event => {
        event.accepted = selecting
        picks.clear()
    }
    Keys.onDeletePressed: event => {
        event.accepted = selecting
        if (selecting)
            picks.remove()
    }
    Shortcut {
        enabled: page.visible && (page.led || page.parts.some(section => section.open))
        sequences: [StandardKey.SelectAll]
        onActivated: page.chooseAll()
    }

    // Who had the keyboard in the page before the bar took it, and its place: it goes back there with
    // the bar.
    property Item seat: null
    property SeriesSection seatPart: null
    property int seatIndex: 0
    property bool barHeld: false
    onSelectingChanged: {
        scroll.makeRoom()
        if (!selecting && barHeld)
            Qt.callLater(leaveBar)
    }
    function leaveBar() {
        barHeld = false
        if (selecting || holds(focused, page) && focused.enabled)
            return
        const reason = InputModality.reason
        if (seat !== null && seat.visible && seat.enabled)
            seat.forceActiveFocus(reason)
        else if (seatPart?.open)
            seatPart.focusRow(seatIndex, reason)
        else if (led)
            lead.focusTitle(reason)
        else
            header.focusFirst(reason)
    }

    // ↑ and ↓ go from a section to the next one open.
    readonly property list<SeriesSection> parts: [activeSection, queueSection, laterSection, completedSection]
    function step(section, way) {
        for (let i = parts.indexOf(section) + way; i >= 0 && i < parts.length; i += way) {
            if (parts[i].open) {
                parts[i].focusRow(way < 0 ? 1e6 : 0, way < 0 ? Qt.BacktabFocusReason : Qt.TabFocusReason)
                return
            }
        }
    }
    // The keyboard follows a series to its new section, or stays where it was.
    function refocus(section, slug, index) {
        const reason = InputModality.reason
        for (const part of parts) {
            if (part.focusSeries(slug, reason))
                return
        }
        if (!section.focusRow(index, reason))
            header.focusFirst(reason)
    }

    // The series on top goes, or changes under the keyboard: that button is not there any more.
    readonly property Item focused: Window.activeFocusItem
    property Item leadSeat: null
    property bool leadHeld: false
    readonly property bool leadLost: visible && leadHeld && (!led || leadSeat === null || !leadSeat.visible)
                                     && (focused === null || !focused.visible || holds(lead, focused)
                                         || holds(focused, lead) || holds(focused, leadFold))
    function holds(item, outer) {
        for (let up = item; up !== null; up = up.parent) {
            if (up === outer)
                return true
        }
        return false
    }
    onFocusedChanged: {
        if (holds(focused, chosenBar)) {
            barHeld = true
        } else if (holds(focused, page)) {
            barHeld = false
            seat = focused
            seatPart = parts.find(section => holds(focused, section)) ?? null
            seatIndex = seatPart?.indexHolding(focused) ?? 0
        }
        if (holds(focused, lead) || holds(focused, leadFold)) {
            leadSeat = focused
            leadHeld = true
        } else if (holds(focused, page)) {
            leadHeld = false
        } else if (leadSeat !== null && leadSeat.visible && holds(lead, focused)) {
            leadHeld = false // let go with a click
        }
    }
    onLeadLostChanged: if (leadLost) Qt.callLater(rescue)
    function rescue() {
        if (!leadLost)
            return
        leadHeld = false
        const reason = InputModality.reason
        if (led) {
            lead.focusEpisodes(reason)
            return
        }
        if (activeSection.open)
            activeSection.focusRow(0, reason)
        else if (queueSection.open)
            queueSection.focusRow(0, reason)
        else if (laterSection.open)
            laterSection.focusRow(0, reason)
        else if (completedSection.open && (downloads.finishedSome || pendingRows.count === 0))
            completedSection.focusRow(0, reason)
        else if (pendingRows.count > 0)
            (pendingRows.itemAt(0) as PendingRow).focusRow(reason)
        else
            header.focusFirst(reason)
    }

    // Further down, what is read stays where it is while series come and go above it: the row at the
    // pointer or, without it, the first one on view.
    property Item anchor: null
    readonly property real anchorTop: topOf(anchor)
    property real anchorSeen: 0
    property bool anchoring: false
    // Over the tabs it points at nothing of the page.
    readonly property bool pointed: over.hovered && over.point.position.y >= Tokens.topBarHeight
    readonly property var lists: [activeSection.repeater, queueSection.repeater, laterSection.repeater]
        .concat(downloads.finishedSome ? [completedSection.repeater, pendingRows]
                                       : [pendingRows, completedSection.repeater])
    function topOf(item) {
        let top = 0
        for (let up = item; up !== null && up !== scroll.contentItem; up = up.parent)
            top += up.y
        return top
    }
    function hold(row) {
        anchoring = true
        anchor = row
        anchorSeen = anchorTop
        anchoring = false
    }
    onAnchorTopChanged: {
        if (anchoring || anchor === null)
            return
        const moved = anchorTop - anchorSeen
        anchorSeen = anchorTop
        scroll.contentY = Math.max(0, scroll.contentY + moved)
    }
    function pickAnchor() {
        if (released.running)
            return
        const at = scroll.contentY + (pointed ? over.point.position.y : Tokens.topBarHeight)
        hold(scroll.contentY > 0 && at >= sections.y + leadFold.y + leadFold.height ? rowAt(at) : null)
    }
    // The first row that ends below there, or the last one.
    function rowAt(at) {
        let last = null
        for (const rows of lists) {
            let low = 0
            let high = rows.count
            while (low < high) {
                const middle = (low + high) >> 1
                const row = rows.itemAt(middle)
                if (topOf(row) + row.height > at)
                    high = middle
                else
                    low = middle + 1
            }
            if (low < rows.count)
                return rows.itemAt(low)
            last = rows.itemAt(rows.count - 1) ?? last
        }
        return last
    }
    // What a person unfolds or moves takes the place it needs.
    function release() {
        hold(null)
        released.restart()
    }
    function anchorGone(rows, row, index) {
        if (row !== anchor)
            return
        if (pointed)
            release()
        else
            hold(rows.itemAt(index))
    }
    Timer {
        id: released
        interval: Tokens.medium + 60
        onTriggered: page.pickAnchor()
    }
    HoverHandler {
        id: over
        onHoveredChanged: Qt.callLater(page.pickAnchor)
        onPointChanged: Qt.callLater(page.pickAnchor)
    }

    Backdrop {
        readonly property real remaining: Math.max(0, 1 - scroll.contentY / 150)

        width: parent.width
        height: Math.min(470, header.height + lead.height - lead.overhang + 120)
        y: -scroll.contentY
        // Quieter than on an anime's page: here it goes under controls and figures.
        strength: remaining * (Tokens.dark ? 0.52 : 0.46)
        visible: page.led && strength > 0 && !Tokens.contrast
        source: page.downloads.headerBackdrop
        fallback: page.downloads.headerPoster
        clearTop: 0.2
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        clip: true
        contentWidth: width
        contentHeight: whole + room
        boundsBehavior: Flickable.StopAtBounds
        // A mouse drag moves a series or takes a file, not the page; the wheel scrolls it.
        acceptedButtons: Qt.NoButton
        onContentYChanged: {
            Qt.callLater(page.pickAnchor)
            Qt.callLater(makeRoom)
        }
        ScrollBar.vertical: ScrollBar { topPadding: Tokens.topBarHeight + 3 }

        // Under the last row there is room for the bar of the chosen ones. As the bar goes that stays
        // for as long as it is on view: nothing moves for it.
        readonly property real whole: sections.y + sections.height + 40
        property real room: 0
        function makeRoom() {
            room = page.selecting ? 44 : Math.max(0, Math.min(room, contentY + height - whole))
        }
        onWholeChanged: Qt.callLater(makeRoom)
        onHeightChanged: Qt.callLater(makeRoom)
        // What it covers.
        readonly property real pinnedBottom: page.selecting ? 60 : 0

        Column {
            id: sections
            x: 32
            y: Tokens.topBarHeight + 24
            width: Math.min(1400, Math.max(0, scroll.width - 64))
            spacing: 26

            readonly property real viewTop: scroll.contentY - y

            DownloadsHeader {
                id: header
                width: parent.width
                downloads: page.downloads
                settings: page.app.settings
                onFolderRequested: page.app.openDownloadFolder()
            }

            LeadSeries {
                id: lead
                visible: page.led
                width: parent.width
                beyond: scroll.width - sections.x - width
                downloads: page.downloads
                settings: page.app.settings
                selection: picks
                expanded: page.expanded[page.downloads.headerSlug] === true
                onToggled: page.toggle(page.downloads.headerSlug)
                onAnimeRequested: page.openAnime(page.downloads.headerSlug)
                onMenuRequested: (row, anchor) => seriesMenu.showFor(row, anchor, false, lead.chosen)
                onLimitRequested: header.openLimit()
            }

            Item {
                id: leadFold
                property real shown: page.led && lead.expanded ? 1 : 0

                width: parent.width
                height: leadEpisodes.item ? Math.round(leadEpisodes.implicitHeight * shown) : 0
                visible: height > 0
                opacity: shown
                clip: shown < 1
                Behavior on shown { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

                Loader {
                    id: leadEpisodes
                    active: page.led && lead.expanded || leadFold.shown > 0
                    width: parent.width
                    sourceComponent: EpisodeList {
                        episodes: page.downloads.headerTasks
                        downloads: page.downloads
                        slug: page.downloads.headerSlug
                        compact: page.compact
                        narrow: width < 900
                        viewTop: sections.viewTop - leadFold.y
                        viewHeight: scroll.height
                        onMenuRequested: (episode, anchor) => {
                            taskMenu.series = page.downloads.headerTitle
                            taskMenu.showFor(episode, anchor)
                        }
                        onCancelRequested: episode => page.askCancelEpisode(episode.taskId, episode.label,
                                                                            page.downloads.headerTitle, episode.partial)
                    }
                }
            }

            component Section: SeriesSection {
                id: section
                width: sections.width
                view: scroll
                viewTop: sections.viewTop - y
                downloads: page.downloads
                selection: picks
                compact: page.compact
                unfolded: page.expanded
                onSeriesToggled: slug => page.toggle(slug)
                onMenuRequested: (row, anchor) => {
                    if (section.later)
                        laterMenu.showFor(row, anchor)
                    else
                        seriesMenu.showFor(row, anchor, finished, row.chosen)
                }
                onEpisodeMenuRequested: (series, episode, anchor) => {
                    if (section.later) {
                        laterMenu.showForEpisode(episode, anchor)
                        return
                    }
                    taskMenu.series = series
                    taskMenu.showFor(episode, anchor)
                }
                onEpisodeCancelRequested: (series, episode) => {
                    if (section.later)
                        section.later.removeEpisode(episode.taskId)
                    else
                        page.askCancelEpisode(episode.taskId, episode.label, series, episode.partial)
                }
                onStepped: way => page.step(section, way)
                onReordered: page.release()
                onRowGone: (row, index) => page.anchorGone(section.repeater, row, index)
                steady: row => page.anchor !== null && row !== null && !(row === page.anchor && page.pointed)
                               && page.topOf(row) <= page.anchorTop
                onFocusLeft: (slug, index) => Qt.callLater(page.refocus, section, slug, index)
            }

            // Of the whole line, whatever is folded: beside what is next or, with nothing next, the rest.
            component LineLeft: Label {
                text: page.downloads.lineLeftText
                color: Tokens.secondary
                font.features: ({ "tnum": 1 })
            }

            Section {
                id: activeSection
                title: "También descargando"
                tools: LineLeft { visible: page.downloads.queue.count === 0 }
                series: page.downloads.active
                folded: page.activeFolded
                onFoldToggled: {
                    page.release()
                    page.activeFolded = !page.activeFolded
                }
            }
            Section {
                id: queueSection
                title: "A continuación"
                tools: LineLeft {}
                series: page.downloads.queue
                sortable: true
                folded: page.queueFolded
                onFoldToggled: {
                    page.release()
                    page.queueFolded = !page.queueFolded
                }
            }
            Section {
                id: laterSection
                title: "Más tarde"
                series: page.later.series
                later: page.later
                folded: page.laterFolded
                onFoldToggled: {
                    page.release()
                    page.laterFolded = !page.laterFolded
                }
                tools: LaterTools {
                    later: page.later
                    unfolded: !page.laterFolded
                }
            }

            // What just finished goes before what is missing: "Para descargar" changes its place with the
            // first one to finish, and the keyboard goes with it.
            Item {
                id: pendingAbove
                width: parent.width
                height: page.pending && !page.downloads.finishedSome ? pendingSection.height : 0
            }
            Column {
                id: pendingSection
                parent: page.downloads.finishedSome ? pendingBelow : pendingAbove
                visible: page.pending
                width: parent.width
                spacing: 2

                SectionHeading {
                    width: parent.width
                    title: "Para descargar"
                    count: page.library.downloadCount
                    folded: page.pendingFolded
                    onToggled: page.pendingFolded = !page.pendingFolded

                    Button {
                        visible: page.library.pendingCount > 1
                        highlighted: page.empty
                        text: Theme.downloadLabel(Theme.count(page.library.pendingCount) + " episodios")
                        icon.source: Theme.source(Theme.icon.download)
                        icon.width: 14
                        icon.height: 14
                        onClicked: page.library.downloadPending()
                    }
                }
                Repeater {
                    id: pendingRows
                    onItemRemoved: (index, item) => page.anchorGone(pendingRows, item, index)
                    model: page.pending && !page.pendingFolded ? page.library.downloadShelf : null
                    delegate: PendingRow {
                        width: sections.width
                        compact: page.compact
                        onOpened: page.openAnime(slug)
                        onDownloadRequested: page.library.downloadPendingOf(slug)
                    }
                }
            }

            Section {
                id: completedSection
                title: "Completadas"
                series: page.downloads.completed
                finished: true
                folded: page.completedFolded
                onFoldToggled: {
                    page.release()
                    page.completedFolded = !page.completedFolded
                }
                tools: Row {
                    rightPadding: -emptying.margin // its text ends where the page does

                    Button {
                        id: emptying
                        flat: true
                        text: "Vaciar la lista"
                        Accessible.name: "Vaciar la lista de completadas"
                        onClicked: page.downloads.clearCompleted()
                    }
                }
            }

            Item {
                id: pendingBelow
                width: parent.width
                height: page.pending && page.downloads.finishedSome ? pendingSection.height : 0
            }

            EmptyState {
                visible: page.empty && !page.pending
                width: parent.width
                topPadding: Math.max(24, Math.round((scroll.height - 420) / 2) - 60)
                glyph: Theme.icon.download
                title: "No hay descargas en cola"
                action: "Explorar el catálogo"
                onActed: page.browseCatalog()
            }
        }
    }

    TabsScrim {
        width: parent.width
        veil: Math.max(0, Math.min(1, scroll.contentY / 60))
    }

    RisingBar {
        id: chosenBar
        up: page.selecting
        sourceComponent: ChosenSeries {
            available: page.width - 2 * Theme.section
            selection: picks
        }
    }

    SeriesMenu {
        id: seriesMenu
        downloads: page.downloads
        onAnimeRequested: slug => page.openAnime(slug)
        onChooseRequested: slug => page.chooseBy(finished ? DownloadsSelection.Completed : DownloadsSelection.Line, slug)
        onCancelRequested: (slug, name, consequence, count) => page.askCancel(slug, name, consequence, count)
        onRemoveRequested: (slug, name, files, diskText) => page.askRemove(slug, name, files, diskText)
    }
    TaskMenu {
        id: taskMenu
        property string series
        downloads: page.downloads
        onCancelRequested: (taskId, label, partial) => page.askCancelEpisode(taskId, label, series, partial)
    }

    LaterMenu {
        id: laterMenu
        later: page.later
        onAnimeRequested: slug => page.openAnime(slug)
        onChooseRequested: slug => page.chooseBy(DownloadsSelection.Later, slug)
    }
    // How much it takes is looked for while it is there to be read.
    Binding {
        target: page.later
        property: "active"
        value: page.visible && !page.laterFolded && page.downloads.windowShown
    }

    ConfirmDialog { id: confirm }

    ModalDialog {
        id: removeDialog

        property string detail
        // Told whether the files go to the bin too.
        property var action: null

        function ask(question, detail, action) {
            title = question
            removeDialog.detail = detail
            removeDialog.action = action
            open()
        }

        width: Math.min(Math.max(520, implicitFooterWidth), parent.width - 48)
        onOpened: removeButton.forceActiveFocus(InputModality.reason)
        onAccepted: action(false)

        Label {
            width: removeDialog.availableWidth
            text: removeDialog.detail
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }

        footer: DialogFoot {
            Button {
                id: removeButton
                highlighted: true
                text: "Quitar de la lista"
                onClicked: removeDialog.accept()
            }
            Button {
                id: trashSeriesButton
                text: "Mover a la Papelera"
                onClicked: {
                    removeDialog.close()
                    removeDialog.action(true)
                }
            }
            Button {
                id: removeCancelButton
                text: "Cancelar"
                onClicked: removeDialog.reject()
            }
        }
    }
}
