pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Which anime of AniList each one of the library is: the ones to confirm first, and for one of
// them, its possible answers, a search, or leaving it out.
ModalDialog {
    id: dialog

    required property AniListView anilist

    signal openPageRequested(url page)

    readonly property var all: visible ? anilist.matches : []
    readonly property string wanted: plain(filter.text)
    readonly property var rows: wanted === "" ? all : all.filter(row => plain(row.title + " " + row.anilistTitle).includes(wanted))
    // The one being answered; empty on the list.
    property string slug
    readonly property var work: all.find(row => row.slug === slug) ?? null
    property bool searched: false
    readonly property var answers: work === null ? [] : searched ? anilist.searchResults : anilist.candidates(slug)

    // As it is searched: without accents nor capitals.
    function plain(text) {
        return text.normalize("NFD").replace(/[\u0300-\u036f]/g, "").toLowerCase().trim()
    }
    function choose(row) {
        searched = false
        finder.text = ""
        slug = row.slug
        Qt.callLater(() => (options.count > 0 ? options : finder).forceActiveFocus(InputModality.reason))
    }
    function back() {
        slug = ""
        Qt.callLater(() => list.forceActiveFocus(InputModality.reason))
    }
    function find() {
        const text = finder.text.trim()
        searched = text !== ""
        if (searched)
            anilist.search(text)
    }

    width: 600
    height: Math.min(600, parent ? parent.height - 48 : 600)
    title: work === null ? "Animes en AniList" : work.title
    onAboutToShow: {
        slug = ""
        filter.text = ""
        list.currentIndex = 0
        list.positionViewAtBeginning()
    }
    onOpened: (list.count > 0 ? list : closing).forceActiveFocus(InputModality.reason)

    // Esc leaves the anime before the dialog.
    Shortcut {
        enabled: dialog.visible && dialog.slug !== ""
        sequences: [StandardKey.Cancel]
        onActivated: dialog.back()
    }
    closePolicy: slug === "" ? Popup.CloseOnEscape : Popup.NoAutoClose

    ColumnLayout {
        anchors.fill: parent
        visible: dialog.work === null
        spacing: 12

        SearchField {
            id: filter
            Layout.fillWidth: true
            visible: dialog.all.length > 8
            placeholderText: "Buscar en tu biblioteca"
        }
        ListView {
            id: list
            objectName: "matchesList"

            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: -8
            Layout.rightMargin: -8
            clip: true
            // By number: an answer that arrives keeps the rows, and the keyboard in them.
            model: dialog.rows.length
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: true
            activeFocusOnTab: true
            highlightMoveDuration: 0
            Accessible.role: Accessible.List
            Accessible.name: "Animes de tu biblioteca"
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }

            delegate: ItemDelegate {
                id: match

                required property int index
                readonly property var row: dialog.rows[index] ?? ({})
                readonly property bool linked: row.state === "linked"

                width: list.width - (list.contentHeight > list.height ? 10 : 0)
                height: 62
                horizontalPadding: 8
                focus: ListView.isCurrentItem
                focusPolicy: Qt.ClickFocus
                Accessible.name: [row.title, row.stateText, linked ? row.anilistTitle : ""]
                                 .filter(part => part).join(", ")
                onClicked: {
                    list.currentIndex = index
                    dialog.choose(row)
                }

                contentItem: WorkLine {
                    poster: match.row.poster ?? ""
                    title: match.row.title ?? ""
                    // What it is there, by its title if it is another; until it is known, that it is not.
                    detail: match.linked ? [match.row.anilistTitle === match.row.title ? "" : match.row.anilistTitle,
                                            match.row.anilistDetail]
                                           .filter(part => part).join(" · ")
                                         : match.row.stateText ?? ""
                    detailColor: match.row.state === "doubtful" ? Tokens.warning : Tokens.muted
                    Accessible.ignored: true

                    Glyph {
                        glyph: Theme.icon.chevronRight
                        size: 12
                        color: Tokens.muted
                    }
                }
            }

            Label {
                parent: list
                anchors.centerIn: parent
                visible: list.count === 0
                text: dialog.wanted !== "" ? "Sin resultados" : "Todavía no se ha buscado ninguno"
                color: Tokens.muted
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        visible: dialog.work !== null
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: dialog.work === null ? ""
                      : dialog.work.state === "linked"
                        ? [dialog.work.anilistTitle, dialog.work.anilistDetail].filter(part => part).join(" · ")
                        : dialog.work.stateText
                color: dialog.work?.state === "doubtful" ? Tokens.warning : Tokens.secondary
                wrapMode: Text.Wrap
            }
            ToolButton {
                visible: (dialog.work?.page ?? "").toString() !== ""
                display: AbstractButton.IconOnly
                icon.source: Theme.source(Theme.icon.openExternal)
                icon.width: 16
                icon.height: 16
                text: "Ver en AniList"
                onClicked: dialog.openPageRequested(dialog.work.page)
            }
        }

        SearchField {
            id: finder
            Layout.fillWidth: true
            placeholderText: "Buscar en AniList"
            onTextChanged: typing.restart()
            onAccepted: {
                typing.stop()
                dialog.find()
            }

            // AniList counts what it is asked: only once the person stops writing.
            Timer {
                id: typing
                interval: 450
                onTriggered: dialog.find()
            }
        }

        ListView {
            id: options
            objectName: "answersList"

            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: -12
            Layout.rightMargin: -12
            visible: !dialog.anilist.searching || !dialog.searched
            clip: true
            model: dialog.answers.length
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: true
            activeFocusOnTab: count > 0 || activeFocus
            highlightMoveDuration: 0
            Accessible.role: Accessible.List
            Accessible.name: "Animes de AniList"
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }

            delegate: ItemDelegate {
                id: answer

                required property int index
                readonly property var row: dialog.answers[index] ?? ({})
                readonly property bool current: dialog.work?.state === "linked"
                                                && (row.page ?? "").toString() === dialog.work.page.toString()

                width: list.width
                height: 54
                focus: ListView.isCurrentItem
                focusPolicy: Qt.ClickFocus
                Accessible.name: [row.title, row.detail].filter(part => part).join(", ")
                                 + (current ? ", vinculado" : "")
                onClicked: {
                    dialog.anilist.link(dialog.slug, row.ids)
                    dialog.back()
                }

                contentItem: RowLayout {
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            text: answer.row.title ?? ""
                            elide: Text.ElideRight
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: text !== ""
                            text: answer.row.detail ?? ""
                            color: Tokens.muted
                            font.pixelSize: Tokens.metaSize
                            elide: Text.ElideRight
                        }
                    }
                    Glyph {
                        visible: answer.current
                        glyph: Theme.icon.check
                        size: 14
                        color: Tokens.accentText
                    }
                    ToolButton {
                        focusPolicy: Qt.NoFocus
                        display: AbstractButton.IconOnly
                        icon.source: Theme.source(Theme.icon.openExternal)
                        icon.width: 14
                        icon.height: 14
                        text: "Ver en AniList"
                        onClicked: dialog.openPageRequested(answer.row.page)
                    }
                }
            }

            Label {
                parent: options
                anchors.centerIn: parent
                visible: options.count === 0
                text: dialog.searched ? dialog.anilist.searchText : ""
                color: Tokens.muted
            }
        }
        Working {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.alignment: Qt.AlignTop
            active: dialog.searched && dialog.anilist.searching
            text: "Buscando en AniList…"
        }
        // Until the search shows, its place is kept.
        Item {
            visible: dialog.searched && dialog.anilist.searching
            Layout.fillHeight: true
        }
    }

    footer: DialogFoot {
        Button {
            visible: dialog.work !== null && (dialog.work.manual || dialog.work.state === "excluded")
            text: "Volver a buscarlo solo"
            onClicked: {
                dialog.anilist.lookAgain(dialog.slug)
                dialog.back()
            }
        }
        Button {
            visible: dialog.work !== null && dialog.work.state !== "excluded"
            text: "No vincular"
            onClicked: {
                dialog.anilist.exclude(dialog.slug)
                dialog.back()
            }
        }
        Button {
            visible: dialog.work !== null
            text: "Volver"
            onClicked: dialog.back()
        }
        Button {
            id: closing
            visible: dialog.work === null
            text: "Cerrar"
            onClicked: dialog.close()
        }
    }
}
