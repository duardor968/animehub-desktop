pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A franchise: whose it is over its art, the work it goes on with and the one thing to do about it,
// then its works in order. The keyboard goes through what to do, and then the works as one stop.
Item {
    id: root

    required property AppController app
    // The place it was opened from, {text, go}.
    property var steps: []

    readonly property LibraryModel model: app.library
    readonly property bool underTabs: true
    readonly property var franchise: model.franchise
    readonly property var workList: franchise.works ?? []
    readonly property var slugs: franchise.slugs ?? []
    readonly property bool archive: model.archivedOnly
    readonly property real leftZone: Math.max(0, (ApplicationWindow.window?.width ?? width) - width)

    signal activated(string slug)
    // Esc goes back as the window's ← does.
    signal back()
    signal removeRequested(var slugs, string title)

    function focusTitle(reason) { (works.headerItem as Head)?.focusTitle(reason ?? InputModality.reason) }
    function addAnime() {
        choices.model = model.memberChoices(franchise.id)
        addDialog.open()
    }
    function act(slug, action) {
        if (action === "retry")
            model.retryDownloads(slug)
        else
            app.continueWatching(slug) // plays its next episode, or brings it to disk
    }

    // Another franchise, or this one opened again, from its beginning.
    property var shownId: 0
    function toStart() {
        works.cancelFlick()
        works.forceLayout()
        works.contentY = works.originY
        works.currentIndex = 0
    }
    onFranchiseChanged: {
        if (franchise.id !== shownId) {
            shownId = franchise.id
            Qt.callLater(toStart)
        }
    }
    onVisibleChanged: if (visible) Qt.callLater(toStart)
    Keys.onEscapePressed: root.back()

    Backdrop {
        x: -root.leftZone
        y: works.originY - works.contentY
        width: parent.width + root.leftZone
        height: (works.headerItem as Head)?.artHeight ?? 0
        source: root.franchise.backdropUrl ?? ""
        fallback: root.franchise.posterUrl ?? ""
        leftZone: root.leftZone
        strength: Math.max(0, 1 - (works.contentY - works.originY) / 150)
        visible: strength > 0 && !Tokens.contrast
    }

    component Head: Item {
        id: head

        readonly property bool roomy: width >= 640
        readonly property real artHeight: height + 10
        readonly property bool pictured: String(root.franchise.backdropUrl ?? "") !== ""

        function focusTitle(reason) { title.forceActiveFocus(reason) }

        height: Math.max(300, Tokens.topBarHeight + 60 + Math.max(poster.height, words.height)) + 30

        BackLink {
            onArt: head.pictured && !Tokens.contrast
            x: onArt ? 0 : -leftPadding
            y: Tokens.topBarHeight + 8
            text: root.steps[0]?.text ?? ""
            onClicked: root.steps[0].go()
        }
        Picture {
            id: poster
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 30
            width: head.roomy ? 132 : 100
            height: Math.round(width * 1.42)
            radius: Tokens.pictureRadius
            source: root.franchise.posterUrl ?? ""
        }
        Column {
            id: words
            anchors.left: poster.right
            anchors.leftMargin: 24
            anchors.right: parent.right
            anchors.bottom: poster.bottom
            spacing: 6

            Control {
                id: title
                objectName: "pageTitle"
                width: Math.min(parent.width, Math.ceil(name.implicitWidth))
                focusPolicy: Qt.TabFocus
                Accessible.role: Accessible.Heading
                Accessible.name: name.text

                contentItem: Label {
                    id: name
                    text: root.franchise.title ?? ""
                    textFormat: Text.PlainText
                    font.family: Tokens.display
                    font.pixelSize: head.roomy ? Tokens.displaySize : Tokens.titleSize
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    lineHeight: 0.92
                    Accessible.ignored: true
                }
                HoverHandler { id: titleHover }
                ToolTip.visible: name.truncated && (titleHover.hovered || activeFocus && InputModality.keyboard)
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: name.text
                FocusRing { target: title; radiusInside: 4 }
            }
            Label {
                width: parent.width
                // On two lines, it breaks between two facts: never «3,9 | GB».
                text: [root.franchise.facts, root.franchise.figures].filter(part => part).join(" · ")
                      .split(" · ").map(fact => fact.replace(/ /g, "\u00a0")).join(" · ")
                color: Tokens.contrast ? Tokens.ink : Qt.alpha(Tokens.ink, 0.86)
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            Label {
                width: parent.width
                visible: text !== ""
                topPadding: 6
                text: root.franchise.nextLine ?? ""
                textFormat: Text.PlainText
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Row {
                topPadding: 8
                spacing: 10

                // Goes on with the work under way; with everything seen, there is none.
                Button {
                    readonly property string step: root.franchise.nextAction ?? ""

                    visible: Boolean(root.franchise.nextSlug)
                    enabled: step !== "busy"
                    highlighted: true
                    text: root.franchise.nextText ?? ""
                    icon.source: Theme.source(step === "play" ? Theme.icon.play
                                              : step === "retry" ? Theme.icon.retry : Theme.icon.download)
                    Accessible.name: text + ", " + (root.franchise.nextLine ?? "")
                    onClicked: root.act(root.franchise.nextSlug, step)
                }
                ToolButton {
                    id: more
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: parent.topPadding / 2
                    onArt: head.pictured && !Tokens.contrast
                    icon.source: Theme.source(Theme.icon.more)
                    display: AbstractButton.IconOnly
                    text: "Más opciones"
                    Accessible.role: Accessible.ButtonMenu
                    onClicked: groupMenu.show(more, false)
                }
            }
        }
    }

    GridView {
        id: works
        objectName: "franchiseWorks"

        readonly property real span: width - 2 * Theme.section
        readonly property int columns: Theme.posterColumns(span)
        readonly property int cardWidth: Math.floor((span - (columns - 1) * Theme.posterGap) / columns)
        readonly property real veil: Math.max(0, Math.min(1, (contentY - originY) / 60))

        anchors.fill: parent
        model: root.workList
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        acceptedButtons: Qt.NoButton
        leftMargin: Theme.section
        bottomMargin: 8
        cellWidth: cardWidth + Theme.posterGap
        cellHeight: Theme.posterCardHeight(cardWidth) + 18 + Theme.posterGap
        activeFocusOnTab: count > 0
        keyNavigationEnabled: true
        highlightFollowsCurrentItem: false
        Accessible.name: "Animes de la franquicia"
        ScrollBar.vertical: ScrollBar { topPadding: Tokens.topBarHeight + 3 }

        header: Head { width: works.span }

        footer: Item {
            width: works.span
            height: visible ? empty.height + 40 : 0
            visible: root.workList.length === 0

            EmptyState {
                id: empty
                y: 24
                width: parent.width
                title: root.archive ? "No hay animes de esta franquicia en Archivo"
                                    : "Esta franquicia no tiene animes todavía"
                action: root.archive ? "" : "Añadir anime…"
                onActed: root.addAnime()
            }
        }

        delegate: PosterCard {
            id: card

            required property var modelData
            required property int index

            width: works.cardWidth
            focusPolicy: Qt.ClickFocus
            text: modelData.shortTitle
            posterUrl: modelData.posterUrl
            caption: modelData.caption
            // Its kind and year, which are the caption once everything is seen.
            detail: modelData.facts === modelData.caption ? "" : modelData.facts
            mood: modelData.bad ? "bad" : ""
            progress: modelData.progress
            fresh: modelData.fresh
            quickAction: modelData.action
            quickName: modelData.actionText
            Accessible.name: [modelData.title, caption, detail, fresh ? "nuevo" : "", modelData.diskText].filter(part => part !== "").join(", ")
            // Its whole name, and what it takes up.
            ToolTip.visible: hovered || focusShown
            ToolTip.text: modelData.title + "\n" + modelData.diskText
            onClicked: {
                works.currentIndex = index
                root.activated(modelData.slug)
            }
            onActed: root.act(modelData.slug, modelData.action)
            Keys.onMenuPressed: workMenu.openFor(work(), card)
            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: workMenu.openFor(card.work(), null)
            }
            function work() {
                return { slug: modelData.slug, title: modelData.title, posterUrl: modelData.posterUrl, episode: -1 }
            }
        }
    }

    TabsScrim {
        x: -root.leftZone
        width: parent.width + root.leftZone
        veil: works.veil
    }

    WorkMenu {
        id: workMenu
        app: root.app
        organises: true
        onOpened: slug => root.activated(slug)
    }
    ActionMenu {
        id: groupMenu
        entries: [addEntry, copyEntry, restoreEntry, groupLine, removeEntry]

        MenuEntry {
            id: addEntry
            text: "Añadir anime…"
            onTriggered: root.addAnime()
        }
        MenuEntry {
            id: copyEntry
            text: "Copiar título"
            onTriggered: {
                root.app.copyToClipboard(root.franchise.title)
                root.app.message("Título copiado", false)
            }
        }
        MenuSeparator {
            id: groupLine
            property bool separator: true
        }
        MenuEntry {
            id: restoreEntry
            wanted: root.archive && root.slugs.length > 0
            text: "Restaurar a la biblioteca"
            onTriggered: {
                if (!root.model.archive(root.slugs, false))
                    root.app.message(root.model.error, true)
            }
        }
        MenuEntry {
            id: removeEntry
            wanted: root.slugs.length > 0
            text: root.archive ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: root.removeRequested(root.slugs, root.franchise.title)
        }
    }

    ModalDialog {
        id: addDialog
        property string failure: ""

        width: 480
        title: "Añadir a la franquicia"
        onAboutToShow: failure = ""
        onOpened: (choices.count > 0 ? choices : cancelButton).forceActiveFocus(InputModality.reason)

        Column {
            width: addDialog.availableWidth
            spacing: 12

            ComboBox {
                id: choices
                visible: count > 0
                width: parent.width
                textRole: "title"
                valueRole: "slug"
                Accessible.name: "Anime de la biblioteca"
            }
            Label {
                width: parent.width
                visible: choices.count === 0
                text: "Todos los animes de la biblioteca están en esta franquicia."
                color: Tokens.secondary
                wrapMode: Text.Wrap
            }
            Notice {
                width: parent.width
                visible: text !== ""
                tone: Tokens.danger
                text: addDialog.failure
            }
        }
        footer: DialogButtonBox {
            defaultButton: addButton
            Button {
                id: addButton
                text: "Añadir"
                enabled: choices.currentIndex >= 0
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    if (root.model.setFranchiseMember(root.franchise.id, choices.currentValue, true))
                        addDialog.close()
                    else
                        addDialog.failure = root.model.error
                }
            }
            Button {
                id: cancelButton
                text: "Cancelar"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
    }
}
