pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// What is left of the week for the anime of the library: today, then each later day with something,
// and the way to the schedule. It lies over the colours of the page's art, so nothing in it is
// fainter than `secondary`. What has happened is said; that the rest is to come goes without.
Column {
    id: root

    required property LibraryModel library

    signal activated(string slug)
    signal openSchedule()
    signal menuRequested(var work, Item anchor)

    component Entry: ItemDelegate {
        id: entry

        required property var modelData
        property bool today: false
        // «en 2 h», once that is near; later days say it with their hour.
        readonly property string soon: today && modelData.state === "upcoming"
                                       ? root.library.nearText(modelData.slotMinutes, root.library.nowMinutes) : ""
        readonly property string after: modelData.since || soon

        x: -8
        width: root.width + 16
        height: 64
        horizontalPadding: 0
        focusPolicy: Qt.StrongFocus
        text: modelData.title
        Accessible.name: [modelData.time, modelData.title, modelData.episodeText, modelData.stateLabel, after]
                         .filter(part => part !== "").join(", ")
        ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && name.truncated
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: text
        onClicked: root.activated(modelData.slug)
        Keys.onMenuPressed: root.menuRequested(modelData, entry)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: root.menuRequested(entry.modelData, null)
        }

        contentItem: Item {
            Label {
                x: 10
                anchors.verticalCenter: parent.verticalCenter
                text: entry.modelData.time
                color: entry.modelData.stateLabel !== "" ? Tokens.secondary : Tokens.ink
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
                Accessible.ignored: true
            }
            Picture {
                id: poster
                x: 58
                anchors.verticalCenter: parent.verticalCenter
                width: 34
                height: 48
                radius: 4
                source: entry.modelData.posterUrl
            }
            Column {
                anchors.left: poster.right
                anchors.leftMargin: 12
                anchors.right: parent.right
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                spacing: name.lineCount > 1 ? 1 : 4

                Label {
                    id: name
                    width: parent.width
                    text: entry.text
                    textFormat: Text.PlainText
                    // Two lines, for its end tells the season.
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    Accessible.ignored: true
                }
                Row {
                    spacing: 8

                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, name.width - (chip.visible ? chip.width + parent.spacing : 0))
                        elide: Text.ElideRight
                        text: entry.modelData.episodeText + (entry.after !== "" ? " · " + entry.after : "")
                        color: Tokens.secondary
                        font.pixelSize: Tokens.metaSize
                        Accessible.ignored: true
                    }
                    StateChip {
                        id: chip
                        anchors.verticalCenter: parent.verticalCenter
                        text: entry.modelData.stateLabel
                        Accessible.ignored: true
                    }
                }
            }
        }
    }

    RowLayout {
        width: parent.width
        height: Tokens.controlHeight

        Label {
            Layout.fillWidth: true
            text: "Hoy"
            font.family: Tokens.display
            font.pixelSize: Tokens.sectionSize
            font.weight: Font.DemiBold
            Accessible.role: Accessible.Heading
        }
        Button {
            objectName: "openScheduleLink"
            Layout.rightMargin: -6
            flat: true
            text: "Ver horario"
            onClicked: root.openSchedule()
        }
    }

    // On its way, in its place.
    Column {
        visible: !root.library.scheduleLoaded && !root.library.scheduleFailed
        width: parent.width
        topPadding: 8
        spacing: 16

        Repeater {
            model: 4

            Item {
                width: root.width
                height: 48
                Bone { x: 2; y: 17; width: 34; height: 12 }
                Bone { x: 50; width: 34; height: 48; radius: 4 }
                Bone { x: 96; y: 9; width: Math.min(150, parent.width - x); height: 12 }
                Bone { x: 96; y: 30; width: 60; height: 10 }
            }
        }
    }

    Column {
        visible: root.library.scheduleFailed
        width: parent.width
        topPadding: 6
        spacing: 12

        Label {
            width: parent.width
            text: "No se pudo cargar el horario. " + root.library.scheduleProblem
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }
        Button {
            enabled: !root.library.scheduleRefreshing
            text: "Reintentar"
            Accessible.name: "Reintentar cargar el horario"
            onClicked: root.library.retrySchedule()
        }
    }

    Repeater {
        model: root.library.scheduleLoaded ? root.library.agenda : []

        Column {
            id: day

            required property var modelData

            width: root.width
            bottomPadding: 14
            spacing: 2

            Label {
                visible: !day.modelData.isToday
                bottomPadding: 4
                text: day.modelData.name
                font.family: Tokens.display
                font.pixelSize: Tokens.subSize
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
            }
            Repeater {
                model: day.modelData.items
                Entry { today: day.modelData.isToday }
            }
            Label {
                visible: day.modelData.items.length === 0
                topPadding: 6
                bottomPadding: 6
                text: "Sin emisiones hoy"
                color: Tokens.secondary
            }
        }
    }
}
