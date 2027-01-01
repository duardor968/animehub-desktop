pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A year worth showing: its figures over the art of what was most watched, the works, the months
// and what stood out, each only if the year has it; and its image, to keep or to send.
Flickable {
    id: root

    required property YearView view
    property real topInset: 0
    property real emptyTop: topInset
    property real sidePadding: Theme.section
    property real leftZone: 0
    readonly property real scrolledBy: contentY
    readonly property real pinnedTop: topInset
    readonly property bool read: view.years.length > 0
    readonly property bool told: read && !view.empty
    // Nothing was ever watched.
    readonly property bool blank: read && view.empty && view.years.length === 1
    readonly property bool roomy: column.width >= 820
    // The three that make the headline; the most watched is seen among the works.
    readonly property var headline: view.highlights.filter(item => ["time", "episodes", "finished"].includes(item.key))
    readonly property var facts: view.highlights.filter(item => !["time", "episodes", "finished", "top"].includes(item.key))
    readonly property bool timed: view.months.filter(month => month.watchedMs > 0).length > 1

    signal opened(string slug)

    Late { id: reading; waiting: root.view.loading }

    contentWidth: width
    contentHeight: column.y + column.height + 40
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { topPadding: root.topInset }
    WheelScroll {}

    // It stays where it is and goes as the page moves, as on an anime's page.
    Backdrop {
        parent: root
        z: -1
        x: -root.leftZone
        y: -root.contentY
        width: root.width + root.leftZone
        height: hero.y + column.y + hero.height + 56
        leftZone: root.leftZone
        // In a narrow page the figures cross all of it.
        clearTop: root.roomy ? 0.40 : 0.16
        strength: Math.max(0, 1 - root.contentY / 150)
        visible: root.told && strength > 0 && !Tokens.contrast
        source: root.view.artUrl
        fallback: root.view.works.length > 0 ? root.view.works[0].posterUrl : ""
    }

    // The window's own buttons read on any art.
    TabsScrim {
        parent: root
        z: -0.5
        x: -root.leftZone
        width: root.width + root.leftZone
        visible: root.told && !Tokens.contrast
    }

    Column {
        id: column

        x: root.sidePadding
        // The art is seen before the words.
        y: root.topInset + (root.told ? Math.max(24, Math.min(120, root.height * 0.13)) : 8)
        width: root.width - 2 * root.sidePadding
        spacing: 40

        Column {
            id: hero

            width: parent.width
            spacing: 18
            visible: root.read && !root.blank
            opacity: reading.late ? 0.45 : 1
            Behavior on opacity { NumberAnimation { duration: Tokens.fast } }

            Item {
                width: parent.width
                height: title.height

                Label {
                    id: title
                    width: parent.width - (choice.visible ? choice.width + 16 : 0)
                    text: root.view.year + " en anime"
                    elide: Text.ElideRight
                    font.family: Tokens.display
                    font.pixelSize: column.width >= 620 ? Tokens.heroSize : Tokens.displaySize
                    font.weight: Font.Bold
                    Accessible.role: Accessible.Heading
                }
                ComboBox {
                    id: choice

                    function follow() { currentIndex = root.view.years.indexOf(root.view.year) }

                    objectName: "yearChoice"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    implicitWidth: 104
                    visible: root.view.years.length > 1
                    model: root.view.years
                    Accessible.name: "Año"
                    onActivated: index => root.view.year = root.view.years[index]
                    // Its own index moves at a choice: it is told, never bound.
                    onModelChanged: follow()
                    Component.onCompleted: follow()
                    Connections {
                        target: root.view
                        function onChanged() { choice.follow() }
                    }
                }
            }
            Flow {
                width: parent.width
                spacing: column.width >= 620 ? 48 : 28
                visible: root.told

                Repeater {
                    model: root.headline.length

                    Figure {
                        required property int index
                        readonly property var figure: root.headline[index]

                        large: true
                        value: figure?.value ?? ""
                        caption: figure?.caption ?? ""
                        detail: figure?.detail ?? ""
                    }
                }
            }
            Button {
                id: share
                objectName: "shareYear"
                visible: root.told
                highlighted: true
                icon.source: Theme.source(Theme.icon.share)
                text: "Compartir"
                Accessible.description: "Guardar o copiar la imagen de " + root.view.year
                onClicked: image.open()
            }
        }

        // The most watched, the first one larger; alone, with room beside it.
        Item {
            id: podium

            readonly property var works: root.view.works
            readonly property int others: Math.max(0, works.length - 1)
            readonly property real gap: Theme.posterGap
            readonly property bool stacked: column.width < 700 && others > 0
            readonly property real leaderWidth: stacked ? Math.min(170, column.width * 0.36)
                                                        : Math.min(260, (column.width - others * gap) / (others + 1.45) * 1.45)
            readonly property real otherWidth: stacked ? Math.min(150, (column.width - 3 * gap) / 4)
                                                       : Math.min(180, (column.width - leaderWidth - others * gap) / Math.max(1, others))

            width: parent.width
            height: heading.height + 16 + (stacked ? leader.height + 20 + rest.height : Math.max(leader.height, rest.height))
            visible: root.told && works.length > 0
            opacity: hero.opacity

            PageHeading {
                id: heading
                width: parent.width
                section: true
                title: "Lo más visto"
            }

            component Work: PosterCard {
                required property int place
                readonly property var work: podium.works[place] ?? ({ slug: "", title: "", posterUrl: "", timeText: "", episodesText: "" })

                text: work.title
                posterUrl: work.posterUrl
                caption: work.timeText || work.episodesText
                detail: work.timeText !== "" ? work.episodesText : ""
                onClicked: root.opened(work.slug)
            }
            Work {
                id: leader
                place: 0
                y: heading.height + 16
                width: podium.leaderWidth
            }
            Row {
                id: rest
                x: podium.stacked ? 0 : podium.leaderWidth + podium.gap
                y: podium.stacked ? leader.y + leader.height + 20 : leader.y + leader.height - height
                spacing: podium.gap

                Repeater {
                    model: podium.others
                    Work {
                        required property int modelData
                        place: modelData + 1
                        width: podium.otherWidth
                    }
                }
            }
        }

        Item {
            readonly property bool several: root.facts.length > 0
            readonly property bool beside: root.roomy && root.timed && several
            readonly property real share: beside ? Math.round((width - 48) * 0.55) : width

            width: parent.width
            height: beside ? Math.max(when.height, outstanding.height)
                           : (root.timed ? when.height + (several ? 36 : 0) : 0)
                             + (several ? outstanding.height : 0)
            visible: root.told && (root.timed || several)
            opacity: hero.opacity

            Column {
                id: when
                width: parent.share
                visible: root.timed
                spacing: 4

                PageHeading {
                    width: parent.width
                    section: true
                    title: "Por mes"
                }
                TimeBars {
                    width: parent.width
                    name: "Por mes"
                    bars: root.view.months
                }
            }
            Column {
                id: outstanding

                x: parent.beside ? parent.width - width : 0
                y: !parent.beside && root.timed ? when.height + 36 : 0
                width: parent.beside ? parent.width - parent.share - 48 : parent.width
                visible: parent.several
                spacing: 12

                PageHeading {
                    width: parent.width
                    section: true
                    title: "Lo destacado"
                }
                Column {
                    width: parent.width

                    Repeater {
                        model: root.facts.length

                        YearFact {
                            required property int index
                            width: outstanding.width
                            fact: root.facts[index]
                            onOpened: slug => root.opened(slug)
                        }
                    }
                }
            }
        }
    }

    // Before the first reading.
    Column {
        x: root.sidePadding
        y: root.topInset + 48
        spacing: 24
        visible: !root.read && reading.late
        Accessible.role: Accessible.StaticText
        Accessible.name: "Cargando"

        Bone { width: 320; height: 48 }
        Bone { width: Math.min(420, root.width - 2 * root.sidePadding); height: 64 }
        Row {
            spacing: Theme.posterGap
            Repeater {
                model: 4
                Bone { width: Math.min(150, (root.width - 2 * root.sidePadding) / 5); height: width * 1.42; radius: 8 }
            }
        }
    }
    EmptyState {
        x: Math.round((root.width - width) / 2)
        y: Math.max(column.y + 96, root.emptyTop)
        width: Math.min(column.width, 480)
        visible: !root.told && !root.view.loading
        glyph: !root.read ? Theme.icon.warning : root.blank ? Theme.icon.star : ""
        title: !root.read ? "No se pudo leer el resumen" : root.blank ? "Aún no hay resumen"
               : "Sin actividad en " + root.view.year
        detail: root.blank ? "Lo que veas en " + root.view.year + " aparecerá aquí." : ""
        action: root.read ? "" : "Reintentar"
        // It reads as it comes on view.
        onActed: {
            root.view.active = false
            root.view.active = true
        }
    }

    YearImageDialog {
        id: image
        view: root.view
    }
}
