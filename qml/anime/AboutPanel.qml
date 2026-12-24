pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// What there is to know of the anime, beside its episodes or under them: what it is about, what
// the header does not say, the person's own record of it and its related works. A film, which has
// no list, lays them out in two columns of its own while it has the width.
Item {
    id: root

    required property AnimeView view
    // {text, go}: the franchise it belongs to in the library.
    property var franchise: null
    property bool withSynopsis: true
    // A film with room: the synopsis and the related works in this first column.
    property real mainWidth: 0

    readonly property bool apart: mainWidth > 0
    readonly property real sideWidth: 300
    readonly property real gap: 30

    signal related(string slug)
    signal editNote()
    signal showHistory()

    implicitHeight: Math.max(endOf(synopsis), endOf(details), endOf(record), endOf(works))

    function endOf(section) { return section.visible ? section.y + section.height : 0 }
    // Where a section goes, under those over it that are there.
    function under(sections) {
        let y = 0
        for (const section of sections)
            if (section.visible)
                y = section.y + section.height + gap
        return y
    }

    component Section: Column {
        id: section
        property string title
        spacing: 6

        Label {
            height: 36
            verticalAlignment: Text.AlignVCenter
            text: section.title
            font.family: Tokens.display
            font.pixelSize: Tokens.sectionSize
            font.weight: Font.DemiBold
            Accessible.role: Accessible.Heading
        }
    }
    component Fact: RowLayout {
        id: fact
        property string label
        property string value
        width: parent.width
        spacing: 12

        Label {
            Layout.preferredWidth: 104
            Layout.alignment: Qt.AlignTop
            text: fact.label
            color: Tokens.muted
        }
        Label {
            Layout.fillWidth: true
            text: fact.value
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }

    Section {
        id: synopsis
        width: root.apart ? root.mainWidth : root.width
        visible: root.withSynopsis && root.view.synopsis !== "" || root.view.mature
        title: "Sinopsis"

        Synopsis {
            width: parent.width
            visible: root.withSynopsis && root.view.synopsis !== ""
            view: root.view
            lines: root.apart ? 12 : 6
        }
        StateChip {
            text: root.view.mature ? "Contenido sensible" : ""
            mood: "late"
        }
    }

    Section {
        id: details
        x: root.apart ? root.width - root.sideWidth : 0
        y: root.apart ? 0 : root.under([synopsis])
        width: root.apart ? root.sideWidth : Math.min(root.width, 420)
        visible: root.view.details.length > 0 || root.franchise !== null
        title: "Detalles"

        Repeater {
            model: root.view.details
            Fact {
                required property var modelData
                label: modelData.label
                value: modelData.value
            }
        }
        RowLayout {
            width: parent.width
            visible: root.franchise !== null
            spacing: 12

            Label {
                Layout.preferredWidth: 104
                text: "Franquicia"
                color: Tokens.muted
                Accessible.ignored: true
            }
            LinkText {
                Layout.fillWidth: true
                Layout.maximumWidth: Math.ceil(implicitWidth)
                Layout.preferredHeight: 19
                text: root.franchise?.text ?? ""
                color: Tokens.ink
                Accessible.name: "Franquicia: " + text
                onClicked: root.franchise.go()
            }
            Item { Layout.fillWidth: true }
        }
    }

    Section {
        id: record
        x: details.x
        y: root.under(root.apart ? [details] : [synopsis, details])
        width: details.width
        visible: root.view.inLibrary
        title: "Tu actividad"

        Item {
            width: parent.width
            height: 20

            Label {
                text: "Tu puntuación"
                color: Tokens.muted
                Accessible.ignored: true
            }
            Label {
                anchors.right: parent.right
                text: root.view.ownScoreText
                color: root.view.ownScore > 0 ? Tokens.ink : Tokens.muted
                Accessible.ignored: true
            }
        }
        ScoreStars {
            x: -4
            score: root.view.ownScore
            scoreText: root.view.ownScoreText
            onScored: score => root.view.setOwnScore(score)
        }
        Fact {
            visible: value !== ""
            label: "Visto"
            value: root.view.history.summary
        }
        Label {
            width: parent.width
            visible: text !== ""
            text: root.view.note
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            maximumLineCount: 6
            elide: Text.ElideRight
            lineHeight: 1.2
            color: Tokens.secondary
        }
        Flow {
            x: -14
            width: parent.width + 14

            Button {
                flat: true
                text: root.view.note !== "" ? "Editar la nota" : "Añadir una nota"
                onClicked: root.editNote()
            }
            Button {
                flat: true
                visible: root.view.history.count > 0
                text: "Historial"
                onClicked: root.showHistory()
            }
        }
    }

    Section {
        id: works

        readonly property int columns: width < 400 ? 2 : Math.max(2, Math.floor((width + 16) / 156))
        readonly property real cardWidth: Math.floor((width - (columns - 1) * 16) / columns)
        // Two rows beside the episodes, one where the row is wide; then all of them, if asked.
        readonly property int preview: columns === 2 ? 4 : columns
        property bool whole: false
        readonly property string slug: root.view.slug
        onSlugChanged: whole = false

        y: root.under(root.apart ? [synopsis] : [synopsis, details, record])
        width: root.apart ? root.mainWidth : root.width
        visible: root.view.related.count > 0
        title: "Relacionados"

        Grid {
            columns: works.columns
            columnSpacing: 16
            rowSpacing: 20

            Repeater {
                model: root.view.related

                PosterCard {
                    id: work
                    required property int index
                    required property string slug
                    required property string title

                    visible: works.whole || index < works.preview
                    width: works.cardWidth
                    text: title
                    required posterUrl
                    required caption
                    owned: work.library !== null && work.library.total >= 0 && work.library.contains(slug)
                    readonly property LibraryModel library: work.ApplicationWindow.window?.app?.library ?? null
                    onClicked: root.related(slug)
                }
            }
        }
        Button {
            visible: root.view.related.count > works.preview
            x: -leftPadding
            flat: true
            text: works.whole ? "Mostrar menos" : "Ver los " + root.view.related.count + " relacionados"
            onClicked: works.whole = !works.whole
        }
    }
}
