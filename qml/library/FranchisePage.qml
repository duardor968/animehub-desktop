pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A franchise: whose it is over its art, the work it goes on with and the one thing to do about it,
// then its works in order. The keyboard goes through what to do, and then the works as one stop.
Item {
    id: root

    required property AppController app
    // The place above it, {text, go}, for when the window has nowhere to go back to.
    property var home: null

    readonly property LibraryModel model: app.library
    readonly property bool underTabs: true
    readonly property var franchise: model.franchise
    readonly property var workList: franchise.works ?? []
    readonly property var slugs: franchise.slugs ?? []
    // As an anime's page: where the window was before, by its name.
    readonly property var origin: ApplicationWindow.window?.origin ?? home // qmllint disable missing-property
    readonly property bool archive: model.archivedOnly
    readonly property real leftZone: Math.max(0, (ApplicationWindow.window?.width ?? width) - width)

    signal activated(string slug)
    // Esc goes back as the window's ← does.
    signal back()
    // Its works are out of the library.
    signal removed()

    function focusTitle(reason) { (works.headerItem as Head)?.focusTitle(reason ?? InputModality.reason) }
    function group() { return { id: franchise.id, title: franchise.title, works: slugs } }
    function act(slug, action) {
        if (action === "play")
            app.continueWatching(slug)
        else
            model.act(slug)
    }

    // Another franchise, or this one opened again, from its beginning; back to it, as it was left.
    property var shownId: 0
    property var places: ({}) // how far down each one was, by id
    property real place: -1 // where it is going, until it is there
    property bool anew: false // not as it was left
    function open(other = false) {
        const back = ApplicationWindow.window?.travelling === true // qmllint disable missing-property
        anew = anew || other || !back
        place = back ? places[franchise.id] ?? 0 : 0
        Qt.callLater(settle) // once its works are there
    }
    function settle() {
        wheelScroll.cancelAnimation()
        works.cancelFlick()
        works.forceLayout()
        const end = Math.max(0, works.contentHeight + works.bottomMargin - works.height)
        works.contentY = works.originY + Math.min(place, end)
        if (anew && place === 0)
            works.currentIndex = 0
        anew = false
        place = -1
    }
    onFranchiseChanged: {
        if (franchise.id !== shownId) {
            shownId = franchise.id
            open(true)
        }
    }
    onVisibleChanged: if (visible) open()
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

    // What to do with it: goes on with the work under way (with everything seen, there is none), and
    // the rest. In the header, and in the bar that stays once the header is gone.
    component Actions: Bar {
        id: actions
        // In the bar, from which Tab goes on to the works and not to the header that is out of sight.
        property bool pinned: false

        function enter(reason) { (main.visible && main.enabled ? main : more).forceActiveFocus(reason) }
        function enterEnd(reason) { more.forceActiveFocus(reason) }

        Button {
            id: main
            readonly property string step: root.franchise.nextAction ?? ""

            wanted: Boolean(root.franchise.nextSlug)
            enabled: step !== "busy"
            highlighted: true
            text: root.franchise.nextText ?? ""
            icon.source: Theme.source(step === "play" ? Theme.icon.play
                                      : step === "retry" ? Theme.icon.retry : Theme.icon.download)
            Accessible.name: text + ", " + (root.franchise.nextLine ?? "")
            onClicked: root.app.continueWatching(root.franchise.nextSlug)
        }
        ToolButton {
            id: more
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Más opciones"
            Accessible.role: Accessible.ButtonMenu
            onClicked: groupMenu.openFor(root.group(), more)
            Keys.onPressed: event => {
                if (!actions.pinned || !works.currentItem || event.key !== Qt.Key_Tab || event.modifiers & Qt.ShiftModifier)
                    return
                event.accepted = true
                works.currentItem.forceActiveFocus(Qt.TabFocusReason)
            }
        }
    }

    component Glide: ParallelAnimation {
        NumberAnimation { properties: "x,y"; duration: Tokens.medium; easing.type: Easing.OutCubic }
        // One that was still coming when it is moved.
        NumberAnimation { property: "opacity"; to: 1; duration: Tokens.medium }
    }

    component Head: Item {
        id: head
        objectName: "franchiseHead"

        readonly property bool roomy: width >= 640
        readonly property real artHeight: height + 10
        readonly property bool pictured: String(root.franchise.backdropUrl ?? "") !== ""
        readonly property string titleText: root.franchise.title ?? ""
        readonly property string franchiseKey: String(root.franchise.id ?? "")
        readonly property real copyButtonSize: 32
        readonly property real copyGap: 6
        readonly property real maxTitleWidth: Math.max(0, words.width - copyButtonSize - copyGap)
        property bool copiedJustNow: false
        // How far down its actions end.
        readonly property real toolsEnd: words.y + tools.y + tools.height

        function focusTitle(reason) { title.forceActiveFocus(reason) }
        function enterTools(reason) { tools.enter(reason) }
        function copyTitle() {
            if (head.titleText === "")
                return
            head.copiedJustNow = true
            copiedTimer.restart()
            root.app.copyToClipboard(head.titleText)
            root.app.message("Título copiado", false)
        }

        onFranchiseKeyChanged: {
            copiedTimer.stop()
            head.copiedJustNow = false
        }

        Timer {
            id: copiedTimer
            interval: 1600
            onTriggered: head.copiedJustNow = false
        }

        height: Math.max(300, Tokens.topBarHeight + 8 + Tokens.controlHeight + 20 + Math.max(poster.height, words.height)) + 30

        BackLink {
            flat: !head.pictured || Tokens.contrast
            x: flat ? -leftPadding : 0
            y: Tokens.topBarHeight + 8
            text: root.origin?.text ?? ""
            onClicked: root.origin.go()
        }
        Picture {
            id: poster
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 30
            width: head.roomy ? 164 : 112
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

            Item {
                id: titleRow
                width: parent.width
                height: title.height

                readonly property real titlePaintedWidth: Math.min(head.maxTitleWidth, Math.ceil(name.contentWidth))
                readonly property real lastLineWidth: name.lastLineWidth > 0
                                                      ? Math.min(head.maxTitleWidth, Math.ceil(name.lastLineWidth))
                                                      : titlePaintedWidth
                readonly property real firstLineHeight: name.lineCount > 0 ? name.height / name.lineCount : name.height
                readonly property real copyX: Math.min(Math.max(0, width - head.copyButtonSize),
                                                       lastLineWidth + head.copyGap)
                readonly property real copyY: name.lineCount > 1 && name.lastLineHeight > 0
                                              ? Math.round(name.lastLineY + (name.lastLineHeight - head.copyButtonSize) / 2)
                                              : Math.round((firstLineHeight - head.copyButtonSize) / 2)

                Control {
                    id: title
                    objectName: "pageTitle"
                    width: head.maxTitleWidth
                    focusPolicy: Qt.TabFocus
                    Accessible.role: Accessible.Heading
                    Accessible.name: name.text

                    contentItem: Label {
                        id: name
                        property real lastLineWidth: 0
                        property real lastLineY: 0
                        property real lastLineHeight: 0
                        property int lastLineNum: -1

                        function resetLineMetrics() {
                            name.lastLineNum = -1
                            if (name.text === "") {
                                name.lastLineWidth = 0
                                name.lastLineY = 0
                                name.lastLineHeight = 0
                            }
                        }

                        text: head.titleText
                        textFormat: Text.PlainText
                        font.family: Tokens.display
                        font.pixelSize: head.roomy ? Tokens.displaySize : Tokens.titleSize
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        lineHeight: 0.92
                        Accessible.ignored: true
                        onTextChanged: name.resetLineMetrics()
                        onWidthChanged: name.resetLineMetrics()
                        onFontChanged: name.resetLineMetrics()
                        onLineLaidOut: line => {
                            if (line.number === 0 || line.number >= name.lastLineNum) {
                                name.lastLineNum = line.number
                                name.lastLineWidth = line.implicitWidth > 0 ? Math.min(line.width, line.implicitWidth) : line.width
                                name.lastLineY = line.y
                                name.lastLineHeight = line.height
                            }
                        }
                    }
                    HoverHandler { id: titleHover }
                    ToolTip.visible: name.truncated && ((titleHover.hovered && !copyTitleButton.hovered)
                                                        || (activeFocus && InputModality.keyboard))
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: name.text
                    FocusRing {
                        target: title
                        anchors.fill: undefined
                        x: -4
                        y: -4
                        width: Math.min(title.width, Math.ceil(name.contentWidth)) + 8
                        height: title.height + 8
                        radiusInside: 4
                    }
                }

                ToolButton {
                    id: copyTitleButton
                    objectName: "copyTitleButton"
                    wanted: head.titleText !== ""
                    enabled: wanted
                    hoverEnabled: true
                    x: titleRow.copyX
                    y: titleRow.copyY
                    width: head.copyButtonSize
                    height: head.copyButtonSize
                    display: AbstractButton.IconOnly
                    focusPolicy: Qt.TabFocus
                    icon.source: Theme.source(head.copiedJustNow ? Theme.icon.check : Theme.icon.copy)
                    icon.width: 16
                    icon.height: 16
                    icon.color: head.copiedJustNow ? Tokens.success : Tokens.ink
                    text: head.copiedJustNow ? "Título copiado" : "Copiar título"
                    hint: text
                    Accessible.name: text
                    opacity: Tokens.contrast || head.copiedJustNow || hovered || down
                             || (activeFocus && Tokens.keyboardInUse) ? 1.0 : 0.68
                    Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
                    onClicked: head.copyTitle()
                }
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
            // As far from the line over them as they were from each other.
            Item { width: 1; height: 2 }
            Actions { id: tools }
        }
    }

    // What to do with it, still at hand once the header has gone under the tabs.
    PinnedBar {
        id: bar
        readonly property Head head: works.headerItem as Head

        y: Tokens.topBarHeight
        shown: head !== null
               && head.toolsEnd - (works.contentY - works.originY) <= y + height
        title: root.franchise.title ?? ""
        posterUrl: root.franchise.posterUrl ?? ""
        margin: Theme.section
        actions: Actions { pinned: true }
        onYielded: reason => head?.enterTools(reason)
    }

    GridView {
        id: works
        objectName: "franchiseWorks"

        readonly property real span: width - 2 * Theme.section
        readonly property int columns: Theme.posterColumns(span)
        readonly property int cardWidth: Math.floor((span - (columns - 1) * Theme.posterGap) / columns)
        readonly property real veil: Math.max(0, Math.min(1, (contentY - originY) / 60))

        onContentYChanged: {
            if (root.visible && root.place < 0 && root.franchise.id === root.shownId)
                root.places[root.shownId] = contentY - originY
        }

        // What the bar covers.
        readonly property real pinnedTop: Tokens.topBarHeight + bar.reach

        anchors.fill: parent
        model: root.model.franchiseWorks
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        acceptedButtons: Qt.NoButton
        leftMargin: Theme.section
        bottomMargin: 8
        cellWidth: cardWidth + Theme.posterGap
        cellHeight: Theme.posterCardHeight(cardWidth) + 18 + Theme.posterGap
        keyNavigationEnabled: true
        highlightFollowsCurrentItem: false
        Accessible.name: "Animes de la franquicia"
        ScrollBar.vertical: ScrollBar { topPadding: Tokens.topBarHeight + 3 }
        WheelScroll { id: wheelScroll }

        // One comes in, another goes out, and the rest glide to their place.
        add: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.medium }
        }
        remove: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast }
        }
        move: Transition { Glide {} }
        displaced: Transition { Glide {} }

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
                onActed: groupMenu.addTo(root.group())
            }
        }

        delegate: PosterCard {
            id: card

            required property var modelData
            required property int index

            width: works.cardWidth
            // The one the arrows are at is the works' stop. The list itself is none: it would give the
            // keyboard to what had it last, and the header is in it.
            focusPolicy: GridView.isCurrentItem || activeFocus ? Qt.StrongFocus : Qt.ClickFocus
            Keys.onPressed: event => {
                const back = event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && event.modifiers & Qt.ShiftModifier)
                if (!bar.raised || !back)
                    return
                event.accepted = true;
                (bar.actionsItem as Actions).enterEnd(Qt.BacktabFocusReason)
            }
            text: modelData.shortTitle
            posterUrl: modelData.posterUrl
            caption: modelData.caption
            brief: modelData.caption === modelData.line ? modelData.brief : ""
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
        onOpened: slug => root.activated(slug)
    }
    FranchiseMenu {
        id: groupMenu
        app: root.app
        opens: false
        onRemoved: root.removed()
    }
}
