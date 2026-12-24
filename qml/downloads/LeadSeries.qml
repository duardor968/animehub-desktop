pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// The series on top of Descargas: what it does and how far it is, its own actions and, while
// something transfers, the speed of all the downloads.
Item {
    id: root

    required property DownloadsView downloads
    required property AppSettings settings
    property bool expanded: false

    signal toggled()
    signal animeRequested()
    // `row` has the roles of the series, as a SeriesRow does; without an anchor, at the pointer.
    signal menuRequested(var row, Item anchor)
    signal limitRequested()

    readonly property bool narrow: width < 940
    readonly property bool moving: downloads.headerMode === DownloadsView.Active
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
        const problem = [row.problemText, tone]
        return (runs ? [[row.summary], problem] : [problem, [row.summary]]).filter(part => part[0] !== "")
    }

    component Roles: Item {
        required property string slug
        required property string title
        required property string summary
        required property string amountText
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
        required property string problemAction
        required property string problemActionText
    }
    Repeater {
        model: root.downloads.current
        delegate: Roles {}
        onItemAdded: (index, item) => root.row = item as Roles
    }

    implicitHeight: narrow && panel.visible ? subject.height + 20 + panel.height : Math.max(subject.height, panel.visible ? panel.height : 0)

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menuRequested(root.row, null)
    }
    Keys.onMenuPressed: menuRequested(row, more)

    // The button that is always there.
    function focusEpisodes(reason) { episodes.forceActiveFocus(reason) }

    Item {
        id: subject
        width: root.narrow || !panel.visible ? parent.width : parent.width - panel.width - 48
        height: Math.max(poster.height, words.implicitHeight)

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
            Accessible.ignored: true

            // As its title; that one takes the keyboard.
            HoverHandler { cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: root.animeRequested() }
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

                width: Math.min(Math.ceil(implicitWidth), parent.width)
                text: root.title
                color: Tokens.ink
                font.family: Tokens.display
                font.pixelSize: Tokens.titleSize
                font.weight: Font.DemiBold
                Accessible.name: root.title + (root.line.length > 0 ? ", " + root.line.map(part => part[0]).join(" · ") : "")
                ToolTip.visible: hovered && label !== null && label.truncated
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: root.title
                onClicked: root.animeRequested()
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
                    text: root.row !== null && root.row.forcedCount > 1 ? root.row.forcedCount + " forzadas" : "Forzada"
                }
            }
            ProgressBar {
                visible: root.moving || root.downloads.headerProgress > 0
                width: Math.min(parent.width, 560)
                value: root.downloads.headerProgress
                indeterminate: root.moving && root.downloads.headerProgress === 0
                tone: root.moving ? Tokens.accent : Tokens.muted
                Accessible.name: figures.text
            }
            Label {
                id: figures
                visible: text !== ""
                width: parent.width
                text: root.downloads.headerActiveSummary !== "" ? root.downloads.headerActiveSummary
                                                                : root.row?.amountText ?? ""
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Tokens.inkAt(0.86)
                font.pixelSize: Tokens.metaSize
                font.features: ({ "tnum": 1 })
            }
            Label {
                visible: text !== ""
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

            Flow {
                width: parent.width
                topPadding: 6
                spacing: 8

                ProblemButton {
                    onArt: true
                    downloads: root.downloads
                    slug: root.downloads.headerSlug
                    title: root.title
                    problem: root.problemAction
                    actionText: root.row?.problemActionText ?? ""
                }
                TransportButton {
                    onArt: true
                    downloads: root.downloads
                    slug: root.downloads.headerSlug
                    title: root.title
                    pauses: root.canPause && (root.runs || root.problemAction === "")
                    resumes: !pauses && (root.row?.canResume ?? false) && root.problemAction === ""
                }
                Button {
                    visible: (root.row?.hasForceable ?? false) && !root.canPause && root.problemAction === ""
                             && !(root.row?.canResume ?? false)
                    onArt: true
                    text: "Forzar descarga"
                    icon.source: Theme.source(Theme.icon.force)
                    icon.width: 14
                    icon.height: 14
                    Accessible.name: text + ", " + root.title
                    ToolTip.visible: hovered
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: "Empieza ya, sin esperar a la cola ni al horario"
                    onClicked: root.downloads.forceSeries(root.downloads.headerSlug)
                }
                Button {
                    id: episodes
                    objectName: "heroEpisodesToggle"
                    onArt: true
                    text: root.expanded ? "Ocultar episodios" : "Episodios (" + root.downloads.headerTaskCount + ")"
                    Accessible.name: (root.expanded ? "Ocultar episodios de " : "Episodios de ") + root.title
                    Accessible.checkable: true
                    Accessible.checked: root.expanded
                    onClicked: root.toggled()
                }
                ToolButton {
                    id: more
                    onArt: true
                    display: AbstractButton.IconOnly
                    text: "Más opciones"
                    icon.source: Theme.source(Theme.icon.more)
                    Accessible.name: "Más opciones de " + root.title
                    onClicked: root.menuRequested(root.row, more)
                }
            }
        }
    }

    SpeedPanel {
        id: panel
        visible: root.moving
        anchors.right: parent.right
        y: root.narrow ? subject.height + 20 : 0
        width: root.narrow ? parent.width : Math.min(420, Math.round(parent.width * 0.34))
        graphHeight: root.narrow ? 48 : 70
        downloads: root.downloads
        settings: root.settings
        onLimitRequested: root.limitRequested()
    }
}
