pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// An episode of a series in Descargas: its still, how it goes and what can be done with it, or all
// of it in one line of a table (`compact`). A finished one drags its video out of the window.
FocusScope {
    id: root

    required property int index
    required property var taskId
    required property string episode
    required property string label
    required property string title
    required property url stillUrl
    required property string stateGroup
    required property string stateText
    required property real progress
    required property string percentText
    required property string speedText
    required property string sizeText
    required property string etaText
    required property string detail
    required property bool hasFile
    required property bool canPause
    required property bool canResume
    required property bool canRetry
    required property bool canRetryNow
    required property bool waitsOffline
    required property bool canCancel
    required property bool forced
    required property bool canForce
    required property bool canMoveUp
    required property bool canMoveDown
    required property string partial

    required property DownloadsView downloads
    // In "Más tarde".
    property LaterView later: null
    property string slug
    property bool compact: false
    property bool narrow: false
    property bool selecting: false
    // Of the bar in the table, the same in every row.
    property real barWidth: 0
    // The row of its list with the keyboard: the only one whose buttons Tab reaches.
    property bool current: false
    // Asked of the window: Qt refuses to take Tab from the item it still has as focused.
    readonly property bool reached: {
        for (let up = Window.activeFocusItem; !current && up !== root; up = up.parent) {
            if (up === null)
                return false
        }
        return true
    }

    readonly property bool completed: stateGroup === "completed"
    readonly property bool running: stateGroup === "running"
    readonly property bool failed: stateGroup === "failed"
    readonly property bool advances: running && !downloads.disconnected
    readonly property bool held: !later && (!downloads.queueRunning || downloads.scheduleBlocked)
    // One JDownloader never answered about may be there still: it is not taken out.
    readonly property bool canRemove: failed && canRetry
    // The band over the page tries again all that waits for the connection.
    readonly property string mainAction: completed ? (hasFile ? "play" : "") : waitsOffline ? ""
                                         : canRetry || canRetryNow ? "retry"
                                         : later ? "start" : canResume ? "resume" : canPause ? "pause" : ""
    readonly property string fullTitle: title !== "" ? label + " · " + title : label
    readonly property Item menuAnchor: more.visible ? more : line

    readonly property string status: {
        const known = text => text !== "" && text !== "—"
        const size = sizeText.replace(" · En disco", "").replace(" · Eliminado", "")
        if (failed)
            return detail !== "" ? detail : stateText
        if (completed)
            return !hasFile ? stateText : known(size) && size !== "En disco" ? stateText + " · " + size : stateText
        if (canRetryNow && detail !== "")
            return detail
        // Its percentage already says that it downloads.
        const figure = percentText.endsWith("%")
        const parts = running && figure && stateText.startsWith("Descargando") ? [percentText]
                      : [stateText.replace(" · Forzada", ""), figure ? percentText : ""]
        return parts.concat([speedText, sizeText, etaText]).filter(known).join(" · ")
    }
    readonly property bool barred: !completed && !failed && (running || progress > 0)

    signal menuRequested(Item anchor)
    signal cancelRequested()

    function focusLine(reason) { line.forceActiveFocus(reason) }
    function retry() {
        if (later)
            later.lookAgain(slug)
        else
            downloads.retry(taskId)
    }

    HoverHandler { id: over }
    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menuRequested(null)
    }

    Item {
        id: line
        anchors.fill: parent
        anchors.leftMargin: -8
        anchors.rightMargin: -12
        focus: true
        activeFocusOnTab: root.reached
        Accessible.role: Accessible.ListItem
        Accessible.name: root.fullTitle + ", " + root.status + (root.forced ? ", forzada" : "")
        Accessible.focusable: true

        TapHandler { onTapped: line.forceActiveFocus(Qt.MouseFocusReason) }
        FileDrag {
            ready: root.completed && root.hasFile
            files: () => root.downloads.files(root.slug, root.taskId)
        }
        Rectangle {
            anchors.fill: parent
            radius: Tokens.controlRadius
            color: Tokens.layer(over.hovered ? 0.05 : 0)
            FocusRing { target: line; radiusInside: parent.radius; inset: true }
        }
    }

    Picture {
        id: still
        visible: !root.compact
        anchors.verticalCenter: parent.verticalCenter
        width: 96
        height: 54
        radius: 6
        opacity: root.completed && !root.hasFile ? 0.5 : 1
        source: root.compact ? "" : root.stillUrl
        Accessible.ignored: true
    }
    Column {
        visible: !root.compact
        anchors.left: still.right
        anchors.leftMargin: 14
        anchors.right: actions.left
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        spacing: 4

        Item {
            width: parent.width
            height: name.implicitHeight

            Label {
                id: name
                width: Math.min(Math.ceil(implicitWidth), parent.width - (chip.visible ? chip.width + 10 : 0))
                text: root.fullTitle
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
            StateChip {
                id: chip
                anchors.left: name.right
                anchors.leftMargin: 10
                anchors.verticalCenter: name.verticalCenter
                visible: root.forced && !root.completed
                text: "Forzada"
            }
        }
        Status { width: parent.width }
        ProgressBar {
            visible: root.barred
            width: Math.min(parent.width, 420)
            value: root.progress
            indeterminate: root.advances && root.progress === 0
            tone: root.advances ? Tokens.accent : Tokens.muted
            Accessible.name: root.status
        }
    }

    component Status: Label {
        text: root.status
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: root.failed || root.later && root.canRetry ? Tokens.danger : root.canRetryNow ? Tokens.warning : Tokens.muted
        font.pixelSize: Tokens.metaSize
        font.features: ({ "tnum": 1 })
        Accessible.ignored: true
        ToolTip.visible: statusOver.hovered && truncated
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: text

        HoverHandler { id: statusOver }
    }

    // The table: episode, how it goes and how far, in columns.
    Label {
        visible: root.compact
        anchors.verticalCenter: parent.verticalCenter
        width: 56
        text: "Ep. " + root.episode
        elide: Text.ElideRight
        font.weight: Font.DemiBold
        font.features: ({ "tnum": 1 })
        Accessible.ignored: true
        ToolTip.visible: numberOver.hovered && root.title !== ""
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: root.fullTitle

        HoverHandler { id: numberOver }
    }
    Status {
        visible: root.compact
        text: root.forced && !root.completed ? "Forzada · " + root.status : root.status
        x: 64
        width: (bar.visible ? bar.x - 16 : actions.x - 12) - x
        anchors.verticalCenter: parent.verticalCenter
    }
    ProgressBar {
        id: bar
        visible: root.compact && root.barred && width > 40 && x + width + 12 <= actions.x
        x: root.narrow ? 330 : 400
        width: root.barWidth
        anchors.verticalCenter: parent.verticalCenter
        value: root.progress
        indeterminate: root.advances && root.progress === 0
        tone: root.advances ? Tokens.accent : Tokens.muted
        Accessible.name: root.status
    }

    component Action: Button {
        anchors.verticalCenter: parent?.verticalCenter
        height: root.compact ? 32 : Tokens.quietHeight
        flat: true
        icon.width: 13
        icon.height: 13
        focusPolicy: root.reached ? Qt.StrongFocus : Qt.ClickFocus
        Accessible.name: text + ", " + root.label
    }
    component Tool: ToolButton {
        anchors.verticalCenter: parent?.verticalCenter
        height: root.compact ? 32 : Tokens.quietHeight
        display: AbstractButton.IconOnly
        icon.width: 14
        icon.height: 14
        focusPolicy: root.reached ? Qt.StrongFocus : Qt.ClickFocus
        Accessible.name: text + ", " + root.label
    }
    Row {
        id: actions
        anchors.right: parent.right
        anchors.rightMargin: -10
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        // As those of its series.
        opacity: root.selecting ? 0 : 1
        Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
        enabled: !root.selecting

        Loader {
            active: root.held && root.canForce && !root.completed
            visible: active
            anchors.verticalCenter: parent.verticalCenter
            sourceComponent: Action {
                text: "Forzar descarga"
                icon.source: Theme.source(Theme.icon.force)
                onClicked: root.downloads.forceTask(root.taskId)
            }
        }
        // What moves it on, one at a time: the keyboard stays on it as it changes.
        Action {
            id: act
            readonly property var way: ({
                play: ["Ver", Theme.icon.play, () => root.downloads.play(root.taskId)],
                retry: [root.canRetryNow ? "Reintentar ahora" : "Reintentar", Theme.icon.retry, root.retry],
                start: ["Descargar", Theme.icon.download, () => root.later.startEpisode(root.taskId)],
                resume: ["Reanudar", Theme.icon.play, () => root.downloads.resume(root.taskId)],
                pause: ["Pausar", Theme.icon.pause, () => root.downloads.pause(root.taskId)]
            })[root.mainAction] ?? ["", "", null]

            // As wide on pausing as on going on.
            readonly property real widest: root.canPause || root.canResume
                ? Math.max(letters.advanceWidth("Pausar"), letters.advanceWidth("Reanudar")) : 0

            visible: root.mainAction !== ""
            leftPadding: horizontalPadding + Math.max(0, Math.ceil(widest) - Math.ceil(letters.advanceWidth(text)))
            text: way[0]
            icon.source: Theme.source(way[1])
            onClicked: way[2]()

            FontMetrics { id: letters; font: act.font }
        }
        Tool {
            readonly property bool finds: root.completed && root.hasFile

            visible: finds || root.canCancel || root.canRemove
            text: finds ? "Mostrar en la carpeta" : root.later ? "Quitar de Más tarde"
                  : root.canRemove ? "Quitar de la lista" : "Cancelar la descarga"
            icon.source: Theme.source(finds ? Theme.icon.folder : Theme.icon.cancel)
            onClicked: {
                if (finds)
                    root.downloads.showFile(root.taskId)
                else if (root.canRemove)
                    root.downloads.forget(root.taskId)
                else
                    root.cancelRequested()
            }
        }
        Tool {
            id: more
            visible: !root.completed
            text: "Más opciones"
            icon.source: Theme.source(Theme.icon.more)
            onClicked: root.menuRequested(more)
        }
    }
}
