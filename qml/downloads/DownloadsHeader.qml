pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The top of Descargas: the queue's own controls, always there and in one line, and what the whole
// queue waits for.
Item {
    id: root
    objectName: "downloadsHeader"

    required property DownloadsView downloads
    required property AppSettings settings

    signal folderRequested()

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

    // Where it does not fit, the speed limit and the hours stay as their icons, the one that is on last.
    Bar {
        id: strip
        y: title.height + 22
        available: root.width
        yields: limitButton.checked && !scheduleButton.checked ? [scheduleButton, limitButton]
                                                               : [limitButton, scheduleButton]

        Button {
            id: queueButton
            // As wide to pause as to go on, for what goes beside it to stay in its place.
            readonly property real widest: Math.max(...["Pausar cola", "Reanudar cola", "Reanudar todo"].map(
                                                        text => Math.ceil(letters.advanceWidth(text))))
            width: implicitWidth - strip.lacking
            margin: 22 + Math.max(0, widest - Math.ceil(letters.advanceWidth(text))) / 2
            FontMetrics { id: letters; font: queueButton.font }
            highlighted: root.downloads.queueStarts
            enabled: root.downloads.queueStarts || root.downloads.pendingTaskCount > 0
            text: root.downloads.queueActionText
            icon.source: Theme.source(root.downloads.queueAction === DownloadsView.Retry ? Theme.icon.retry
                                      : root.downloads.queueStarts ? Theme.icon.play : Theme.icon.pause)
            icon.width: 14
            icon.height: 14
            onClicked: root.downloads.toggleQueueRunning()
        }
        Bar {
            component Step: ToolButton {
                display: AbstractButton.IconOnly
                icon.width: 12
                icon.height: 12
            }
            Label {
                height: parent.height
                leftPadding: 18
                rightPadding: 8
                verticalAlignment: Text.AlignVCenter
                text: "Paralelas"
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
            Step {
                text: "Reducir descargas paralelas"
                icon.source: Theme.source(Theme.icon.remove)
                enabled: root.settings.maxConcurrent > 1
                onClicked: root.settings.maxConcurrent -= 1
            }
            Label {
                width: 26
                height: parent.height
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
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
                downloads: root.downloads
            }
        }
        Button {
            id: limitButton
            objectName: "nativeLimitButton"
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
        ToolButton {
            id: stripMoreButton
            display: AbstractButton.IconOnly
            text: "Más opciones"
            icon.source: Theme.source(Theme.icon.more)
            Accessible.name: "Más opciones de Descargas"
            onClicked: pageMenu.show(stripMoreButton, false)
        }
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

        entries: [queueEntry, resumeEntry, pauseEntry, retryEntry, folderEntry]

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
