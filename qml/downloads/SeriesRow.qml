pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A series in Descargas, transferring, in line or finished: what it does in one line, the action
// that applies and, unfolded, its episodes. In line it is dragged by its row, and moved with Alt+↑
// and Alt+↓; a finished one drags its videos out of the window, with those of all the chosen ones if
// it is one of them. It is chosen by the corner of its cover, with Ctrl or Mayús held or with the
// space bar; with something chosen, any click chooses but the one on its arrow, which unfolds as ever.
FocusScope {
    id: root

    required property int index
    required property string slug
    required property string title
    required property url poster
    required property string summary
    required property string amountText
    required property real progress
    required property string percentText
    required property int failed
    required property bool canPause
    required property bool canResume
    required property bool canRetry
    required property bool canRetryNow
    required property string engineLine
    required property bool first
    required property bool last
    required property string cancelText
    required property int cancelCount
    required property int filesOnDisk
    required property string diskText
    required property string watchText
    required property bool hasFolder
    required property string notice
    required property bool running
    required property int forcedCount
    required property bool hasForceable
    required property string runningSpeedText
    required property bool filesGone
    required property var problems
    required property string problemText
    required property string problemWhole
    required property string problemAction
    required property string problemActionText
    required property DownloadEpisodesModel tasks

    required property DownloadsView downloads
    required property DownloadsSelection selection
    // Of what it is chosen (DownloadsSelection.Section).
    required property int part
    // In "Completadas".
    property bool finished: false
    // In "Más tarde": it is started, not moved nor paused.
    property LaterView later: null
    // In "A continuación", with others.
    property bool sortable: false
    property bool compact: false
    // It has just come where another was: what is pressed was for that one.
    property bool deaf: false
    property bool expanded: false
    // How far it steps aside while another row is dragged over it.
    property real displacement: 0
    // The part of the list on view, for the episodes: how far down it starts, and its height.
    property real viewTop: 0
    property real viewHeight: 0

    readonly property bool selecting: selection.count > 0
    // By the count, which tells of every change.
    readonly property bool chosen: selection.count > 0 && selection.holds(part, slug)

    readonly property bool narrow: width < 900
    // Nothing of it starts by itself: the queue is paused or out of its hours.
    readonly property bool held: !downloads.queueRunning || downloads.scheduleBlocked
    // The quota of a server, when what waits for it does not say so already.
    readonly property string aside: [canRetryNow ? "" : notice, engineLine].filter(part => part !== "").join(" · ")
    readonly property int headHeight: compact ? 48 : aside !== "" ? 98 : 80
    // [text, colour], in order.
    readonly property var line: lineWith(amountText)
    function lineWith(amount) {
        const problem = [problemText, tone, problemWhole]
        const parts = later ? [[summary], [amount], problem]
                      : running ? [[summary], [percentText], [runningSpeedText], problem, [amount]]
                              : [problem, [summary], [percentText], [amount]]
        if (compact)
            parts.push([aside])
        return parts.filter(part => part[0] !== "")
    }
    readonly property color tone: failed > 0 ? Tokens.danger : Tokens.warning
    readonly property string plainLine: line.map(part => part[0]).join(" · ")
    readonly property bool dragging: sorter.active

    signal toggled()
    // At `anchor`, or at the pointer without one.
    signal menuRequested(Item anchor)
    signal episodeMenuRequested(EpisodeLine episode, Item anchor)
    signal episodeCancelRequested(EpisodeLine episode)
    signal stepRequested(int step)
    signal dragged(real offset)
    signal dropped()

    function focusHead(reason) { headerTrigger.forceActiveFocus(reason) }
    // With the pointer the keyboard comes along, for Esc and the space bar.
    function choose(extend) {
        focusHead(Qt.MouseFocusReason)
        selection.choose(part, slug, extend)
    }

    implicitHeight: headHeight + fold.height
    z: dragging || settle.running ? 2 : 0

    transform: [
        Translate { id: shift },
        Translate {
            y: root.displacement
            Behavior on y { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
        }
    ]
    NumberAnimation {
        id: settle
        target: shift
        property: "y"
        to: 0
        duration: Tokens.medium
        easing.type: Easing.OutCubic
    }
    // Under the pointer, whatever the page scrolls meanwhile.
    function drag(offset) { shift.y = offset }

    // ↑ and ↓ go through the rows and, unfolded, their episodes.
    Keys.onPressed: event => {
        const step = event.key === Qt.Key_Up ? -1 : event.key === Qt.Key_Down ? 1 : 0
        if (step === 0) {
            if (event.key === Qt.Key_Menu) {
                event.accepted = true
                root.menuRequested(more())
            }
            return
        }
        event.accepted = true
        const list = episodes.item as EpisodeList
        const inside = list !== null && list.entered
        if (event.modifiers & Qt.AltModifier) {
            if (!finished && !later && !inside)
                downloads.move(slug, step < 0 ? DownloadsView.Up : DownloadsView.Down)
        } else if (step > 0 && !inside && list !== null) {
            list.enter()
        } else if (step < 0 && inside) {
            focusHead(Qt.BacktabFocusReason)
        } else {
            stepRequested(step)
        }
    }
    function more() { return (body.item as Body)?.moreButton ?? headerTrigger }

    Item {
        id: header
        width: parent.width
        height: root.headHeight

        HoverHandler { id: over }

        // Beside its buttons, never around them.
        AbstractButton {
            id: headerTrigger
            x: -10
            width: parent.width + 28 // «Descargar» reaches further than its text
            height: parent.height
            focus: true
            focusPolicy: Qt.StrongFocus
            Accessible.role: Accessible.Button
            Accessible.name: root.title + ", " + root.plainLine
                             + (root.aside !== "" && !root.compact ? ", " + root.aside : "")
                             + (root.chosen ? ", seleccionado" : "")
            // QML has no expanded state: a toggle reads as one.
            Accessible.checkable: true
            Accessible.checked: root.expanded
            Accessible.onPressAction: click()
            Keys.onReturnPressed: root.toggled()
            Keys.onEnterPressed: root.toggled()
            Keys.onSpacePressed: event => {
                if (!event.isAutoRepeat)
                    root.selection.choose(root.part, root.slug, event.modifiers & Qt.ShiftModifier)
            }
            onClicked: {
                if (root.selecting)
                    root.choose(false)
                else
                    root.toggled()
            }

            background: Rectangle {
                radius: Tokens.controlRadius
                color: root.dragging ? Tokens.overlay
                       : Tokens.layer(root.chosen ? (over.hovered ? 0.12 : 0.09)
                                      : headerTrigger.down ? 0.035 : over.hovered ? 0.06 : 0)
                border.width: root.dragging ? 1 : root.chosen ? Tokens.outline : 0
                border.color: root.dragging ? Tokens.overlayEdge : Tokens.outlineOf(true)
                Behavior on color { ColorAnimation { duration: Tokens.fast } }
                FocusRing { target: headerTrigger; radiusInside: parent.radius; inset: true }
            }
            contentItem: Item {}

            // With Ctrl or Mayús a click chooses, as in any list.
            MouseArea {
                anchors.fill: parent
                onPressed: mouse => mouse.accepted = (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0
                onClicked: mouse => root.choose(mouse.modifiers & Qt.ShiftModifier)
            }
            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: root.menuRequested(null)
            }
            DragHandler {
                id: sorter
                enabled: root.sortable && !root.selecting
                target: null
                xAxis.enabled: false
                dragThreshold: 6
                grabPermissions: PointerHandler.CanTakeOverFromAnything | PointerHandler.TakeOverForbidden
                cursorShape: Qt.ClosedHandCursor
                onActiveTranslationChanged: if (active) root.dragged(activeTranslation.y)
                onActiveChanged: {
                    if (active) {
                        settle.stop()
                    } else {
                        root.dropped()
                        settle.restart()
                    }
                }
            }
            FileDrag {
                ready: root.finished && (root.chosen || root.filesOnDisk > 0)
                files: () => root.chosen ? root.selection.files() : root.downloads.files(root.slug)
            }
        }

        // The rows past the first screen fill in as the page is already up.
        Loader {
            id: body
            anchors.fill: parent
            asynchronous: root.index >= 12
            sourceComponent: Body {}
        }
    }

    // What it does; with no room for all of it, what there is of the series goes first.
    component Doing: StateLine {
        id: doing
        parts: measure.advanceWidth > width ? root.lineWith("") : root.line

        TextMetrics { id: measure; font: doing.font; text: root.plainLine }
    }
    component Body: Item {
        readonly property alias moreButton: moreOptions

        Picture {
            id: cover
            anchors.verticalCenter: parent.verticalCenter
            width: root.compact ? 24 : 44
            height: root.compact ? 34 : 62
            opacity: root.filesGone ? 0.5 : 1
            source: root.poster
            corner: mark

            SelectionMark {
                id: mark
                size: root.compact ? 18 : 30
                reach: root.compact ? 18 : 30
                checked: root.chosen
                hand: over
                focused: headerTrigger.activeFocus && InputModality.keyboard
                selecting: root.selecting
                Accessible.name: "Seleccionar " + root.title
                onChosen: extend => root.choose(extend)
            }
        }

        Column {
            id: words
            anchors.left: cover.right
            anchors.leftMargin: 14
            anchors.right: actions.left
            anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            spacing: 5

            Item {
                width: parent.width
                height: name.implicitHeight

                Label {
                    id: name
                    width: Math.min(Math.ceil(implicitWidth), root.compact ? Math.round(parent.width * 0.42)
                                    : parent.width - 20 - (forced.visible ? forced.width + 10 : 0))
                    text: root.title
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.weight: Font.DemiBold
                    Accessible.ignored: true
                    ToolTip.visible: nameOver.hovered && truncated
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: text

                    HoverHandler { id: nameOver }
                }
                Glyph {
                    id: chevron
                    anchors.left: name.right
                    anchors.leftMargin: 8
                    anchors.verticalCenter: name.verticalCenter
                    glyph: root.expanded ? Theme.icon.chevronUp : Theme.icon.chevronDown
                    size: 10
                    color: (root.selecting ? unfold.containsMouse : over.hovered) ? Tokens.ink : Tokens.muted

                    MouseArea {
                        id: unfold
                        anchors.fill: parent
                        anchors.margins: -9
                        enabled: root.selecting
                        hoverEnabled: true
                        onClicked: {
                            root.focusHead(Qt.MouseFocusReason)
                            root.toggled()
                        }
                    }
                }
                StateChip {
                    id: forced
                    anchors.left: chevron.right
                    anchors.leftMargin: 10
                    anchors.verticalCenter: name.verticalCenter
                    visible: root.forcedCount > 0
                    text: root.forcedCount > 1 ? Theme.count(root.forcedCount) + " forzadas" : "Forzada"
                }
                // Compact, all in one line.
                Doing {
                    visible: root.compact
                    anchors.left: forced.visible ? forced.right : chevron.right
                    anchors.leftMargin: 16
                    anchors.right: parent.right
                    anchors.baseline: name.baseline
                }
            }
            Doing {
                visible: !root.compact
                width: parent.width
            }
            Label {
                visible: !root.compact && root.aside !== ""
                width: parent.width
                text: root.aside
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
                ToolTip.visible: asideOver.hovered && truncated
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: text

                HoverHandler { id: asideOver }
            }
            ProgressBar {
                visible: !root.compact && !root.finished && (root.running || root.progress > 0)
                width: Math.min(parent.width, 420)
                value: root.progress
                indeterminate: root.running && !root.downloads.disconnected && root.progress === 0
                tone: root.running && !root.downloads.disconnected ? Tokens.accent : Tokens.muted
                Accessible.name: root.title + ", " + Math.round(root.progress * 100) + " %"
            }
        }
        // Compact, along the row's foot.
        ProgressBar {
            visible: root.compact && root.running
            anchors.left: words.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: Tokens.contrast ? 3 : 2
            value: root.progress
            indeterminate: !root.downloads.disconnected && root.progress === 0
            Accessible.name: root.title + ", " + Math.round(root.progress * 100) + " %"
        }

        Row {
            id: actions
            anchors.right: parent.right
            anchors.rightMargin: -10 // its last sign ends where the page does
            anchors.verticalCenter: parent.verticalCenter
            spacing: 2
            // While choosing, it is the bar that acts: they leave their room as it is.
            opacity: root.selecting ? 0 : 1
            Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
            enabled: !root.selecting

            Loader { sourceComponent: root.finished ? whenFinished : root.later ? whenLater : whenInLine }
            ToolButton {
                id: moreOptions
                display: AbstractButton.IconOnly
                text: "Más opciones"
                icon.source: Theme.source(Theme.icon.more)
                Accessible.name: "Más opciones de " + root.title
                onClicked: root.menuRequested(moreOptions)
            }
        }
    }

    Component {
        id: whenInLine

        // What comes and goes, before what stays: nothing moves under the pointer. Narrow, with the
        // other two, forcing it is left to «⋯».
        Row {
            spacing: 2

            Loader {
                active: root.held && root.hasForceable && !(root.narrow && root.problemAction !== "" && transport.wanted)
                visible: active
                sourceComponent: Button {
                    flat: true
                    text: "Forzar descarga"
                    icon.source: Theme.source(Theme.icon.force)
                    icon.width: 14
                    icon.height: 14
                    Accessible.name: text + ", " + root.title
                    ToolTip.visible: hovered
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: "Empieza ya, sin esperar a la cola ni al horario"
                    onClicked: root.downloads.forceSeries(root.slug)
                }
            }
            ProblemButton {
                flat: true
                deaf: root.deaf
                downloads: root.downloads
                slug: root.slug
                title: root.title
                problem: root.problemAction
                actionText: root.problemActionText
            }
            TransportButton {
                id: transport
                flat: true
                deaf: root.deaf
                downloads: root.downloads
                slug: root.slug
                title: root.title
                pauses: root.canPause && (root.running || root.problemAction === "")
                resumes: !pauses && root.canResume
            }
            // Pressed and gone, its place stays until the pointer leaves the row: what is before it
            // does not come under the hand.
            Item {
                id: vacated
                property bool kept: false
                readonly property bool gone: !transport.wanted
                onGoneChanged: kept = gone && over.hovered
                Connections {
                    target: over
                    function onHoveredChanged() { vacated.kept = false }
                }

                visible: kept
                width: transport.width
                height: transport.height
            }
        }
    }
    Component {
        id: whenLater

        // With no server for any of them, looked for again.
        Button {
            flat: true
            text: root.canRetry ? "Reintentar" : "Descargar"
            icon.source: Theme.source(root.canRetry ? Theme.icon.retry : Theme.icon.download)
            icon.width: 14
            icon.height: 14
            Accessible.name: text + ", " + root.title
            onClicked: root.canRetry ? root.later.lookAgain(root.slug) : root.later.start(root.slug)
        }
    }
    Component {
        id: whenFinished

        Row {
            spacing: 2

            ProblemButton {
                flat: true
                downloads: root.downloads
                slug: root.slug
                title: root.title
                problem: root.problemAction
                actionText: root.problemActionText
            }
            Button {
                visible: root.filesGone || root.watchText !== ""
                flat: true
                text: root.filesGone ? Theme.againLabel : root.watchText
                icon.source: Theme.source(root.filesGone ? Theme.icon.download : Theme.icon.play)
                icon.width: 14
                icon.height: 14
                Accessible.name: text + ", " + root.title
                onClicked: root.filesGone ? root.downloads.downloadAgain(root.slug)
                                          : root.downloads.watchNext(root.slug)
            }
            Button {
                visible: root.hasFolder && !root.narrow
                flat: true
                text: "Abrir la carpeta"
                icon.source: Theme.source(Theme.icon.folder)
                Accessible.name: text + ", " + root.title
                onClicked: root.downloads.openSeriesFolder(root.slug)
            }
            ToolButton {
                visible: root.hasFolder && root.narrow
                display: AbstractButton.IconOnly
                text: "Abrir la carpeta"
                icon.source: Theme.source(Theme.icon.folder)
                Accessible.name: text + ", " + root.title
                onClicked: root.downloads.openSeriesFolder(root.slug)
            }
        }
    }

    Item {
        id: fold
        property real shown: root.expanded ? 1 : 0

        y: root.headHeight
        width: parent.width
        height: episodes.item ? Math.round((episodes.implicitHeight + 12) * shown) : 0
        visible: height > 0
        opacity: shown
        clip: shown < 1
        Behavior on shown { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

        Loader {
            id: episodes
            active: root.expanded || fold.shown > 0
            x: root.compact ? 38 : 24
            width: parent.width - x
            sourceComponent: EpisodeList {
                episodes: root.tasks
                downloads: root.downloads
                later: root.later
                slug: root.slug
                compact: root.compact
                narrow: root.narrow
                selecting: root.selecting
                viewTop: root.viewTop - root.y - root.headHeight
                viewHeight: root.viewHeight
                onMenuRequested: (episode, anchor) => root.episodeMenuRequested(episode, anchor)
                onCancelRequested: episode => root.episodeCancelRequested(episode)
            }
        }
    }
}
