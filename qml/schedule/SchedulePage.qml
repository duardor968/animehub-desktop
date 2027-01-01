pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// Horario: what airs each day, from Monday to Sunday, or the whole week. A day shows its airings as
// posters; the week, as rows by day, in two columns where they fit. Both mark where the clock is.
Item {
    id: root

    required property AppController app
    property bool active: false
    readonly property bool underTabs: true

    signal openAnime(string slug)

    readonly property LibraryModel library: app.library
    readonly property bool followingOnly: app.settings.scheduleFollowingOnly
    // The day chosen, or -1 to go with today's: it moves on at midnight.
    property int picked: -1
    // 0 = Monday … 6 = Sunday, 7 the whole week.
    readonly property int day: app.settings.scheduleViewMode === "week" ? 7
                               : picked < 0 ? library.todayWeekday : picked
    readonly property bool compact: width < 1160

    readonly property var airings: library.weeklySchedule
    readonly property bool loaded: library.scheduleLoaded || airings.length > 0
    // The first load failed with no saved copy to show.
    readonly property bool failed: !loaded && library.scheduleFailed

    // The airings of each day, all or those followed.
    readonly property var byDay: {
        const days = [[], [], [], [], [], [], []]
        for (const item of airings) {
            if (!followingOnly || item.followed)
                days[item.weekday].push(item)
        }
        return days
    }
    readonly property int total: byDay.reduce((sum, items) => sum + items.length, 0)
    readonly property var dayItems: day < 7 ? byDay[day] : []
    // The filter, and not the day, leaves nothing.
    readonly property bool filtered: followingOnly
                                     && airings.some(item => day === 7 || item.weekday === day)

    // The whole week: the days that have something, and where they part in two columns, so that
    // both come out nearest in length.
    readonly property var weekDays: day === 7 ? [0, 1, 2, 3, 4, 5, 6].filter(day => byDay[day].length > 0) : []
    readonly property bool twoColumns: page.span >= 940 && weekDays.length > 1
    readonly property int split: {
        const sizes = weekDays.map(day => 1 + byDay[day].length)
        const all = sizes.reduce((sum, size) => sum + size, 0)
        let best = weekDays.length
        let least = all
        for (let i = 1, before = 0; i < weekDays.length; ++i) {
            before += sizes[i - 1]
            if (Math.abs(all - 2 * before) < least) {
                least = Math.abs(all - 2 * before)
                best = i
            }
        }
        return best
    }

    // How many of today's airings are behind the clock; -1 on another day.
    function passed(day) {
        return day === library.todayWeekday
               ? byDay[day].filter(item => item.slotMinutes <= library.nowMinutes).length : -1
    }

    function choose(day) {
        if (day < 7)
            picked = day === library.todayWeekday ? -1 : day
        app.settings.scheduleViewMode = day === 7 ? "week" : "day"
    }

    function openMenu(item, anchor) {
        const out = item.state === "aired" || item.state === "finale"
        menu.openFor({ slug: item.slug, title: item.title, posterUrl: item.posterUrl,
                       episode: out ? item.episodeNumber : -1 }, anchor)
    }

    onActiveChanged: if (active) library.refreshSchedule()
    Component.onCompleted: if (active) library.refreshSchedule()

    Connections {
        target: root.library
        property int today: root.library.todayWeekday
        // A day chosen yesterday says nothing today, unless it is being looked at.
        function onScheduleChanged() {
            if (today !== root.library.todayWeekday && (!root.active || !root.library.windowShown))
                root.picked = -1
            today = root.library.todayWeekday
        }
    }

    Flickable {
        id: page

        readonly property real span: width - 2 * Theme.section

        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height
        topMargin: Tokens.topBarHeight + 24
        bottomMargin: 32
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        acceptedButtons: Qt.NoButton
        ScrollBar.vertical: ScrollBar { topPadding: Tokens.topBarHeight + 3 }
        WheelScroll {}

        Column {
            id: column
            x: Theme.section
            width: page.span
            spacing: 22

            PageHeading {
                // Its button ends where the posters do.
                width: dayGrid.columns * (dayGrid.cardWidth + dayGrid.spacing) - dayGrid.spacing
                title: "Horario"
                detail: "Hora local: " + root.library.localTimeText

                Button {
                    id: followButton
                    text: "Solo los que sigo"
                    icon.source: Theme.source(Theme.icon.bookmarkRibbon)
                    icon.width: 14
                    icon.height: 14
                    checked: root.followingOnly
                    Accessible.role: Accessible.CheckBox
                    Accessible.checkable: true
                    Accessible.checked: checked
                    onClicked: root.app.settings.scheduleFollowingOnly = !root.followingOnly
                }
            }

            DayTabs {
                id: tabs
                // The names line up with the page, not the tabs' hover room.
                x: -inset
                width: parent.width + inset
                day: root.day
                today: root.library.todayWeekday
                dates: root.library.weekDates
                counts: root.loaded ? root.byDay.map(items => items.length).concat(root.total).map(Theme.count) : []
                compact: root.compact
                onChosen: day => root.choose(day)
            }

            OfflineNotice {
                visible: root.loaded && since !== ""
                width: parent.width
                since: root.library.scheduleSince
                busy: root.library.scheduleRefreshing
                onActed: root.library.retrySchedule()
            }
            // There is connection, but AnimeHub itself could not bring it up to date.
            Notice {
                visible: root.loaded && root.library.scheduleStale && root.library.scheduleSince === ""
                width: parent.width
                text: "El horario no está al día: puede faltar lo más reciente."
                action: "Reintentar"
                busy: root.library.scheduleRefreshing
                onActed: root.library.retrySchedule()
            }

            EmptyState {
                visible: root.failed
                width: parent.width
                topPadding: 64
                glyph: Theme.icon.warning
                title: "No se pudo cargar el horario"
                detail: root.library.scheduleProblem
                action: "Reintentar"
                onActed: root.library.retrySchedule()
            }

            // On its way, in its shape.
            CardBones {
                visible: !root.loaded && !root.failed && root.day < 7
                topPadding: 8
                columnSpacing: dayGrid.spacing
                perRow: dayGrid.columns
                cardWidth: dayGrid.cardWidth
            }
            Grid {
                visible: !root.loaded && !root.failed && root.day === 7
                columns: page.span >= 940 ? 2 : 1
                columnSpacing: 48
                Accessible.role: Accessible.StaticText
                Accessible.name: "Cargando"

                Repeater {
                    model: 6 * parent.columns

                    Item {
                        width: Math.floor((page.span - (page.span >= 940 ? 48 : 0)) / (page.span >= 940 ? 2 : 1))
                        height: 72

                        Bone { y: 30; width: 40; height: 12 }
                        Bone { x: 56; y: 8; width: 40; height: 56 }
                        Bone { x: 110; y: 20; width: Math.min(260, parent.width - 110); height: 12 }
                        Bone { x: 110; y: 42; width: 120; height: 10 }
                    }
                }
            }

            // Nothing for this day, or for this filter.
            EmptyState {
                readonly property string when: root.day === 7 ? "esta semana"
                                               : root.day === root.library.todayWeekday ? "hoy" : "este día"

                visible: root.loaded && (root.day === 7 ? root.total : root.dayItems.length) === 0
                width: parent.width
                topPadding: 64
                glyph: Theme.icon.schedule
                title: root.filtered ? "No sigues ningún anime en emisión " + when : "Sin emisiones " + when
                action: root.filtered ? "Mostrar todos" : ""
                primary: false
                onActed: root.app.settings.scheduleFollowingOnly = false
            }

            // A day. One Tab stop, walked with the arrows.
            FocusScope {
                id: dayScope

                property int current: 0

                function go(event, index) {
                    event.accepted = index >= 0 && index < cards.count
                    if (event.accepted)
                        cards.itemAt(index).forceActiveFocus(Qt.TabFocusReason)
                }

                visible: root.dayItems.length > 0
                width: parent.width
                height: dayGrid.height
                Keys.onLeftPressed: event => go(event, current - 1)
                Keys.onRightPressed: event => go(event, current + 1)
                Keys.onUpPressed: event => go(event, current - dayGrid.columns)
                Keys.onDownPressed: event => go(event, current + dayGrid.columns)

                Flow {
                    id: dayGrid

                    readonly property int columns: Math.max(2, Math.floor((page.span + spacing) / (170 + spacing)))
                    readonly property int cardWidth: Math.floor((page.span - (columns - 1) * spacing) / columns)
                    readonly property int now: root.day < 7 ? root.passed(root.day) : -1

                    width: parent.width
                    topPadding: 8
                    spacing: 22

                    // By their number and not by the list: a card changes in place.
                    Repeater {
                        id: cards
                        model: root.dayItems.length
                        // The one that had the keyboard is gone: another in its place takes it.
                        onCountChanged: {
                            dayScope.current = Math.max(0, Math.min(dayScope.current, count - 1))
                            if (dayScope.activeFocus && count > 0)
                                Qt.callLater(() => cards.itemAt(dayScope.current)
                                                        ?.forceActiveFocus(InputModality.reason))
                        }

                        SchedulePosterCard {
                            id: card
                            required property int index

                            width: dayGrid.cardWidth
                            item: root.dayItems[index] ?? ({})
                            focusPolicy: index === dayScope.current ? Qt.StrongFocus : Qt.ClickFocus
                            onActiveFocusChanged: if (activeFocus) dayScope.current = index
                            onClicked: root.openAnime(item.slug)
                            Keys.onMenuPressed: root.openMenu(item, card)

                            TapHandler {
                                acceptedButtons: Qt.RightButton
                                onTapped: root.openMenu(card.item, null)
                            }
                            // Before the first one still to come, or after the last when all are out.
                            NowMark {
                                readonly property bool last: dayGrid.now === cards.count

                                visible: last ? card.index === dayGrid.now - 1 : card.index === dayGrid.now
                                x: last ? card.width + 10 : -12
                                height: card.posterHeight
                                time: root.library.localTimeText
                                before: card.index % dayGrid.columns === 0 && !last ? 16 : 100
                                after: last && card.index % dayGrid.columns === dayGrid.columns - 1 ? 18 : 100
                            }
                        }
                    }
                }
            }

            // The whole week. One Tab stop too: ↑ and ↓ along it, ← and → to the other column.
            FocusScope {
                id: weekScope

                property int current: 0
                readonly property int count: root.day === 7 ? root.total : 0

                function rows() {
                    const all = []
                    for (let c = 0; c < halves.count; ++c) {
                        const blocks = halves.itemAt(c).blocks
                        for (let b = 0; b < blocks.count; ++b) {
                            const rows = blocks.itemAt(b).rows
                            for (let r = 0; r < rows.count; ++r)
                                all.push(rows.itemAt(r).row)
                        }
                    }
                    return all
                }
                function go(event, index) {
                    const row = index >= 0 && index < count ? rows()[index] : null
                    event.accepted = row !== null
                    if (row)
                        row.forceActiveFocus(Qt.TabFocusReason)
                }
                // The row of the other column at the same height.
                function cross(event, column) {
                    const all = rows()
                    const from = all[current]
                    const top = from.mapToItem(weekScope, 0, 0).y
                    let best = -1
                    let least = Infinity
                    all.forEach((row, index) => {
                        const away = Math.abs(row.mapToItem(weekScope, 0, 0).y - top)
                        if (row.column === column && from.column !== column && away < least) {
                            least = away
                            best = index
                        }
                    })
                    go(event, best)
                }

                visible: count > 0
                width: parent.width
                height: weekGrid.height
                Keys.onUpPressed: event => go(event, current - 1)
                Keys.onDownPressed: event => go(event, current + 1)
                Keys.onLeftPressed: event => cross(event, 0)
                Keys.onRightPressed: event => cross(event, 1)
                onCountChanged: {
                    current = Math.max(0, Math.min(current, count - 1))
                    if (activeFocus && count > 0)
                        Qt.callLater(() => rows()[current]?.forceActiveFocus(InputModality.reason))
                }

                Row {
                    id: weekGrid
                    spacing: 48

                    Repeater {
                        id: halves
                        model: root.twoColumns ? 2 : root.weekDays.length > 0 ? 1 : 0

                        Column {
                            id: half
                            required property int index
                            property alias blocks: blockList
                            // The place of its first day in the week's.
                            readonly property int from: index === 0 ? 0 : root.split
                            readonly property int days: !root.twoColumns ? root.weekDays.length
                                                        : index === 0 ? root.split : root.weekDays.length - root.split

                            width: root.twoColumns ? Math.floor((page.span - weekGrid.spacing) / 2) : page.span
                            spacing: 18

                            Repeater {
                                id: blockList
                                model: half.days

                                Column {
                                    id: block
                                    required property int index
                                    property alias rows: rowList
                                    readonly property int place: half.from + index
                                    readonly property int day: root.weekDays[place] ?? 0
                                    readonly property var items: root.byDay[day]
                                    readonly property int now: root.passed(day)
                                    // The rows before this day's.
                                    readonly property int first: root.weekDays.slice(0, place)
                                                                 .reduce((sum, day) => sum + root.byDay[day].length, 0)

                                    width: half.width

                                    Label {
                                        bottomPadding: 6
                                        text: tabs.dated(block.day)
                                              + (block.day === root.library.todayWeekday ? " · Hoy" : "")
                                        font.family: Tokens.display
                                        font.pixelSize: Tokens.sectionSize
                                        font.weight: Font.DemiBold
                                        Accessible.role: Accessible.Heading
                                    }
                                    Repeater {
                                        id: rowList
                                        model: block.items.length

                                        Column {
                                            id: line
                                            required property int index
                                            property alias row: airing

                                            // Its hover reaches a little out; its text stays in line.
                                            x: -12
                                            width: block.width + 24

                                            NowLine {
                                                visible: line.index === block.now
                                                width: parent.width
                                            }
                                            ScheduleRow {
                                                id: airing
                                                readonly property int rank: block.first + line.index
                                                readonly property int column: half.index

                                                width: parent.width
                                                item: block.items[line.index] ?? ({})
                                                focusPolicy: rank === weekScope.current ? Qt.StrongFocus : Qt.ClickFocus
                                                onActiveFocusChanged: if (activeFocus) weekScope.current = rank
                                                onClicked: root.openAnime(item.slug)
                                                Keys.onMenuPressed: root.openMenu(item, airing)

                                                TapHandler {
                                                    acceptedButtons: Qt.RightButton
                                                    onTapped: root.openMenu(airing.item, null)
                                                }
                                            }
                                        }
                                    }
                                    NowLine {
                                        x: -12
                                        visible: block.now === block.items.length
                                        width: block.width + 24
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    TabsScrim {
        width: parent.width
        veil: Math.max(0, Math.min(1, (page.contentY + page.topMargin) / 60))
    }

    WorkMenu {
        id: menu
        app: root.app
        onOpened: slug => root.openAnime(slug)
    }

    // Where the clock is among the rows of today.
    component NowLine: Item {
        height: 28
        Accessible.role: Accessible.StaticText
        Accessible.name: nowText.text

        Label {
            id: nowText
            x: 12
            anchors.verticalCenter: parent.verticalCenter
            text: "Ahora · " + root.library.localTimeText
            font.pixelSize: Tokens.metaSize
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
            Accessible.ignored: true
        }
        Rectangle {
            anchors.left: nowText.right
            anchors.leftMargin: 10
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            height: 2
            radius: 1
            color: Tokens.accent
        }
        Rectangle {
            anchors.left: nowText.right
            anchors.leftMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            width: 8
            height: 8
            radius: 4
            color: Tokens.accent
        }
    }
}
