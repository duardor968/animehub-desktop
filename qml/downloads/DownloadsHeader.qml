pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The top of Descargas: the queue's own controls, always there and in one line, how the list is
// seen, and what the whole queue waits for.
Item {
    id: root
    objectName: "downloadsHeader"

    required property DownloadsView downloads
    required property AppSettings settings
    // Over the art of the series on top.
    property bool onArt: false
    // There is something to see one way or the other.
    property bool listed: true

    signal folderRequested()

    readonly property bool narrow: width < 900
    function openLimit() { limit.open() }
    // With nothing in line the queue has no button to press.
    function focusFirst(reason) { (queueButton.enabled ? queueButton : scheduleButton).forceActiveFocus(reason) }

    implicitHeight: notices.y + (notices.height > 0 ? notices.height : -22)

    // A page left closes what it had open.
    onVisibleChanged: {
        if (!visible) {
            schedule.close()
            limit.close()
        }
    }

    Label {
        id: title
        text: "Descargas"
        font.family: Tokens.display
        font.pixelSize: Tokens.titleSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
    }

    Row {
        id: strip
        y: title.height + 22
        height: Tokens.primaryHeight
        spacing: root.narrow ? 8 : 12

        Button {
            id: queueButton
            anchors.verticalCenter: parent.verticalCenter
            height: Tokens.primaryHeight
            highlighted: root.downloads.queueStarts
            onArt: root.onArt
            enabled: root.downloads.queueStarts || root.downloads.pendingTaskCount > 0
            text: root.downloads.queueActionText
            icon.source: Theme.source(root.downloads.queueAction === DownloadsView.Retry ? Theme.icon.retry
                                      : root.downloads.queueStarts ? Theme.icon.play : Theme.icon.pause)
            icon.width: 14
            icon.height: 14
            onClicked: root.downloads.toggleQueueRunning()
        }

        Row {
            anchors.verticalCenter: parent.verticalCenter
            leftPadding: root.narrow ? 4 : 8
            rightPadding: root.narrow ? 4 : 8
            spacing: 2

            Label {
                anchors.verticalCenter: parent.verticalCenter
                rightPadding: 6
                text: "Paralelas"
                Accessible.ignored: true
            }
            component Step: ToolButton {
                onArt: root.onArt
                display: AbstractButton.IconOnly
                icon.width: 12
                icon.height: 12
            }
            Step {
                text: "Reducir descargas paralelas"
                icon.source: Theme.source(Theme.icon.remove)
                enabled: root.settings.maxConcurrent > 1
                onClicked: root.settings.maxConcurrent -= 1
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                width: 26
                horizontalAlignment: Text.AlignHCenter
                text: root.settings.maxConcurrent
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
                Accessible.name: "Descargas paralelas: " + text
            }
            Step {
                text: "Aumentar descargas paralelas"
                icon.source: Theme.source(Theme.icon.add)
                enabled: root.settings.maxConcurrent < 6
                onClicked: root.settings.maxConcurrent += 1
            }
        }

        Button {
            id: scheduleButton
            objectName: "scheduleTriggerButton"
            anchors.verticalCenter: parent.verticalCenter
            onArt: root.onArt
            text: root.downloads.scheduleSummary
            checked: root.settings.scheduleMode !== 0
            icon.source: Theme.source(Theme.icon.clock)
            icon.width: 14
            icon.height: 14
            Accessible.name: checked ? "Horario de descargas: " + text : "Programar horario de descargas"
            onClicked: schedule.visible ? schedule.close() : schedule.open()

            SchedulePopup {
                id: schedule
                y: scheduleButton.height + 8
                settings: root.settings
            }
        }
        Button {
            id: limitButton
            objectName: "nativeLimitButton"
            anchors.verticalCenter: parent.verticalCenter
            onArt: root.onArt
            text: root.settings.nativeLimitEnabled ? "Límite: " + root.settings.speedLimitText : "Limitar velocidad"
            checked: root.settings.nativeLimitEnabled
            icon.source: Theme.source(Theme.icon.speed)
            icon.width: 14
            icon.height: 14
            Accessible.name: root.settings.nativeLimitEnabled ? "Límite de velocidad: " + root.settings.speedLimitText : text
            onClicked: limit.visible ? limit.close() : limit.open()

            LimitPopup {
                id: limit
                y: limitButton.height + 8
                settings: root.settings
            }
        }
        // Narrow, a line of the menu.
        Switch {
            visible: !root.narrow
            anchors.verticalCenter: parent.verticalCenter
            text: "Encolar e iniciar"
            ToolTip.visible: hovered || (activeFocus && Tokens.keyboardInUse)
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: "Lo que añades empieza solo cuando le toca"
            onToggled: root.settings.enqueueStartsQueue = checked

            Binding on checked { value: root.settings.enqueueStartsQueue }
        }
        ToolButton {
            id: stripMoreButton
            anchors.verticalCenter: parent.verticalCenter
            onArt: root.onArt
            display: AbstractButton.IconOnly
            text: "Más opciones"
            icon.source: Theme.source(Theme.icon.more)
            Accessible.name: "Más opciones de Descargas"
            onClicked: pageMenu.show(stripMoreButton, false)
        }
    }

    ViewSwitch {
        visible: root.listed
        anchors.right: parent.right
        anchors.verticalCenter: title.verticalCenter
        onArt: root.onArt
        options: [{ text: "Miniaturas", value: "cards" }, { text: "Compacta", value: "compact" }]
        value: root.settings.downloadEpisodesStyle
        onChosen: value => root.settings.downloadEpisodesStyle = value
    }

    Column {
        id: notices
        y: strip.y + strip.height + 22
        width: parent.width
        spacing: 8

        OfflineNotice {
            visible: root.downloads.offline
            width: parent.width
            onActed: root.downloads.retryOffline()
        }
        Notice {
            visible: root.downloads.scheduleBlocked && root.downloads.queueRunning
                     && root.downloads.pendingTaskCount > 0
            width: parent.width
            glyph: Theme.icon.clock
            text: root.downloads.scheduleWaitText
            action: "Cambiar horario"
            onActed: schedule.open()
        }
        Notice {
            visible: root.downloads.scheduleOverridden && !root.downloads.scheduleBlocked
                     && root.downloads.queueRunning
            width: parent.width
            glyph: Theme.icon.clock
            tone: Tokens.secondary
            text: "Horario omitido hasta su próximo cambio"
            action: "Volver al horario"
            onActed: root.downloads.clearScheduleOverride()
        }
    }

    ActionMenu {
        id: pageMenu

        entries: [startsEntry, queueEntry, resumeEntry, pauseEntry, retryEntry, folderEntry]

        MenuEntry {
            id: startsEntry
            wanted: root.narrow
            ticks: true
            on: root.settings.enqueueStartsQueue
            text: "Encolar e iniciar"
            onTriggered: root.settings.enqueueStartsQueue = !root.settings.enqueueStartsQueue
        }
        // What the button does not do now.
        MenuEntry {
            id: queueEntry
            wanted: root.downloads.queueAction === DownloadsView.Retry && !root.downloads.queueRunning
            text: "Reanudar cola"
            onTriggered: root.downloads.resumeAll()
        }
        MenuEntry {
            id: resumeEntry
            wanted: root.downloads.queueAction === DownloadsView.Pause && root.downloads.canResumeAll
                    && !root.downloads.canPauseAll
            text: "Reanudar todo"
            onTriggered: root.downloads.resumeAll()
        }
        MenuEntry {
            id: pauseEntry
            wanted: root.downloads.queueRunning && root.downloads.queueStarts
            text: "Pausar cola"
            onTriggered: root.downloads.pauseQueue()
        }
        MenuEntry {
            id: retryEntry
            wanted: root.downloads.canRetryFailed && root.downloads.queueAction !== DownloadsView.Retry
            text: "Reintentar fallidos"
            onTriggered: root.downloads.retryAllFailed()
        }
        MenuEntry {
            id: folderEntry
            text: "Abrir la carpeta de descargas"
            onTriggered: root.folderRequested()
        }
    }
}
