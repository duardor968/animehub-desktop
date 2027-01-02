pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// One anime: over its art, whose page it is and what to do with it; then its episodes, the next
// ones as cards and the rest in rows, fifty at a time, with what there is to know of it beside them
// (under them on a narrow window). It begins under the window's tabs.
Item {
    id: page

    required property AnimeView view
    // {text, go}: the start of the tab it is in, and the franchise it belongs to in the library.
    property var home: null
    property var franchise: null

    readonly property bool underTabs: true

    // Back to where the person was, as the window's ← does.
    signal back()
    signal genreSelected(string slug)

    // «Elegir episodios…»: every card and row chooses, until it is left or used.
    property bool choosing: false
    readonly property bool selecting: choosing || view.episodes.selectedCount > 0

    // ---- Measures

    readonly property real side: Theme.section
    readonly property real contentWidth: Math.max(0, Math.min(width - 2 * side, 1180))
    readonly property bool sideBySide: contentWidth >= 900
    readonly property real mainWidth: sideBySide ? contentWidth - 300 - 44 : contentWidth
    readonly property int cardColumns: mainWidth >= 560 ? 3 : 2
    readonly property real cardWidth: Math.floor((mainWidth - (cardColumns - 1) * 20) / cardColumns)
    // What the window's tabs cover, where the page does begin at the window's top.
    property real clear: Tokens.topBarHeight
    // The list beside the page, which the art's colours reach under.
    readonly property real leftZone: Math.max(0, (ApplicationWindow.window?.width ?? width) - width)
    readonly property bool hasBanner: String(view.backdropUrl) !== ""
    // Cinematic on a tall window, no more than it needs on a low one: the episodes are what the
    // person comes for. Of the window, not of the page: the download bar, once it comes, takes its
    // room from the page, and what was pressed stays under the pointer.
    function heroHeight(needed) {
        const tall = ApplicationWindow.window?.height ?? height
        return Math.round(Math.max(needed, Math.min(tall * (hasBanner ? 0.48 : 0.40), hasBanner ? 480 : 380)))
    }
    readonly property real scrolledBy: list.contentY - list.originY

    function measure() { clear = Math.max(0, Tokens.topBarHeight - mapToItem(null, 0, 0).y) }
    onHeightChanged: measure()
    onVisibleChanged: if (visible) measure()
    Component.onCompleted: measure()

    // ---- The way back

    // Where the window was before, by its name; without that, the place above.
    readonly property var origin: ApplicationWindow.window?.origin ?? franchise ?? home
    // Inside Catálogo when ← leads elsewhere, offer a direct return to the catalog grid.
    readonly property var catalogHome: home?.catalogHome === true && origin !== null
                                       && origin.catalogHome !== true ? home : null

    // How each anime was left, for coming back to it, by slug: {row, by, span, watched}. The row under
    // the tabs and how far past its start the view was, as where a row is in the list changes with
    // what is over it; an anime left at its top has none.
    property var places: ({})
    property string shownSlug: view.slug
    // A new anime starts at its top; its header settles as pictures and texts arrive, so it is
    // kept there until the person scrolls.
    property bool scrolled: false

    function keepPlace() {
        const row = Math.max(0, list.indexAt(1, list.contentY + clear))
        const item = list.itemAtIndex(row)
        if (scrolledBy > 0)
            places[shownSlug] = { row: row, by: list.contentY - (item?.y ?? list.originY),
                                  span: view.episodes.page, watched: view.episodes.showWatched }
        else
            delete places[shownSlug]
    }
    function restorePlace(slug) {
        const place = places[slug]
        if (view.slug !== slug || scrolled || !place)
            return
        view.episodes.page = place.span
        view.episodes.showWatched = place.watched
        scrolled = true
        returning = place
        returns = true
        settle()
    }
    // Where it is going back to, until the person moves it: a page still arriving is shorter than
    // that, and gets longer and shorter as its rows are made.
    property var returning: null
    property bool returns: false
    function land() {
        if (!returns)
            return
        wheelScroll.cancelAnimation()
        list.forceLayout()
        if (returning.row < list.count && !list.itemAtIndex(returning.row))
            list.positionViewAtIndex(returning.row, ListView.Beginning)
        const end = Math.max(list.originY, list.originY + list.contentHeight - list.height)
        list.contentY = Math.min((list.itemAtIndex(returning.row)?.y ?? list.originY) + returning.by, end)
    }
    // The person, or what they asked for, has it somewhere else.
    function moved() {
        scrolled = true
        returns = false
    }

    Connections {
        target: page.view
        function onSlugChanged() {
            const returning = Boolean(page.ApplicationWindow.window?.travelling)
            const slug = page.view.slug
            wheelScroll.cancelAnimation()
            confirm.close()
            page.keepPlace()
            page.shownSlug = slug
            page.scrolled = false
            page.choosing = false
            page.sought = -1
            page.held = null
            page.returns = false
            page.settle()
            list.positionViewAtBeginning()
            if (returning)
                Qt.callLater(page.restorePlace, slug)
        }
        function onNextSeasonRequested(slug, play) {
            page.openAnime(slug)
            if (play)
                page.ApplicationWindow.window?.app.continueWatching(slug)
        }
        function onCancelConfirmationNeeded(number, question, detail) {
            const view = page.view
            const several = number < 0 && !view.single
            const count = several ? view.unfinishedCount : 0
            const scope = !several ? "Cancelar la descarga"
                          : count === 0 ? "Cancelar descargas"
                          : count === 1 ? "Cancelar 1 episodio" : "Cancelar " + Theme.count(count) + " episodios"
            const kept = !several || view.onDiskCount === 0 ? ""
                         : view.onDiskCount === 1 ? " El episodio ya completado se queda en disco."
                         : " Los " + Theme.count(view.onDiskCount) + " episodios ya completados se quedan en disco."
            confirm.ask(count > 0 ? "¿" + scope + " de " + view.title + "?" : question, detail + kept, scope,
                        "Seguir descargando", () => {
                if (number < 0)
                    view.cancelSeries(true)
                else
                    view.cancelDownload(number, true)
            }, true)
        }
    }

    // ---- What the window calls, and the keyboard

    function focusTitle(reason) { head?.hero.focusTitle(reason ?? InputModality.reason) }

    // Main.qml opens it in the library when it is there, else in the catalog.
    function openAnime(slug) { ApplicationWindow.window?.openAnime(slug) }
    function copyText(text, outcome) {
        const app = page.ApplicationWindow.window.app // qmllint disable missing-property
        app.copyToClipboard(text)
        app.message(outcome, false)
    }

    // Brings an episode into view and gives it the keyboard, as soon as it is there: what opened
    // the page for it calls this after opening it.
    function showEpisode(number) {
        sought = number
        seek()
    }
    // The one asked for while the episodes are still on their way, or -1.
    property real sought: -1
    function seek() {
        if (sought < 0)
            return
        const episodes = view.episodes
        if (view.single || !episodes.reveal(sought)) {
            if (!view.refreshing)
                sought = -1
            return
        }
        const number = sought
        sought = -1
        wheelScroll.cancelAnimation()
        moved()
        // Once the header has the height it will have.
        Qt.callLater(() => {
            const card = episodes.next.rowOf(number)
            const row = card >= 0 ? episodes.rows.rowOfCards() : episodes.rows.rowOf(number)
            if (row < 0)
                return
            wheelScroll.cancelAnimation()
            list.positionViewAtIndex(row, ListView.Center)
            list.forceLayout()
            list.positionViewAtIndex(row, ListView.Center)
            // With its frame, whatever brought the person here: which one it is has to show.
            page.enterEpisode(row, card, Qt.ShortcutFocusReason)
        })
    }
    Connections {
        target: page.view.episodes
        function onCountChanged() { page.seek() }
    }
    Connections {
        target: page.view
        function onLoadingChanged() { page.seek() }
    }

    function clearSelection() {
        view.episodes.clearSelection()
        choosing = false
    }

    // The head of the episodes just under the tabs.
    function showEpisodes() {
        wheelScroll.cancelAnimation()
        moved()
        const end = list.originY + list.contentHeight + list.bottomMargin - list.height
        list.contentY = Math.max(list.originY, Math.min(head.y + head.episodesY - clear - bar.height - 8, end))
    }

    Keys.onEscapePressed: selecting ? clearSelection() : back()
    Keys.onPressed: event => {
        const leap = list.height - list.pinnedTop - 88
        const by = { [Qt.Key_PageDown]: leap, [Qt.Key_PageUp]: -leap, [Qt.Key_End]: list.contentHeight,
                     [Qt.Key_Home]: -list.contentHeight }[event.key]
        if (by === undefined)
            return
        event.accepted = true
        wheelScroll.cancelAnimation()
        moved()
        const end = list.originY + list.contentHeight + list.bottomMargin - list.height
        list.contentY = Math.max(list.originY, Math.min(list.contentY + by, end))
    }

    // What the keyboard reaches comes into view by itself (FocusPath), but for what is laid over the
    // list, which has no list to scroll: this one does it for it.
    Connections {
        target: page.Window.window
        function onActiveFocusItemChanged() {
            const item = page.Window.activeFocusItem
            if (!page.visible)
                return
            page.hold(item)
            if (!item || !InputModality.keyboard)
                return
            for (let above = item; above; above = above.parent) {
                if (above === page.head?.hero)
                    return
                if (above === list.contentItem) {
                    page.moved()
                    return
                }
                if (above === about) {
                    Qt.callLater(page.reveal, item)
                    return
                }
            }
        }
    }
    function reveal(item) {
        const top = item.mapToItem(page, 0, 0).y
        const bottom = top + item.height
        const foot = height - Math.max(16, list.pinnedBottom)
        const over = list.pinnedTop + 16
        const by = top < over || item.height > foot - over ? top - over : Math.max(0, bottom - foot)
        if (by === 0)
            return
        wheelScroll.cancelAnimation()
        moved()
        const end = list.originY + list.contentHeight + list.bottomMargin - list.height
        list.contentY = Math.max(list.originY, Math.min(list.contentY + by, end))
    }

    // ---- The keyboard when what has it goes: the card of an episode now watched, the row that
    // becomes a card, the button that gives way to another. What takes its place gets it.

    // What had it last: {number, row, card} for an episode, {about} beside them, else {}. Kept while a
    // menu, a dialog, a notice or the bar of the chosen ones has it: it comes back from there.
    property var held: null
    function hold(item) {
        if (!item)
            return
        if (lost(item)) {
            if (held)
                Qt.callLater(giveBack)
            return
        }
        const overlay = page.Overlay.overlay
        for (let above = item, next = {}; above; above = above.parent) {
            const episode = (above as EpisodeRow) ?? (above as UpNextCard)
            if (episode)
                next = placeOf(episode.number)
            else if (above === about)
                next = { about: true }
            else if (above === page)
                held = next
            if (above === page || above === selectionBar || above === overlay)
                return
        }
        held = null
    }
    // A button keeps it when it is hidden.
    readonly property bool hidden: page.Window.activeFocusItem?.visible === false
    onHiddenChanged: if (hidden && held) Qt.callLater(giveBack)
    // On nothing that a person can press: a hidden button of the page or a scope of it left empty, or
    // what the page is in, up to the window's root. On nothing at all, it is another window that has it.
    function lost(item) {
        const holds = (outer, inner) => {
            while (inner && inner !== outer)
                inner = inner.parent
            return Boolean(inner)
        }
        return item ? holds(item, page) || holds(page, item) && (!item.visible || item instanceof ListView
                                                                 || item instanceof FocusScope)
                    : false
    }
    function placeOf(number) {
        const card = view.episodes.next.rowOf(number)
        return { number: number, card: card,
                 row: card >= 0 ? view.episodes.rows.rowOfCards() : view.episodes.rows.rowOf(number) }
    }
    function giveBack() {
        const window = page.Window.window
        if (!held || !page.visible || !lost(window?.activeFocusItem))
            return
        const was = held
        const reason = InputModality.reason
        held = null
        if (was.number !== undefined) {
            const place = placeOf(view.episodes.shownFrom(was.number))
            list.forceLayout()
            const stayed = place.number === was.number && place.row === was.row && place.card === was.card
            // One that has gone only because the person scrolled it far away is not brought back.
            if (stayed && place.row >= 0 && !list.itemAtIndex(place.row))
                return
            if (place.row >= 0) {
                enterEpisode(place.row, place.card, reason)
                return
            }
        }
        if (was.about)
            about.nextItemInFocusChain(true).forceActiveFocus(reason)
        else
            (bar.shown ? bar.actionsItem as AnimeActions : head?.tools)?.enter(reason)
    }
    // An episode by its row in the list and, if it is one of the next ones, its card there.
    function enterEpisode(row, card, reason) {
        if (!list.itemAtIndex(row)) {
            wheelScroll.cancelAnimation()
            list.positionViewAtIndex(row, ListView.Contain)
            list.forceLayout()
        }
        const item = list.itemAtIndex(row)
        if (card >= 0)
            (item as NextCards)?.enterCard(card, reason)
        else
            item?.enter(reason)
    }

    // Row `index` with the arrows: before the first, the last of the header; past the last, what
    // there is to know of the anime.
    function enterRow(index) {
        if (index < 0 || index >= list.count) {
            const from = index < 0 ? list.itemAtIndex(0) : about
            from.nextItemInFocusChain(index >= 0).forceActiveFocus(Qt.TabFocusReason)
            return
        }
        enterEpisode(index, index === view.episodes.rows.rowOfCards() ? 0 : -1, Qt.TabFocusReason)
    }

    // ---- The art

    Backdrop {
        x: -page.leftZone
        y: -page.scrolledBy
        width: parent.width + page.leftZone
        height: (page.head?.hero.height ?? 0) + 40
        // Fading as it goes: the text over it never ends on another part of the picture.
        strength: Math.max(0, 1 - page.scrolledBy / 150)
        visible: strength > 0 && !Tokens.contrast
        source: page.view.backdropUrl
        fallback: page.view.posterUrl
        leftZone: page.leftZone
    }

    // ---- The list

    // Typed, for what reads its parts.
    component Head: Column {
        id: headColumn
        readonly property alias hero: animeHero
        readonly property real episodesY: under.y + heading.y
        readonly property AnimeActions tools: (animeHero.roomy ? animeHero.tools : lone.item) as AnimeActions
        // Where the buttons of what to do with it end.
        readonly property real toolsEnd: (animeHero.roomy ? animeHero.toolsY : under.y + lone.y) + (tools?.buttonsHeight ?? 0)

        width: list.width
        onHeightChanged: page.settle()

        AnimeHero {
            id: animeHero
            x: page.side
            width: page.contentWidth
            height: page.heroHeight(needed) + extra
            view: page.view
            origin: page.origin
            catalogHome: page.catalogHome
            clear: page.clear
            overArt: page.hasBanner && !Tokens.contrast
            toolbar: actions
            onGenreSelected: slug => page.genreSelected(slug)
            onCopied: (text, outcome) => page.copyText(text, outcome)
        }
        Column {
            id: under
            x: page.side
            width: page.contentWidth
            topPadding: 24
            // A film goes straight on to what there is to know of it.
            bottomPadding: page.view.single && visibleChildren.length > 0 ? 28 : 0
            spacing: 24

            Loader {
                id: lone
                width: parent.width
                active: !animeHero.roomy
                visible: active
                sourceComponent: actions
            }
            OfflineNotice {
                width: page.mainWidth
                visible: page.view.offline && page.view.problem === ""
                since: page.view.savedSince
                busy: page.view.refreshing
                onActed: page.view.reload()
            }
            Notice {
                width: page.mainWidth
                visible: page.view.problem !== ""
                tone: Tokens.danger
                text: page.view.problem
                action: "Reintentar"
                busy: page.view.refreshing
                onActed: page.view.reload()
            }
            // On a narrow window what it is about comes before the episodes.
            Synopsis {
                width: parent.width
                visible: !page.sideBySide && !page.view.single && told
                view: page.view
                lines: 3
            }
            Column {
                id: heading
                width: page.mainWidth
                // Nothing is known of them without the network, which is said over this.
                visible: page.view.episodes.total > 0 ? !page.view.single
                         : page.view.problem === "" && (page.view.refreshing || !page.view.offline)
                bottomPadding: 6

                EpisodesHeading {
                    width: parent.width
                    height: Tokens.controlHeight
                    view: page.view
                    selecting: page.selecting
                    onMoved: page.showEpisodes()
                    onFoldToggled: page.fold()
                    onSelectionToggled: page.selecting ? page.clearSelection() : page.choosing = true
                }
                Label {
                    visible: page.view.loaded && !page.view.refreshing && page.view.episodes.total === 0
                    topPadding: 12
                    text: "Aún no hay episodios disponibles"
                    color: Tokens.muted
                }
                // On their way: the cards and the rows they will be.
                Loader {
                    active: page.view.refreshing && page.view.episodes.total === 0
                    visible: active
                    sourceComponent: Column {
                        Accessible.role: Accessible.StaticText
                        Accessible.name: "Cargando los episodios"
                        topPadding: 10
                        spacing: 24
                        CardBones {
                            lines: 1
                            perRow: page.cardColumns
                            cardWidth: page.cardWidth
                            ratio: 9 / 16
                        }
                        Repeater {
                            model: 3
                            Row {
                                spacing: 16
                                Bone { width: 128; height: 72; radius: 8 }
                                Column {
                                    topPadding: 20
                                    spacing: 10
                                    Bone { width: 160; height: 12 }
                                    Bone { width: 100; height: 10 }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    readonly property Head head: list.headerItem as Head

    // Its rows or its header have just changed of height.
    property bool settling: false
    function settle() {
        settling = true
        Qt.callLater(settled)
    }
    function settled() {
        stayAtTop()
        land()
        settling = false
    }
    function stayAtTop() {
        if (!scrolled)
            list.positionViewAtBeginning()
    }

    component Actions: AnimeActions {
        view: page.view
        selecting: page.selecting
        onChooseRange: rangeDialog.open()
        onChooseEpisodes: {
            page.choosing = true
            if (page.head.y + page.head.episodesY - list.contentY > page.height / 2)
                page.showEpisodes()
        }
        onAskAutoDownload: notify => confirm.ask("¿Descargar los episodios nuevos?",
            "Cuando salga un episodio de " + page.view.title + ", se descargará en " + page.view.downloadFolder
            + ". Se quita en este mismo menú.", "Activar", "Cancelar",
            () => page.view.setNews(notify, true))
        onEditSettings: settings.open()
        onAskPosition: episodeMenu.askPosition(page.view.firstNumber, page.view.title)
        onAskRemoval: removal.show([page.view.slug], page.view.title, page.view.archived)
        onRestoreAsked: {
            const app = page.ApplicationWindow.window.app
            if (!app.library.archive([page.view.slug], false))
                app.message(app.library.error, true)
        }
        onCopied: (text, outcome) => page.copyText(text, outcome)
    }
    Component {
        id: actions
        Actions {}
    }

    // The main one still at hand once those of the header have gone under it. The bar of the chosen
    // episodes does its work while they are chosen.
    PinnedBar {
        id: bar
        y: page.clear
        shown: page.head !== null && !page.selecting && page.view.loaded
               && page.head.y + page.head.toolsEnd - list.contentY <= page.clear + height
        title: page.view.title
        posterUrl: page.view.posterUrl
        margin: page.side
        span: page.contentWidth
        actions: Actions {
            room: bar.span - 150
            width: Math.min(buttonsWidth, room)
            brief: true
        }
        onYielded: reason => page.head?.tools?.enter(reason)
    }

    // Shows the watched ones or folds them away: what stays glides to its new place, a page at most.
    // Any other change of the rows is of the episodes, and is seen at once.
    function fold() {
        const place = () => {
            const row = list.itemAtIndex(list.unfolded)
            return row ? row.y - list.contentY : list.height
        }
        // One that was further down than what is seen comes in from its foot, with no wait.
        const was = Math.min(list.height, place() + list.glide) // it may still be on its way
        view.episodes.showWatched = !view.episodes.showWatched
        list.forceLayout()
        list.turned = 0
        list.shift = Math.max(-list.height, Math.min(list.height, was - place()))
        folding.restart()
    }
    NumberAnimation {
        id: folding
        target: list
        property: "turned"
        from: 0
        to: 1
        duration: Tokens.medium
        easing.type: Easing.OutCubic
    }

    Binding {
        target: page.view.episodes
        property: "cardCount"
        value: page.view.single ? 0 : page.cardColumns
    }

    ListView {
        id: list
        anchors.fill: parent
        clip: true
        // A film has no list: all of it is above and below.
        model: page.view.single ? null : page.view.episodes.rows
        boundsBehavior: Flickable.StopAtBounds
        // The wheel and the bar move it; the mouse drags episodes, not the page.
        acceptedButtons: Qt.NoButton
        // Made ahead, while nothing else is going on, so that a scroll finds them there.
        cacheBuffer: 1600
        currentIndex: -1
        keyNavigationEnabled: false
        // The watched ones on show, at its start; what comes after them has «glide» left to go.
        readonly property int unfolded: page.view.episodes.showWatched ? page.view.episodes.watchedBefore : 0
        property real shift: 0
        property real turned: 1
        readonly property real glide: shift * (1 - turned)
        // What is laid over its ends: the tabs and the bar under them, and the selection's.
        readonly property real pinnedTop: page.clear + bar.reach
        readonly property real pinnedBottom: page.selecting ? selectionBar.height + 24 : 0
        bottomMargin: pinnedBottom
        onMovementStarted: page.moved()
        onContentHeightChanged: page.settle()
        onOriginYChanged: page.stayAtTop()
        // It moves by itself while its rows settle; else, something in it was brought into view.
        onContentYChanged: if (!page.settling && (page.scrolled ? page.returns : contentY !== originY)) page.moved()
        Accessible.role: Accessible.List
        Accessible.name: "Episodios"
        ScrollBar.vertical: ScrollBar {
            topPadding: page.clear + 3
            onPressedChanged: if (pressed) page.moved()
        }
        WheelScroll {
            id: wheelScroll
            onWheeled: {
                page.moved()
                page.sought = -1
            }
        }

        header: Head {}

        delegate: DelegateChooser {
            role: "cards"
            DelegateChoice {
                roleValue: true
                NextCards { transform: Translate { y: list.glide } }
            }
            DelegateChoice {
                EpisodeRow {
                    id: row
                    width: list.width
                    margin: page.side - 8
                    span: page.mainWidth + 16
                    view: page.view
                    menu: episodeMenu
                    selecting: page.selecting
                    opacity: index < list.unfolded ? list.turned : 1
                    transform: Translate { y: row.index < list.unfolded ? 0 : list.glide }
                    Keys.onUpPressed: page.enterRow(index - 1)
                    Keys.onDownPressed: page.enterRow(index + 1)
                }
            }
        }

        footer: Item {
            id: foot
            // Room for what is laid over it: the pager, and what there is to know of the anime under
            // the episodes, or as far down as it goes beside them.
            readonly property real aboutGap: page.aboutBelow ? 36 : 0
            readonly property real aboutY: page.aboutBelow ? y + pagerArea.height + aboutGap : 0
            // Deferred from y: ListView may reposition the footer synchronously inside setHeight().
            property real settledY: 0
            function syncY() { foot.settledY = foot.y }
            Component.onCompleted: foot.settledY = foot.y
            onYChanged: Qt.callLater(foot.syncY)
            width: list.width
            // Its own place counts only beside the rows: under them it moves with what is measured.
            height: 40 + (page.sideBySide && !page.view.single
                          ? Math.max(pagerArea.height, about.start + about.height - settledY)
                          : pagerArea.height + aboutGap + about.height)

            Item {
                id: pagerArea
                width: parent.width
                height: page.view.episodes.pageCount > 1 && !page.view.single ? 60 : 0
                visible: height > 0
                transform: Translate { y: list.glide }

                Pager {
                    x: page.side + page.mainWidth - width
                    y: 16
                    episodes: page.view.episodes
                    onMoved: page.showEpisodes()
                }
            }
        }
    }

    // The cards of what comes next, in their place among the rows.
    component NextCards: FocusScope {
        id: cards

        required property int index

        function enter(reason) { enterCard(0, reason) }
        function enterCard(card, reason) { nextCards.itemAt(card)?.forceActiveFocus(reason) }

        width: list.width
        height: line.height + 20

        Row {
            id: line
            x: page.side
            y: 6
            spacing: 20

            Repeater {
                id: nextCards
                model: page.view.episodes.next

                UpNextCard {
                    id: card
                    width: page.cardWidth
                    view: page.view
                    menu: episodeMenu
                    selecting: page.selecting
                    Keys.onRightPressed: cards.enterCard(index + 1, Qt.TabFocusReason)
                    Keys.onLeftPressed: cards.enterCard(index - 1, Qt.TabFocusReason)
                    Keys.onUpPressed: page.enterRow(cards.index - 1)
                    Keys.onDownPressed: page.enterRow(cards.index + 1)
                }
            }
        }
    }

    // ---- What there is to know of it. Over the list and moving with it: beside the rows it is no
    // part of any, and the keyboard reaches it after them.

    readonly property bool aboutBelow: !sideBySide && !view.single

    Item {
        anchors.fill: parent
        clip: true

        AboutPanel {
            id: about

            // In the list's own measures.
            readonly property real start: page.head === null ? 0
                                        : page.aboutBelow ? list.footerItem?.["aboutY"] ?? 0
                                        : page.head.y + (page.view.single ? page.head.height : page.head.episodesY)

            x: page.side + (page.sideBySide && !page.view.single ? page.mainWidth + 44 : 0)
            y: Math.round(start - list.contentY + (page.aboutBelow ? list.glide : 0))
            width: page.sideBySide && !page.view.single ? 300 : page.contentWidth
            height: implicitHeight
            view: page.view
            franchise: page.franchise
            withSynopsis: !page.aboutBelow
            mainWidth: page.sideBySide && page.view.single ? page.mainWidth : 0
            // Up from its first, back to the rows Down came from.
            Keys.onUpPressed: event => {
                event.accepted = list.count > 0 && page.Window.activeFocusItem === nextItemInFocusChain(true)
                if (event.accepted)
                    page.enterRow(list.count - 1)
            }
            onRelated: slug => page.openAnime(slug)
            onEditNote: noteDialog.open()
            onShowHistory: historyDialog.open()
        }
    }

    TabsScrim {
        x: -page.leftZone
        width: parent.width + page.leftZone
        visible: page.clear > 0
        veil: Math.max(0, Math.min(1, page.scrolledBy / 60))
    }

    // ---- Choosing several

    // Choosing ends once the chosen ones have been acted on.
    property int chosen: 0
    Connections {
        target: page.view.episodes
        function onSelectionChanged() {
            const count = page.view.episodes.selectedCount
            if (count === 0 && page.chosen > 0)
                page.choosing = false
            page.chosen = count
        }
    }

    SelectionBar {
        id: selectionBar
        anchors.horizontalCenter: parent.horizontalCenter
        // Rises from the foot of the page, wherever the foot is.
        property real raised: page.selecting ? 1 : 0
        y: page.height + 10 - raised * (height + 30)
        visible: raised > 0
        Behavior on raised { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
        view: page.view
        available: page.width - 40
        onCleared: page.clearSelection()
    }

    // ---- Menus and dialogs

    EpisodeMenu {
        id: episodeMenu
        view: page.view
        onSelectRequested: number => page.view.episodes.toggle(number, false)
    }
    ConfirmDialog { id: confirm }
    RangeDialog {
        id: rangeDialog
        view: page.view
    }
    SeriesSettings {
        id: settings
        view: page.view
    }
    NoteDialog {
        id: noteDialog
        view: page.view
    }
    HistoryDialog {
        id: historyDialog
        view: page.view
    }
    Binding {
        target: page.view.history
        property: "active"
        value: page.visible
    }
    LibraryRemovalDialog {
        id: removal
        model: page.ApplicationWindow.window?.app.library ?? null
    }
}
