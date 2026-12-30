pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// The series on top of Descargas: what it does and how far it is, its own actions and, while
// something transfers, the speed of all the downloads: its figures and, along the foot and as far
// as the window goes, its last minutes. It is chosen as the rows under it, and goes with them.
Item {
    id: root

    required property DownloadsView downloads
    required property AppSettings settings
    required property DownloadsSelection selection
    property bool expanded: false
    // From its right side to the window's.
    property real beyond: 0

    signal toggled()
    signal animeRequested()
    // `row` has the roles of the series, as a SeriesRow does; without an anchor, at the pointer.
    signal menuRequested(var row, Item anchor)
    signal limitRequested()

    readonly property bool selecting: selection.count > 0
    readonly property bool chosen: selection.count > 0 && selection.holds(DownloadsSelection.Line, downloads.headerSlug)
    readonly property bool narrow: width < 1000
    readonly property bool moving: downloads.headerMode === DownloadsView.Active
    // The figures, beside the words of the series or, narrow, under them.
    readonly property real figuresRoom: narrow ? 300 : 420
    // What the speed takes under the words: all of it, or only the foot of the horizon. Its place stays
    // while there is a queue, for nothing under it to move when it stops and goes on; narrow, with its
    // figures at rest: the horizon would go on sliding, and drawing, for the three minutes it tells of.
    readonly property bool stays: downloads.headerMode !== DownloadsView.Failed
    property real speedFoot: stays ? (narrow ? 104 : 24) : 0
    readonly property real overhang: narrow ? 0 : speedFoot
    readonly property string title: downloads.headerTitle

    // The one row of the model, kept while another series takes its place: the buttons stay, and
    // the keyboard with them.
    property Roles row: null
    readonly property color tone: row !== null && row.failed > 0 ? Tokens.danger : Tokens.warning
    readonly property string problemAction: row?.problemAction ?? ""
    readonly property bool canPause: row?.canPause ?? false
    readonly property bool runs: row?.running ?? false
    readonly property string aside: row === null ? ""
        : [row.canRetryNow ? "" : row.notice, row.engineLine].filter(part => part !== "").join(" · ")
    readonly property var line: {
        if (row === null)
            return []
        const problem = [row.problemText, tone, row.problemWhole]
        return (runs ? [[row.summary], problem] : [problem, [row.summary]]).filter(part => part[0] !== "")
    }

    component Roles: Item {
        required property string slug
        required property string title
        required property string summary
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
        required property bool filesGone
        required property var problems
        required property string problemText
        required property string problemWhole
        required property string problemAction
        required property string problemActionText
    }
    Repeater {
        model: root.downloads.current
        delegate: Roles {}
        onItemAdded: (index, item) => root.row = item as Roles
    }

    implicitHeight: subject.height + speedFoot
    Behavior on speedFoot { Presence {} }

    component Measure: Text { visible: false; font: episodes.font }
    component Presence: NumberAnimation {
        duration: Tokens.medium
        easing.type: Easing.OutCubic
    }

    component Problem: ProblemButton {
        width: implicitWidth - actions.lacking
        deaf: arriving.running
        downloads: root.downloads
        slug: root.downloads.headerSlug
        title: root.title
        actionText: root.row?.problemActionText ?? ""
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menuRequested(root.row, null)
    }
    Keys.onMenuPressed: menuRequested(row, more.visible ? more : episodes)

    // Another series comes under the same buttons: for a moment, a second press was for the one before.
    readonly property string slug: downloads.headerSlug
    property string before
    onSlugChanged: {
        if (before !== "" && slug !== "")
            arriving.restart()
        before = slug
    }
    Timer { id: arriving; interval: 600 }

    // The button that is always there.
    function focusEpisodes(reason) { episodes.forceActiveFocus(reason) }
    function focusTitle(reason) { heading.forceActiveFocus(reason) }
    // With the pointer the keyboard comes along, for Esc and the space bar.
    function choose(extend) {
        focusTitle(Qt.MouseFocusReason)
        selection.choose(DownloadsSelection.Line, downloads.headerSlug, extend)
    }

    // As on a row: with Ctrl or Mayús a click chooses, and with something chosen any does.
    component Choosing: MouseArea {
        anchors.fill: parent
        onPressed: mouse => mouse.accepted = root.selecting || (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0
        onClicked: mouse => root.choose(mouse.modifiers & Qt.ShiftModifier)
    }
    Item {
        id: subject
        // What its words have beside the figures, whether these are on view or not.
        readonly property real beside: root.width - (root.narrow ? 0 : root.figuresRoom + 48) - words.x

        width: root.narrow || !root.moving ? parent.width : parent.width - root.figuresRoom - 48
        height: Math.max(poster.height, words.implicitHeight)

        HoverHandler { id: over }
        Choosing {}
        RectangularShadow {
            anchors.fill: poster
            visible: !Tokens.contrast
            radius: 8
            offset.y: 6
            blur: 22
            color: Tokens.shadow
            opacity: Tokens.dark ? 0.55 : 0.28
        }
        Picture {
            id: poster
            width: 108
            height: 153
            radius: 8
            source: root.downloads.headerPoster
            corner: mark

            // As its title; that one takes the keyboard.
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: mouse => {
                    if (root.selecting || mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))
                        root.choose(mouse.modifiers & Qt.ShiftModifier)
                    else
                        root.animeRequested()
                }
            }
            SelectionMark {
                id: mark
                size: 42
                reach: 40
                checked: root.chosen
                hand: over
                focused: heading.activeFocus && InputModality.keyboard
                selecting: root.selecting
                Accessible.name: "Seleccionar " + root.title
                onChosen: extend => root.choose(extend)
            }
        }

        Column {
            id: words
            anchors.left: poster.right
            anchors.leftMargin: 22
            anchors.right: parent.right
            spacing: 8

            LinkText {
                id: heading
                readonly property Label label: contentItem as Label

                width: Math.min(Math.ceil(implicitWidth), subject.beside)
                text: root.title
                color: Tokens.ink
                font.family: Tokens.display
                font.pixelSize: Tokens.titleSize
                font.weight: Font.DemiBold
                Accessible.name: root.title + (root.line.length > 0 ? ", " + root.line.map(part => part[0]).join(" · ") : "")
                                 + (root.chosen ? ", seleccionado" : "")
                Keys.onSpacePressed: event => {
                    if (!event.isAutoRepeat)
                        root.selection.choose(DownloadsSelection.Line, root.downloads.headerSlug,
                                              event.modifiers & Qt.ShiftModifier)
                }
                ToolTip.visible: hovered && label !== null && label.truncated
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: root.title
                onClicked: root.selecting ? root.selection.choose(DownloadsSelection.Line, root.downloads.headerSlug)
                                          : root.animeRequested()

                Choosing {}
            }
            Item {
                width: parent.width
                height: doing.implicitHeight

                StateLine {
                    id: doing
                    width: Math.min(Math.ceil(implicitWidth), parent.width - (forced.visible ? forced.width + 10 : 0))
                    parts: root.line
                    color: Tokens.inkAt(0.90)
                    font.pixelSize: Tokens.bodySize
                }
                StateChip {
                    id: forced
                    anchors.left: doing.right
                    anchors.leftMargin: 10
                    anchors.verticalCenter: doing.verticalCenter
                    visible: (root.row?.forcedCount ?? 0) > 0
                    text: root.row !== null && root.row.forcedCount > 1 ? Theme.count(root.row.forcedCount) + " forzadas" : "Forzada"
                }
            }
            // This line and the next one are always there: on stopping and going on, nothing under them
            // moves.
            ProgressBar {
                width: Math.min(subject.beside, 560)
                value: root.downloads.headerProgress
                indeterminate: root.moving && !root.downloads.disconnected && root.downloads.headerProgress === 0
                tone: root.moving && !root.downloads.disconnected ? Tokens.accent : Tokens.muted
                Accessible.name: figures.text
            }
            Label {
                id: figures
                width: parent.width
                text: root.downloads.headerFigures
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Tokens.inkAt(0.86)
                font.pixelSize: Tokens.metaSize
                font.features: ({ "tnum": 1 })
            }
            Label {
                id: aside
                // What it says comes and goes with what the series does: once said, its place stays.
                readonly property string said: text !== "" ? root.downloads.headerSlug : ""
                property string keptFor
                onSaidChanged: if (said !== "") keptFor = said
                visible: text !== "" || keptFor === root.downloads.headerSlug
                width: parent.width
                text: root.aside
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                color: Tokens.inkAt(0.70)
                font.pixelSize: Tokens.metaSize
                ToolTip.visible: asideOver.hovered && truncated
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: text

                HoverHandler { id: asideOver }
            }

            Item {
                width: parent.width
                height: actions.y + actions.height

                // As the buttons write them: what the metrics of the font say is some pixels apart.
                Measure { id: pausing; text: "Pausar" }
                Measure { id: resuming; text: "Reanudar" }
                Measure { id: forcing; text: "Forzar descarga" }
                Measure { id: waiting; text: "Reintentar ahora" }
                Measure { id: solving; text: root.row?.problemActionText ?? "" }

                // What pauses it or moves it on goes first, as wide whichever it is, and what comes and
                // goes, last: the rest stays in its place. While choosing, it is the other bar that
                // acts: here only its episodes stay, where they were.
                Bar {
                    id: actions
                    // Without choosing, where its episodes are and how far it goes.
                    property real before: 0
                    property real reach: 0

                    onImplicitWidthChanged: if (!root.selecting) reach = implicitWidth
                    x: root.selecting ? before : 0
                    y: 6
                    available: root.width - words.x
                    yields: [transport]

                    readonly property real place: Math.ceil(Math.max(pausing.implicitWidth, resuming.implicitWidth,
                                                                     forcing.implicitWidth, waiting.implicitWidth))

                    Problem {
                        problem: root.selecting || transport.wanted ? "" : root.problemAction
                        margin: 18 + Math.max(0, actions.place - Math.ceil(solving.implicitWidth)) / 2
                    }
                    TransportButton {
                        id: transport
                        wanted: !root.selecting && (pauses || resumes)
                        deaf: arriving.running
                        place: actions.place
                        downloads: root.downloads
                        slug: root.downloads.headerSlug
                        title: root.title
                        pauses: root.canPause && (root.runs || root.problemAction === "")
                        resumes: !pauses && (root.row?.canResume ?? false)
                    }
                    Button {
                        wanted: !root.selecting && (root.row?.hasForceable ?? false) && !root.canPause && root.problemAction === ""
                                && !(root.row?.canResume ?? false)
                        margin: 18 + (actions.place - Math.ceil(forcing.implicitWidth)) / 2
                        text: "Forzar descarga"
                        icon.source: Theme.source(Theme.icon.force)
                        icon.width: 14
                        icon.height: 14
                        Accessible.name: text + ", " + root.title
                        hint: "Empieza ya, sin esperar a la cola ni al horario"
                        onClicked: {
                            if (!arriving.running)
                                root.downloads.forceSeries(root.downloads.headerSlug)
                        }
                    }
                    Button {
                        id: episodes
                        objectName: "heroEpisodesToggle"
                        onXChanged: if (!root.selecting) actions.before = x
                        text: root.expanded ? "Ocultar episodios" : "Ver episodios"
                        Accessible.name: text + " de " + root.title
                        Accessible.checkable: true
                        Accessible.checked: root.expanded
                        onClicked: root.toggled()
                    }
                    ToolButton {
                        id: more
                        wanted: !root.selecting
                        display: AbstractButton.IconOnly
                        text: "Más opciones"
                        icon.source: Theme.source(Theme.icon.more)
                        Accessible.name: "Más opciones de " + root.title
                        onClicked: root.menuRequested(root.row, more)
                    }
                    Problem { problem: transport.wanted ? root.problemAction : "" }
                }
            }
        }
    }

    SpeedHorizon {
        id: horizon
        // The figures of the series change by the second: they have a room of their own.
        readonly property real wordsEnd: root.narrow ? root.figuresRoom - 24
                                     : words.x + Math.max(320, actions.reach, widthOf(figures), widthOf(aside)) + 12
        function widthOf(label) { return label.visible ? Math.ceil(label.contentWidth) : 0 }

        visible: opacity > 0
        opacity: root.moving ? 1 : 0
        Behavior on opacity { Presence {} }
        x: root.narrow ? root.figuresRoom - 24 : words.x + 320 + 12
        width: root.width + root.beyond - x
        height: root.narrow ? 90 : 108
        y: subject.height + (root.narrow ? 20 : 30 - height)
        clear: Math.max(0, wordsEnd - x)
        downloads: root.downloads
        settings: root.settings
        onLimitRequested: root.limitRequested()
    }

    SpeedFigures {
        visible: opacity > 0
        opacity: root.moving || root.narrow && root.stays ? 1 : 0
        Behavior on opacity { Presence {} }
        x: root.narrow ? 0 : root.width - width
        y: root.narrow ? subject.height + 20 : 0
        narrow: root.narrow
        downloads: root.downloads
        moment: horizon.moment
        shared: horizon.shared
    }
}
