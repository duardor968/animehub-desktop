pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A period in figures, then when, what kind and which. The period on view stays while the next one
// is read, and nothing is made again when a figure changes: a playback changes them all the time.
Flickable {
    id: root

    required property StatsView stats
    required property AppSettings settings
    property real topInset: 0
    property real sidePadding: Theme.section
    readonly property real scrolledBy: contentY
    readonly property real pinnedTop: topInset
    readonly property bool roomy: column.width >= 820
    readonly property bool read: stats.figures.length > 0
    readonly property bool told: read && !stats.empty && !stats.periodEmpty
    // Nothing was timed: there is no when to tell. And one bar alone is the figure above.
    readonly property bool timed: stats.bars.length > 1 && stats.bars.some(bar => bar.watchedMs > 0)

    signal opened(string slug)

    // INI settings come back as text.
    Component.onCompleted: stats.period = Number(settings.value("statistics/period", StatsView.Week)) || 0
    Connections {
        target: root.stats
        function onPeriodChanged() { root.settings.setValue("statistics/period", Number(root.stats.period)) }
        function onChanged() { root.fill() }
    }

    // The works as a model of their own, so that a card whose figure changes is not another card.
    ListModel { id: works }
    function fill() {
        const list = stats.works
        while (works.count > list.length)
            works.remove(works.count - 1)
        list.forEach((work, index) => {
            const card = { slug: work.slug, title: work.title, posterUrl: String(work.posterUrl),
                           caption: [work.timeText, work.episodesText].filter(part => part !== "").join(" · "),
                           progress: -1, fresh: false, episode: -1 }
            if (index < works.count)
                works.set(index, card)
            else
                works.append(card)
        })
    }

    Late { id: reading; waiting: root.stats.loading }

    contentWidth: width
    contentHeight: topInset + column.height + 32
    boundsBehavior: Flickable.StopAtBounds
    clip: true
    ScrollBar.vertical: ScrollBar { topPadding: root.topInset }

    Column {
        id: column

        x: root.sidePadding
        y: root.topInset + 8
        width: root.width - 2 * root.sidePadding
        spacing: 32

        // The period: what the switch says, and which one of them.
        Item {
            readonly property bool oneLine: column.width >= 620

            width: parent.width
            height: oneLine ? 40 : 40 + 12 + periods.height
            visible: root.read && !root.stats.empty

            Row {
                id: steps
                // The arrow, not its circle, begins at the margin.
                x: before.visible ? -13 : 0
                y: parent.oneLine ? 0 : periods.height + 12
                height: 40
                spacing: 4

                // One that has nowhere left to go gives the keyboard to the other.
                component Step: ToolButton {
                    required property Item other
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.stats.period !== StatsView.All
                    display: AbstractButton.IconOnly
                    icon.width: 14
                    icon.height: 14
                    onEnabledChanged: if (!enabled && focus) other.forceActiveFocus(Qt.TabFocusReason)
                }
                Step {
                    id: before
                    other: after
                    enabled: root.stats.hasPrevious
                    icon.source: Theme.source(Theme.icon.chevronLeft)
                    text: "Anterior"
                    onClicked: root.stats.previous()
                }
                Step {
                    id: after
                    other: before
                    enabled: root.stats.hasNext
                    icon.source: Theme.source(Theme.icon.chevronRight)
                    text: "Siguiente"
                    onClicked: root.stats.next()
                }
                Label {
                    leftPadding: before.visible ? 8 : 0
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.stats.periodText
                    font.family: Tokens.display
                    font.pixelSize: Tokens.titleSize
                    font.weight: Font.DemiBold
                    Accessible.role: Accessible.Heading
                }
            }
            ViewSwitch {
                id: periods
                x: parent.oneLine ? parent.width - width : 0
                y: parent.oneLine ? (40 - height) / 2 : 0
                name: "Periodo"
                options: [{ text: "Semana", value: StatsView.Week }, { text: "Mes", value: StatsView.Month },
                          { text: "Año", value: StatsView.Year }, { text: "Todo", value: StatsView.All }]
                value: root.stats.period
                onChosen: value => root.stats.period = value
            }
        }

        Column {
            id: body

            width: parent.width
            spacing: 36
            visible: root.told
            opacity: reading.late ? 0.45 : 1
            // Only what takes a moment is seen to be on its way.
            Behavior on opacity { NumberAnimation { duration: Tokens.fast } }

            Flow {
                id: figures
                // Three, in a period that is over: in one row while each fits.
                readonly property int columns: width >= 760 ? 4
                    : cells.count === 3 && 3 * widest + 2 * spacing <= width ? 3 : 2
                readonly property real widest: {
                    let most = 0
                    for (let i = 0; i < cells.count; ++i)
                        most = Math.max(most, cells.itemAt(i)?.implicitWidth ?? 0)
                    return most
                }

                width: parent.width
                spacing: 24

                Repeater {
                    id: cells
                    model: root.stats.figures.length

                    Figure {
                        required property int index
                        readonly property var figure: root.stats.figures[index]

                        width: Math.floor((figures.width - (figures.columns - 1) * figures.spacing) / figures.columns)
                        value: figure?.value ?? ""
                        caption: figure?.caption ?? ""
                        detail: figure?.detail ?? ""
                    }
                }
            }

            Item {
                readonly property bool kindly: root.stats.genres.length > 0
                readonly property bool beside: root.roomy && root.timed && kindly
                readonly property real share: beside ? Math.round((width - 48) * 0.58) : width

                width: parent.width
                height: beside ? Math.max(when.height, kinds.height)
                               : (root.timed ? when.height : 0) + (kindly ? kinds.height : 0)
                                 + (root.timed && kindly ? 36 : 0)
                visible: root.timed || kindly

                Column {
                    id: when
                    width: parent.share
                    visible: root.timed
                    spacing: 4

                    PageHeading {
                        width: parent.width
                        section: true
                        title: root.stats.barsCaption
                    }
                    TimeBars {
                        width: parent.width
                        name: root.stats.barsCaption
                        bars: root.stats.bars
                        years: root.stats.period === StatsView.All && root.stats.barsCaption === "Por mes"
                    }
                }
                GenreBars {
                    id: kinds
                    x: parent.beside ? parent.width - width : 0
                    y: !parent.beside && root.timed ? when.height + 36 : 0
                    width: parent.beside ? parent.width - parent.share - 48 : parent.width
                    visible: parent.kindly
                    genres: root.stats.genres
                }
            }

            Shelf {
                width: parent.width
                title: "Lo más visto"
                model: works
                onActivated: slug => root.opened(slug)
            }
        }

        // Before the first figures.
        Column {
            width: parent.width
            visible: !root.read && reading.late
            spacing: 36
            Accessible.role: Accessible.StaticText
            Accessible.name: "Cargando"

            Bone { width: 220; height: 32 }
            Row {
                spacing: 48
                Repeater {
                    model: 4
                    Bone { width: Math.min(140, column.width / 5); height: 52 }
                }
            }
            Bone { width: parent.width; height: 200 }
        }
    }

    EmptyState {
        x: (root.width - width) / 2
        y: Math.max(column.y + 72, (root.height - height) * 0.45)
        width: Math.min(column.width, 480)
        visible: root.read ? !root.told : !root.stats.loading
        glyph: !root.read ? Theme.icon.warning : root.stats.empty ? "e9d9" : ""
        title: !root.read ? "No se pudieron leer las estadísticas"
               : root.stats.empty ? "Aún no hay estadísticas" : "Sin actividad"
        detail: root.read && root.stats.empty ? "Cuando veas algo, aquí tendrás tu tiempo, tus géneros y lo más visto." : ""
        action: root.read ? "" : "Reintentar"
        // It reads as it comes on view.
        onActed: {
            root.stats.active = false
            root.stats.active = true
        }
    }
}
