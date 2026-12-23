import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import QtQuick.Layouts
import AnimeHub

// Unified Downloads header: always-visible 46 px Queue Control Strip (global Start/Pause, inline
// concurrency 1..6, Schedule popover, "Encolar e iniciar" switch, Speed limit trigger, folder menu),
// contextual state banner when paused/scheduled/overridden, and the free-scrolling Steam-style Hero.
Rectangle {
    id: root
    objectName: "downloadsHeader"

    required property DownloadsView downloads
    required property AppSettings settings
    property bool expanded: false

    signal toggled(string slug)
    signal animeRequested(string slug)
    // The hero series' menu, which also holds the page's own "Abrir la carpeta de descargas" entry.
    signal menuRequested(var row, Item anchor)
    signal folderRequested()

    readonly property int mode: downloads.headerMode
    readonly property bool idle: mode === DownloadsView.Idle
    readonly property bool busy: mode === DownloadsView.Active && downloads.headerProgress === 0
    readonly property bool wide: width >= 1280
    readonly property bool narrow: width < 940
    readonly property bool hasBackdrop: !idle && downloads.headerBackdrop !== ""
                                        && backdropImage.status !== Image.Error
    readonly property bool queuePaused: !downloads.queueRunning
    readonly property bool showStateBanner: !downloads.queueRunning
                                            || downloads.scheduleBlocked
                                            || downloads.scheduleOverridden
    readonly property bool bannerIsOverride: downloads.queueRunning
                                             && !downloads.scheduleBlocked
                                             && downloads.scheduleOverridden
    readonly property string limitButtonText: settings.nativeLimitEnabled
                                              ? "Límite: " + settings.speedLimitText
                                              : "Limitar velocidad"
    // How many are under way is beside the graph ("En curso: 2/2").
    readonly property string heroSubtitle: downloads.headerActiveSummary !== ""
                                           ? downloads.headerActiveSummary
                                           : downloads.headerEpisode
    readonly property color summaryColor: mode === DownloadsView.Failed ? Theme.danger
                                          : (mode === DownloadsView.Paused
                                             || (mode === DownloadsView.Waiting
                                                 && downloads.scheduleBlocked)) ? Theme.warning
                                          : Theme.muted
    readonly property string bannerMessage: {
        const forced = downloads.forcedActiveCount
        const forcedNote = forced === 1 ? " Sigue activa 1 forzada."
                           : forced > 1 ? (" Siguen activas " + forced + " forzadas.") : ""
        if (!downloads.queueRunning)
            return "Cola en pausa. Las descargas normales no se iniciarán hasta reanudar." + forcedNote
        if (downloads.scheduleBlocked) {
            const waitText = downloads.scheduleWaitText !== ""
                             ? downloads.scheduleWaitText : "Esperando horario"
            return waitText + "." + forcedNote
        }
        if (downloads.scheduleOverridden)
            return "Horario omitido temporalmente hasta el próximo cambio programado."
        return ""
    }

    function pad2(n) {
        return String(n).padStart(2, "0")
    }

    onVisibleChanged: {
        if (!visible) {
            if (limitEditor.opened)
                limitEditor.closeSilently()
            if (scheduleEditor.opened)
                scheduleEditor.closeSilently()
        }
    }
    onHeightChanged: {
        if (limitEditor.opened)
            limitEditor.reposition()
        if (scheduleEditor.opened)
            scheduleEditor.reposition()
    }

    implicitHeight: headerColumn.implicitHeight
    color: Theme.canvas

    // Subtle pill trigger for the speed limit popover in the unified Queue Control Strip.
    component LimitTrigger: AbstractButton {
        id: control

        readonly property bool active: root.settings.nativeLimitEnabled
        readonly property color ink: active ? Theme.limitLine
                                            : hovered ? Theme.ink
                                            : Theme.muted

        text: root.limitButtonText
        implicitHeight: 28
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        topPadding: 4
        bottomPadding: 4
        leftPadding: root.narrow ? 6 : 8
        rightPadding: root.narrow ? 5 : 7
        Accessible.role: Accessible.Button
        Accessible.name: active ? "Límite de velocidad: " + root.settings.speedLimitText
                                : "Limitar velocidad de descarga"
        Accessible.description: "Abrir control de límite de velocidad"
        Accessible.onPressAction: control.click()
        Keys.onReturnPressed: event => {
            event.accepted = true
            control.click()
        }
        Keys.onEnterPressed: event => {
            event.accepted = true
            control.click()
        }
        ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && !limitEditor.opened
        ToolTip.delay: Theme.tooltipDelay
        ToolTip.timeout: Theme.tooltipTimeout
        ToolTip.text: active ? "Cambiar o quitar el límite de velocidad"
                             : "Limitar velocidad de descarga"

        background: Rectangle {
            radius: Theme.radius
            color: control.active
                   ? Qt.rgba(Theme.limitLine.r, Theme.limitLine.g, Theme.limitLine.b,
                             control.down ? 0.24 : control.hovered ? 0.18 : 0.12)
                   : control.down ? Theme.raised
                   : control.hovered ? Theme.hover
                   : "transparent"
            border.width: control.active ? 1 : 0
            border.color: Qt.rgba(Theme.limitLine.r, Theme.limitLine.g, Theme.limitLine.b,
                                  control.hovered || control.down ? 0.38 : 0.22)

            FocusFrame {
                visible: control.activeFocus && InputModality.keyboard
                radiusInside: Theme.radius
            }
        }

        contentItem: RowLayout {
            spacing: root.narrow ? 4 : 5

            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: control.text
                color: control.ink
                font.pixelSize: Theme.caption
                font.weight: control.active ? Font.DemiBold : Font.Medium
                textFormat: Text.PlainText
                elide: Text.ElideRight
                Accessible.ignored: true
            }
            Glyph {
                glyph: limitEditor.opened && limitEditor.anchorButton === control
                       ? Theme.icon.chevronUp : Theme.icon.chevronDown
                size: 10
                color: control.ink
            }
        }
    }

    Connections {
        target: root.settings
        function onEnqueueStartsQueueChanged() {
            if (enqueueStartSwitch.checked !== root.settings.enqueueStartsQueue)
                enqueueStartSwitch.checked = root.settings.enqueueStartsQueue
        }
    }

    ColumnLayout {
        id: headerColumn
        width: root.width
        spacing: 0

        // Unified 46 px Queue Control Strip: identical position across Active, Idle, Paused & Scheduled.
        Rectangle {
            id: queueStrip
            Layout.fillWidth: true
            Layout.preferredHeight: 46
            color: Theme.pane

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: root.narrow ? 16 : 32
                anchors.rightMargin: root.narrow ? 16 : 32
                spacing: root.narrow ? 8 : 10

                AccentButton {
                    id: queueToggleButton
                    objectName: "queueToggleButton"
                    Layout.alignment: Qt.AlignVCenter
                    implicitHeight: 28
                    fontPixelSize: Theme.caption
                    iconSize: 11
                    leftPadding: 10
                    rightPadding: 10
                    emphasized: root.queuePaused
                    glyphCode: root.queuePaused ? Theme.icon.play : Theme.icon.pause
                    text: root.queuePaused ? "Reanudar cola" : "Pausar cola"
                    Accessible.name: root.queuePaused ? "Reanudar cola de descargas"
                                                      : "Pausar cola de descargas"
                    ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                    ToolTip.delay: Theme.tooltipDelay
                    ToolTip.timeout: Theme.tooltipTimeout
                    ToolTip.text: root.queuePaused
                                  ? "Reanudar la cola de descargas"
                                  : "Pausar el inicio de descargas normales"
                    onClicked: {
                        if (root.downloads.queueRunning && root.downloads.scheduleBlocked)
                            root.downloads.pauseQueue()
                        else
                            root.downloads.toggleQueueRunning()
                    }
                }

                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 18
                    Layout.alignment: Qt.AlignVCenter
                    color: Theme.stroke
                }

                // Inline concurrency stepper (1..6), bidirectionally synced with SettingsDialog.
                RowLayout {
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 6

                    Label {
                        text: "Paralelas"
                        color: Theme.muted
                        font.pixelSize: Theme.caption
                        textFormat: Text.PlainText
                    }

                    Rectangle {
                        Layout.preferredWidth: 78
                        Layout.preferredHeight: 28
                        radius: Theme.radiusSm
                        color: Theme.canvas
                        border.width: 1
                        border.color: Theme.stroke

                        Row {
                            anchors.fill: parent

                            AbstractButton {
                                id: concDecButton
                                objectName: "concurrencyDecreaseButton"
                                width: 26
                                height: 28
                                enabled: root.settings.maxConcurrent > 1
                                hoverEnabled: true
                                focusPolicy: Qt.StrongFocus
                                padding: 0
                                Accessible.role: Accessible.Button
                                Accessible.name: "Reducir descargas paralelas"
                                Accessible.onPressAction: if (concDecButton.enabled) concDecButton.click()
                                Keys.onReturnPressed: event => {
                                    event.accepted = true
                                    if (concDecButton.enabled)
                                        concDecButton.click()
                                }
                                Keys.onEnterPressed: event => {
                                    event.accepted = true
                                    if (concDecButton.enabled)
                                        concDecButton.click()
                                }
                                ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                                ToolTip.delay: Theme.tooltipDelay
                                ToolTip.timeout: Theme.tooltipTimeout
                                ToolTip.text: "Reducir descargas paralelas"
                                onClicked: root.settings.maxConcurrent = root.settings.maxConcurrent - 1

                                background: Rectangle {
                                    anchors.fill: parent
                                    anchors.margins: 1
                                    radius: Theme.radiusSm - 1
                                    color: !concDecButton.enabled ? "transparent"
                                           : concDecButton.down ? Theme.raised
                                           : concDecButton.hovered ? Theme.hover : "transparent"

                                    FocusFrame {
                                        visible: concDecButton.activeFocus && InputModality.keyboard
                                        radiusInside: Theme.radiusSm
                                    }
                                }

                                contentItem: Item {
                                    Glyph {
                                        anchors.centerIn: parent
                                        glyph: Theme.icon.remove
                                        size: 10
                                        color: concDecButton.enabled ? Theme.ink : Theme.faint
                                    }
                                }
                            }

                            Rectangle {
                                width: 1
                                height: 26
                                anchors.verticalCenter: parent.verticalCenter
                                color: Theme.stroke
                            }

                            Label {
                                id: concValLabel
                                objectName: "concurrencyValueLabel"
                                width: 24
                                height: 28
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                text: String(root.settings.maxConcurrent)
                                color: Theme.ink
                                font.pixelSize: Theme.caption
                                font.weight: Font.DemiBold
                                font.features: ({ "tnum": 1 })
                                textFormat: Text.PlainText
                                Accessible.name: "Descargas paralelas: " + root.settings.maxConcurrent
                            }

                            Rectangle {
                                width: 1
                                height: 26
                                anchors.verticalCenter: parent.verticalCenter
                                color: Theme.stroke
                            }

                            AbstractButton {
                                id: concIncButton
                                objectName: "concurrencyIncreaseButton"
                                width: 26
                                height: 28
                                enabled: root.settings.maxConcurrent < 6
                                hoverEnabled: true
                                focusPolicy: Qt.StrongFocus
                                padding: 0
                                Accessible.role: Accessible.Button
                                Accessible.name: "Aumentar descargas paralelas"
                                Accessible.onPressAction: if (concIncButton.enabled) concIncButton.click()
                                Keys.onReturnPressed: event => {
                                    event.accepted = true
                                    if (concIncButton.enabled)
                                        concIncButton.click()
                                }
                                Keys.onEnterPressed: event => {
                                    event.accepted = true
                                    if (concIncButton.enabled)
                                        concIncButton.click()
                                }
                                ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                                ToolTip.delay: Theme.tooltipDelay
                                ToolTip.timeout: Theme.tooltipTimeout
                                ToolTip.text: "Aumentar descargas paralelas"
                                onClicked: root.settings.maxConcurrent = root.settings.maxConcurrent + 1

                                background: Rectangle {
                                    anchors.fill: parent
                                    anchors.margins: 1
                                    radius: Theme.radiusSm - 1
                                    color: !concIncButton.enabled ? "transparent"
                                           : concIncButton.down ? Theme.raised
                                           : concIncButton.hovered ? Theme.hover : "transparent"

                                    FocusFrame {
                                        visible: concIncButton.activeFocus && InputModality.keyboard
                                        radiusInside: Theme.radiusSm
                                    }
                                }

                                contentItem: Item {
                                    Glyph {
                                        anchors.centerIn: parent
                                        glyph: Theme.icon.add
                                        size: 10
                                        color: concIncButton.enabled ? Theme.ink : Theme.faint
                                    }
                                }
                            }
                        }
                    }
                }

                // Schedule trigger pill opening the anchored Schedule popover.
                AbstractButton {
                    id: scheduleTrigger
                    objectName: "scheduleTriggerButton"

                    readonly property bool waiting: root.downloads.scheduleBlocked
                    readonly property bool configured: root.settings.scheduleMode !== 0
                    readonly property color ink: waiting ? Theme.warning
                                                         : configured ? Theme.accentText
                                                         : hovered ? Theme.ink : Theme.muted

                    Layout.alignment: Qt.AlignVCenter
                    implicitHeight: 28
                    hoverEnabled: true
                    focusPolicy: Qt.StrongFocus
                    topPadding: 4
                    bottomPadding: 4
                    leftPadding: root.narrow ? 6 : 8
                    rightPadding: root.narrow ? 5 : 7
                    text: root.downloads.scheduleSummary
                    Accessible.role: Accessible.Button
                    Accessible.name: "Horario de descargas: " + root.downloads.scheduleSummary
                    Accessible.description: "Configurar horario de descargas"
                    Accessible.onPressAction: scheduleTrigger.click()
                    Keys.onReturnPressed: event => {
                        event.accepted = true
                        scheduleTrigger.click()
                    }
                    Keys.onEnterPressed: event => {
                        event.accepted = true
                        scheduleTrigger.click()
                    }
                    ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard))
                                     && !scheduleEditor.opened
                    ToolTip.delay: Theme.tooltipDelay
                    ToolTip.timeout: Theme.tooltipTimeout
                    ToolTip.text: waiting && root.downloads.scheduleWaitText !== ""
                                  ? root.downloads.scheduleWaitText
                                  : "Programar horario de descargas"
                    onClicked: scheduleEditor.toggleFor(scheduleTrigger)

                    background: Rectangle {
                        radius: Theme.radius
                        color: scheduleTrigger.waiting
                               ? Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b,
                                         scheduleTrigger.down ? 0.24 : scheduleTrigger.hovered ? 0.18 : 0.12)
                               : scheduleTrigger.configured
                                 ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b,
                                           scheduleTrigger.down ? 0.24 : scheduleTrigger.hovered ? 0.18 : 0.13)
                                 : scheduleTrigger.down ? Theme.raised
                                 : scheduleTrigger.hovered ? Theme.hover : "transparent"
                        border.width: scheduleTrigger.waiting || scheduleTrigger.configured ? 1 : 0
                        border.color: scheduleTrigger.waiting
                                      ? Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b,
                                                scheduleTrigger.hovered ? 0.48 : 0.32)
                                      : Qt.rgba(Theme.accentText.r, Theme.accentText.g, Theme.accentText.b,
                                                scheduleTrigger.hovered ? 0.45 : 0.30)

                        FocusFrame {
                            visible: scheduleTrigger.activeFocus && InputModality.keyboard
                            radiusInside: Theme.radius
                        }
                    }

                    contentItem: RowLayout {
                        spacing: 5

                        Glyph {
                            glyph: Theme.icon.clock
                            size: 12
                            color: scheduleTrigger.ink
                        }

                        Label {
                            text: scheduleTrigger.text
                            color: scheduleTrigger.ink
                            font.pixelSize: Theme.caption
                            font.weight: scheduleTrigger.waiting || scheduleTrigger.configured
                                         ? Font.DemiBold : Font.Medium
                            font.features: ({ "tnum": 1 })
                            textFormat: Text.PlainText
                            Accessible.ignored: true
                        }

                        Glyph {
                            glyph: scheduleEditor.opened ? Theme.icon.chevronUp
                                                         : Theme.icon.chevronDown
                            size: 10
                            color: scheduleTrigger.ink
                        }
                    }
                }

                Item { Layout.fillWidth: true }

                // JD2-style "Encolar e iniciar" toggle (ON by default; synced via Connections).
                Switch {
                    id: enqueueStartSwitch
                    objectName: "enqueueStartsQueueSwitch"
                    Layout.alignment: Qt.AlignVCenter
                    text: "Encolar e iniciar"
                    font.pixelSize: Theme.caption
                    spacing: 6
                    leftPadding: 0
                    rightPadding: 0
                    topPadding: 0
                    bottomPadding: 0
                    palette.text: hovered || checked ? Theme.ink : Theme.muted
                    Accessible.name: "Encolar e iniciar descargas"
                    ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                    ToolTip.delay: Theme.tooltipDelay
                    ToolTip.timeout: Theme.tooltipTimeout
                    ToolTip.text: "Al añadir episodios, iniciar automáticamente si la cola está activa y dentro del horario"
                    Component.onCompleted: checked = root.settings.enqueueStartsQueue
                    onToggled: root.settings.enqueueStartsQueue = checked
                }

                LimitTrigger {
                    id: stripLimitButton
                    objectName: "nativeLimitButton"
                    Layout.alignment: Qt.AlignVCenter
                    Layout.maximumWidth: root.narrow ? 136 : 176
                    onClicked: limitEditor.toggleFor(stripLimitButton)
                }

                ToolButton {
                    id: stripMoreButton
                    Layout.alignment: Qt.AlignVCenter
                    icon.source: Theme.source(Theme.icon.more)
                    display: AbstractButton.IconOnly
                    text: "Más opciones de Descargas"
                    ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                    ToolTip.delay: Theme.tooltipDelay
                    ToolTip.timeout: Theme.tooltipTimeout
                    ToolTip.text: "Más opciones"
                    Accessible.name: text
                    Accessible.onPressAction: stripMoreButton.click()
                    Keys.onReturnPressed: event => {
                        event.accepted = true
                        stripMoreButton.click()
                    }
                    Keys.onEnterPressed: event => {
                        event.accepted = true
                        stripMoreButton.click()
                    }
                    onClicked: pageMenu.show(stripMoreButton, true)
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.stroke
            }
        }

        // Contextual single-line banner ONLY when globally paused, waiting for schedule, or overridden.
        Item {
            Layout.fillWidth: true
            visible: root.showStateBanner
            Layout.preferredHeight: visible ? stateBanner.implicitHeight + (root.idle ? 20 : 12) : 0

            Rectangle {
                id: stateBanner
                objectName: "queueStateBanner"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: root.narrow ? 16 : 32
                anchors.rightMargin: root.narrow ? 16 : 32
                anchors.topMargin: 10
                implicitHeight: bannerRow.implicitHeight + 14
                height: implicitHeight
                radius: Theme.radius
                color: root.bannerIsOverride
                       ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                       : Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b, 0.10)
                border.width: 1
                border.color: root.bannerIsOverride
                              ? Qt.rgba(Theme.accentText.r, Theme.accentText.g, Theme.accentText.b, 0.30)
                              : Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b, 0.28)

                RowLayout {
                    id: bannerRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 10
                    anchors.topMargin: 7
                    anchors.bottomMargin: 7
                    spacing: 10

                    Glyph {
                        Layout.alignment: Qt.AlignVCenter
                        glyph: !root.downloads.queueRunning ? Theme.icon.pause : Theme.icon.clock
                        size: 13
                        color: root.bannerIsOverride ? Theme.accentText : Theme.warning
                    }

                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.alignment: Qt.AlignVCenter
                        text: root.bannerMessage
                        color: Theme.ink
                        font.pixelSize: Theme.caption
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        HoverHandler { id: bannerHover }
                        ToolTip.visible: bannerHover.hovered && truncated
                        ToolTip.delay: Theme.tooltipDelay
                        ToolTip.timeout: Theme.tooltipTimeout
                        ToolTip.text: text
                    }

                    Button {
                        id: bannerChangeScheduleButton
                        Layout.alignment: Qt.AlignVCenter
                        visible: root.downloads.queueRunning && root.downloads.scheduleBlocked
                        text: "Cambiar horario"
                        font.pixelSize: Theme.caption
                        topPadding: 3
                        bottomPadding: 3
                        leftPadding: 10
                        rightPadding: 10
                        Accessible.name: "Cambiar horario de descargas"
                        Accessible.onPressAction: bannerChangeScheduleButton.click()
                        Keys.onReturnPressed: event => {
                            event.accepted = true
                            bannerChangeScheduleButton.click()
                        }
                        Keys.onEnterPressed: event => {
                            event.accepted = true
                            bannerChangeScheduleButton.click()
                        }
                        onClicked: scheduleEditor.toggleFor(scheduleTrigger)
                    }

                    AccentButton {
                        id: bannerStartNowButton
                        Layout.alignment: Qt.AlignVCenter
                        visible: root.downloads.queueRunning && root.downloads.scheduleBlocked
                        implicitHeight: 26
                        fontPixelSize: Theme.caption
                        leftPadding: 10
                        rightPadding: 10
                        text: "Iniciar ahora"
                        Accessible.name: "Iniciar descargas omitiendo el horario temporalmente"
                        onClicked: root.downloads.toggleQueueRunning()
                    }

                    Button {
                        id: bannerReturnScheduleButton
                        Layout.alignment: Qt.AlignVCenter
                        visible: root.bannerIsOverride
                        text: "Volver al horario"
                        font.pixelSize: Theme.caption
                        topPadding: 3
                        bottomPadding: 3
                        leftPadding: 10
                        rightPadding: 10
                        Accessible.name: "Volver al horario programado"
                        Accessible.onPressAction: bannerReturnScheduleButton.click()
                        Keys.onReturnPressed: event => {
                            event.accepted = true
                            bannerReturnScheduleButton.click()
                        }
                        Keys.onEnterPressed: event => {
                            event.accepted = true
                            bannerReturnScheduleButton.click()
                        }
                        onClicked: root.downloads.clearScheduleOverride()
                    }
                }
            }
        }

        // Active / Paused / Waiting / Failed Hero: compact ~158-168 px horizontal composition.
        Rectangle {
            id: heroSection
            Layout.fillWidth: true
            visible: !root.idle
            Layout.preferredHeight: visible ? Math.max(158, heroRow.implicitHeight + 36) : 0
            color: Theme.canvas
            clip: true

            // Layer 0: smooth dominant-color ambient glow into Theme.canvas.
            AmbientBackdrop {
                anchors.fill: parent
                visible: !root.idle
                backdropUrl: ""
                posterUrl: root.idle ? "" : root.downloads.headerPoster
                surfaceColor: Theme.canvas
                leftScrim: false
            }

            // Layer 1A: Real anime backdrop when available.
            Image {
                id: backdropImage
                anchors.fill: parent
                visible: !root.idle && root.downloads.headerBackdrop !== ""
                source: visible ? root.downloads.headerBackdrop : ""
                fillMode: Image.PreserveAspectCrop
                verticalAlignment: Image.AlignVCenter
                asynchronous: true
                cache: true
                sourceSize.width: Math.min(1920, Math.max(640, Math.ceil(width * Screen.devicePixelRatio)))
                opacity: status === Image.Ready ? 0.56 : 0
                Behavior on opacity { NumberAnimation { duration: 220 } }
            }

            // Layer 1B: GPU MultiEffect blur of the poster when the anime has no dedicated backdrop.
            Image {
                id: posterBlurSource
                anchors.fill: parent
                visible: false
                source: !root.idle && !root.hasBackdrop ? root.downloads.headerPoster : ""
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: true
                sourceSize.width: 240
                sourceSize.height: 340
            }

            MultiEffect {
                id: posterBlurEffect
                anchors.fill: parent
                visible: !root.idle && !root.hasBackdrop && posterBlurSource.status === Image.Ready
                source: posterBlurSource
                blurEnabled: true
                blur: 1.0
                blurMax: 64
                saturation: 0.15
                autoPaddingEnabled: false
                opacity: visible ? 0.34 : 0
                Behavior on opacity { NumberAnimation { duration: 220 } }
            }

            // Layer 2: Clean dark readability gradients dissolving smoothly into Theme.canvas.
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Qt.rgba(Theme.canvas.r, Theme.canvas.g, Theme.canvas.b, 0.28) }
                    GradientStop { position: 0.62; color: Qt.rgba(Theme.canvas.r, Theme.canvas.g, Theme.canvas.b, 0.68) }
                    GradientStop { position: 1.0; color: Theme.canvas }
                }
            }

            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: Qt.rgba(Theme.canvas.r, Theme.canvas.g, Theme.canvas.b, 0.72) }
                    GradientStop { position: 0.52; color: Qt.rgba(Theme.canvas.r, Theme.canvas.g, Theme.canvas.b, 0.36) }
                    GradientStop { position: 1.0; color: Qt.rgba(Theme.canvas.r, Theme.canvas.g, Theme.canvas.b, 0.48) }
                }
            }

            RowLayout {
                id: heroRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: root.narrow ? 16 : 32
                anchors.rightMargin: root.narrow ? 16 : 32
                spacing: 18

                Poster {
                    id: poster
                    Layout.preferredWidth: 76
                    Layout.preferredHeight: 108
                    Layout.alignment: Qt.AlignVCenter
                    visible: root.downloads.headerPoster.toString() !== ""
                    source: root.downloads.headerPoster
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, 0.14)
                    Accessible.ignored: true

                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    TapHandler { onTapped: root.animeRequested(root.downloads.headerSlug) }
                }

                ColumnLayout {
                    id: subject
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 5

                    // Clean interactive title: NO gray hover rectangle box; click opens the anime.
                    AbstractButton {
                        id: titleButton
                        Layout.minimumWidth: 0
                        Layout.maximumWidth: subject.width
                        padding: 0
                        hoverEnabled: true
                        focusPolicy: Qt.StrongFocus
                        Accessible.role: Accessible.Heading
                        Accessible.name: root.downloads.headerTitle
                        Accessible.description: "Abrir ficha del anime"
                        Accessible.onPressAction: titleButton.click()
                        Keys.onReturnPressed: event => {
                            event.accepted = true
                            titleButton.click()
                        }
                        Keys.onEnterPressed: event => {
                            event.accepted = true
                            titleButton.click()
                        }
                        ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard))
                                         && titleLabel.truncated
                        ToolTip.delay: Theme.tooltipDelay
                        ToolTip.timeout: Theme.tooltipTimeout
                        ToolTip.text: root.downloads.headerTitle
                        onClicked: root.animeRequested(root.downloads.headerSlug)

                        HoverHandler { cursorShape: Qt.PointingHandCursor }

                        background: Item {
                            FocusFrame {
                                visible: titleButton.activeFocus && InputModality.keyboard
                                radiusInside: 2
                            }
                        }

                        contentItem: Label {
                            id: titleLabel
                            text: root.downloads.headerTitle
                            color: titleButton.hovered ? Theme.accentInk : Theme.ink
                            font.pixelSize: root.narrow ? Theme.subtitle : Theme.heading
                            font.weight: Font.DemiBold
                            font.underline: titleButton.hovered
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            Accessible.ignored: true
                        }
                    }

                    // Live summary.
                    Label {
                        Layout.fillWidth: true
                        text: root.heroSubtitle
                        color: root.summaryColor
                        font.pixelSize: Theme.small
                        font.features: ({ "tnum": 1 })
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        ToolTip.visible: summaryHover.hovered && truncated
                        ToolTip.delay: Theme.tooltipDelay
                        ToolTip.timeout: Theme.tooltipTimeout
                        ToolTip.text: text
                        HoverHandler { id: summaryHover }
                    }

                    // JDownloader destination line and partial failure retry action (0 px when absent).
                    Repeater {
                        model: root.idle ? null : root.downloads.current

                        ColumnLayout {
                            id: currentMeta

                            required property string slug
                            required property string engineLine
                            required property bool canRetry
                            required property int failed
                            required property string failedText

                            Layout.fillWidth: true
                            visible: engineLine !== "" || (failed > 0 && (canRetry || root.mode !== DownloadsView.Failed))
                            spacing: 4

                            Label {
                                Layout.fillWidth: true
                                visible: currentMeta.engineLine !== ""
                                text: currentMeta.engineLine
                                color: Theme.muted
                                font.pixelSize: Theme.caption
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                ToolTip.visible: engineHover.hovered && truncated
                                ToolTip.delay: Theme.tooltipDelay
                                ToolTip.timeout: Theme.tooltipTimeout
                                ToolTip.text: text
                                HoverHandler { id: engineHover }
                            }

                            RowLayout {
                                visible: currentMeta.failed > 0 && (currentMeta.canRetry || root.mode !== DownloadsView.Failed)
                                spacing: 8

                                Label {
                                    visible: root.mode !== DownloadsView.Failed
                                    text: currentMeta.failedText
                                    color: Theme.danger
                                    font.pixelSize: Theme.caption
                                    textFormat: Text.PlainText
                                }

                                Button {
                                    id: heroRetryFailedButton
                                    visible: currentMeta.canRetry
                                    text: currentMeta.failed === 1 ? "Reintentar" : "Reintentar fallidos"
                                    topPadding: 4
                                    bottomPadding: 4
                                    Accessible.name: (currentMeta.failed === 1
                                                      ? "Reintentar episodio fallido de "
                                                      : "Reintentar episodios fallidos de ")
                                                     + root.downloads.headerTitle
                                    Accessible.onPressAction: heroRetryFailedButton.click()
                                    Keys.onReturnPressed: event => {
                                        event.accepted = true
                                        heroRetryFailedButton.click()
                                    }
                                    Keys.onEnterPressed: event => {
                                        event.accepted = true
                                        heroRetryFailedButton.click()
                                    }
                                    onClicked: root.downloads.retryFailed(currentMeta.slug)
                                }
                            }
                        }
                    }

                    // MEGA quota wait notice + immediate retry button (0 px when absent).
                    RowLayout {
                        Layout.fillWidth: true
                        visible: root.downloads.headerNotice !== ""
                        spacing: 4

                        Label {
                            Layout.fillWidth: true
                            Layout.maximumWidth: Math.ceil(implicitWidth)
                            text: root.downloads.headerNotice
                            color: Theme.warning
                            font.pixelSize: Theme.caption
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            ToolTip.visible: noticeHover.hovered && truncated
                            ToolTip.delay: Theme.tooltipDelay
                            ToolTip.timeout: Theme.tooltipTimeout
                            ToolTip.text: text
                            HoverHandler { id: noticeHover }
                        }

                        Button {
                            id: retryNow
                            flat: true
                            text: "Reintentar ahora"
                            topPadding: 3
                            bottomPadding: 3
                            Accessible.name: "Reintentar ahora las descargas en espera"
                            Accessible.onPressAction: retryNow.click()
                            Keys.onReturnPressed: event => {
                                event.accepted = true
                                retryNow.click()
                            }
                            Keys.onEnterPressed: event => {
                                event.accepted = true
                                retryNow.click()
                            }
                            onClicked: root.downloads.retryMegaQuota()
                        }

                        Item { Layout.fillWidth: true }
                    }

                    TransferBar {
                        Layout.fillWidth: true
                        Layout.maximumWidth: 480
                        Layout.topMargin: 4
                        visible: root.mode !== DownloadsView.Failed || root.downloads.headerProgress > 0
                        value: root.downloads.headerProgress
                        busy: root.busy
                        tone: root.mode === DownloadsView.Failed ? Theme.danger
                              : (root.mode === DownloadsView.Paused
                                 || (root.mode === DownloadsView.Waiting
                                     && root.downloads.scheduleBlocked)) ? Theme.warning
                              : Theme.accent
                        Accessible.name: root.heroSubtitle
                    }

                    // Hero actions: neutral Fluent expand/collapse toggle + series menu.
                    RowLayout {
                        Layout.topMargin: 4
                        spacing: 8

                        Button {
                            id: heroExpandButton
                            objectName: "heroEpisodesToggle"
                            visible: root.downloads.headerTaskCount > 0
                            highlighted: false
                            text: root.expanded
                                  ? "Ocultar episodios"
                                  : ("Episodios (" + root.downloads.headerTaskCount + ")")
                            topPadding: 5
                            bottomPadding: 5
                            leftPadding: 12
                            rightPadding: 10
                            Accessible.name: (root.expanded ? "Ocultar episodios de " : "Ver episodios de ")
                                             + root.downloads.headerTitle + " ("
                                             + root.downloads.headerTaskCount + ")"
                            Accessible.checkable: true
                            Accessible.checked: root.expanded
                            Accessible.onPressAction: heroExpandButton.click()
                            Keys.onReturnPressed: event => {
                                event.accepted = true
                                heroExpandButton.click()
                            }
                            Keys.onEnterPressed: event => {
                                event.accepted = true
                                heroExpandButton.click()
                            }
                            onClicked: root.toggled(root.downloads.headerSlug)

                            contentItem: RowLayout {
                                spacing: 6

                                Label {
                                    text: heroExpandButton.text
                                    color: Theme.ink
                                    font.pixelSize: Theme.small
                                    font.weight: Font.Medium
                                    textFormat: Text.PlainText
                                    Accessible.ignored: true
                                }

                                Glyph {
                                    glyph: root.expanded ? Theme.icon.chevronUp : Theme.icon.chevronDown
                                    size: 10
                                    color: Theme.muted
                                }
                            }
                        }

                        Repeater {
                            id: seriesActions
                            model: root.idle ? null : root.downloads.current

                            RowLayout {
                                id: actions

                                required property string slug
                                required property string title
                                required property bool first
                                required property bool hasFolder
                                required property string cancelText
                                required property int cancelCount
                                required property bool canPause
                                required property bool canResume
                                required property bool canRetryNow
                                required property bool running
                                required property bool hasForceable

                                spacing: 4

                                // This series alone, as the rows below; the strip pauses them all.
                                ToolButton {
                                    id: transport
                                    readonly property bool pauses: actions.running && actions.canPause
                                    visible: pauses || actions.canResume
                                    icon.source: Theme.source(pauses ? Theme.icon.pause : Theme.icon.download)
                                    icon.width: 14
                                    icon.height: 14
                                    display: AbstractButton.IconOnly
                                    text: pauses ? "Pausar" : "Reanudar"
                                    ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                                    ToolTip.delay: Theme.tooltipDelay
                                    ToolTip.timeout: Theme.tooltipTimeout
                                    ToolTip.text: text
                                    Accessible.name: text + " " + actions.title
                                    Accessible.onPressAction: transport.click()
                                    Keys.onReturnPressed: event => {
                                        event.accepted = true
                                        transport.click()
                                    }
                                    Keys.onEnterPressed: event => {
                                        event.accepted = true
                                        transport.click()
                                    }
                                    onClicked: pauses ? root.downloads.pauseSeries(actions.slug)
                                                      : root.downloads.resumeSeries(actions.slug)
                                }

                                ToolButton {
                                    id: more
                                    icon.source: Theme.source(Theme.icon.more)
                                    display: AbstractButton.IconOnly
                                    text: "Más opciones"
                                    ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                                    ToolTip.delay: Theme.tooltipDelay
                                    ToolTip.timeout: Theme.tooltipTimeout
                                    ToolTip.text: text
                                    Accessible.name: "Más opciones de " + actions.title
                                    Accessible.onPressAction: more.click()
                                    Keys.onReturnPressed: event => {
                                        event.accepted = true
                                        more.click()
                                    }
                                    Keys.onEnterPressed: event => {
                                        event.accepted = true
                                        more.click()
                                    }
                                    onClicked: root.menuRequested(actions, more)
                                }
                            }
                        }

                        ToolButton {
                            id: activeFallbackMore
                            visible: seriesActions.count === 0
                            icon.source: Theme.source(Theme.icon.more)
                            display: AbstractButton.IconOnly
                            text: "Más opciones de Descargas"
                            ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                            ToolTip.delay: Theme.tooltipDelay
                            ToolTip.timeout: Theme.tooltipTimeout
                            ToolTip.text: "Más opciones"
                            Accessible.name: text
                            Accessible.onPressAction: activeFallbackMore.click()
                            Keys.onReturnPressed: event => {
                                event.accepted = true
                                activeFallbackMore.click()
                            }
                            Keys.onEnterPressed: event => {
                                event.accepted = true
                                activeFallbackMore.click()
                            }
                            onClicked: pageMenu.show(activeFallbackMore, true)
                        }
                    }
                }

                // Right telemetry block: C++ SpeedGraph + live speed + "En curso: X/Y" + session totals.
                ColumnLayout {
                    id: telemetry
                    // Fixed, or the graph would widen and shrink with the text beside it.
                    Layout.fillWidth: false
                    Layout.preferredWidth: root.wide ? 400 : root.width >= 1000 ? 340 : 236
                    Layout.minimumWidth: 212
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 6

                    SpeedGraph {
                        id: graph
                        Layout.fillWidth: true
                        Layout.preferredHeight: 62
                        samples: root.downloads.speedSamples
                        nativeSamples: root.downloads.nativeSpeedSamples
                        limit: root.settings.nativeLimitEnabled ? root.settings.nativeLimitKBps * 1000 : 0
                        Accessible.name: "Gráfica de velocidad: " + root.downloads.totalSpeedText
                                         + (root.settings.nativeLimitEnabled
                                            ? ", límite " + root.settings.speedLimitText : "")

                        TapHandler {
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            onTapped: limitEditor.toggleFor(stripLimitButton)
                        }
                        HoverHandler {
                            id: chartHover
                            cursorShape: Qt.PointingHandCursor
                        }
                        ToolTip.visible: chartHover.hovered && !limitEditor.opened
                        ToolTip.delay: Theme.tooltipDelay
                        ToolTip.timeout: Theme.tooltipTimeout
                        ToolTip.text: "Cambiar límite de velocidad"
                    }

                    // Engine split legend only while JDownloader is actively contributing.
                    RowLayout {
                        Layout.fillWidth: true
                        visible: root.downloads.jdActive
                        spacing: 8

                        Item { Layout.fillWidth: true }

                        RowLayout {
                            Layout.minimumWidth: 0
                            spacing: 4

                            Rectangle {
                                Layout.preferredWidth: 7
                                Layout.preferredHeight: 7
                                radius: 2
                                color: Theme.accent
                            }
                            Label {
                                Layout.minimumWidth: 0
                                text: "AnimeHub · " + root.downloads.nativeSpeedText
                                color: Theme.muted
                                font.pixelSize: Theme.micro
                                font.features: ({ "tnum": 1 })
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                            }
                        }

                        RowLayout {
                            Layout.minimumWidth: 0
                            spacing: 4

                            Rectangle {
                                Layout.preferredWidth: 7
                                Layout.preferredHeight: 7
                                radius: 2
                                color: Theme.muted
                            }
                            Label {
                                Layout.minimumWidth: 0
                                text: "JD · " + root.downloads.jdSpeedText
                                color: Theme.muted
                                font.pixelSize: Theme.micro
                                font.features: ({ "tnum": 1 })
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                Accessible.name: "JDownloader: " + root.downloads.jdSpeedText
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: root.downloads.active.count > 0
                                  ? (root.downloads.totalSpeedText + " total")
                                  : root.downloads.totalSpeedText
                            color: Theme.ink
                            font.pixelSize: Theme.small
                            font.weight: Font.DemiBold
                            font.features: ({ "tnum": 1 })
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            Accessible.name: "Velocidad actual: " + root.downloads.totalSpeedText
                            HoverHandler { id: speedHover }
                            ToolTip.visible: speedHover.hovered && truncated
                            ToolTip.delay: Theme.tooltipDelay
                            ToolTip.timeout: Theme.tooltipTimeout
                            ToolTip.text: text
                        }

                        Label {
                            id: activeSlotsLabel
                            objectName: "activeSlotsLabel"
                            Layout.minimumWidth: 0
                            text: root.downloads.activeSlotsText
                            color: root.downloads.activeTransferCount > root.downloads.maxConcurrent
                                   ? Theme.accentText : Theme.muted
                            font.pixelSize: Theme.micro
                            font.weight: root.downloads.activeTransferCount > root.downloads.maxConcurrent
                                         ? Font.DemiBold : Font.Normal
                            font.features: ({ "tnum": 1 })
                            textFormat: Text.PlainText
                            Accessible.name: root.downloads.activeSlotsText
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            Layout.minimumWidth: 0
                            text: "Máx. " + root.downloads.peakText
                            color: Theme.muted
                            font.pixelSize: Theme.micro
                            font.features: ({ "tnum": 1 })
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            Accessible.name: "Velocidad máxima: " + root.downloads.peakText
                        }

                        Item { Layout.fillWidth: true }

                        Label {
                            Layout.minimumWidth: 0
                            text: "Sesión " + root.downloads.totalText
                            color: Theme.muted
                            font.pixelSize: Theme.micro
                            font.features: ({ "tnum": 1 })
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            Accessible.name: "Descargado en esta sesión: " + root.downloads.totalText
                        }
                    }
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.stroke
                opacity: 0.85
            }
        }
    }

    ActionMenu {
        id: pageMenu

        MenuEntry {
            text: "Abrir la carpeta de descargas"
            glyph: Theme.icon.folder
            onTriggered: root.folderRequested()
        }
    }

    // Anchored Speed Limit popover.
    Popup {
        id: limitEditor
        objectName: "nativeLimitPopup"

        property Item anchorButton: null
        property Flickable scrollHost: null
        property bool silentClose: false

        function findScrollHost() {
            for (let p = root.parent; p; p = p.parent) {
                const flick = p as Flickable
                if (flick)
                    return flick
            }
            return null
        }

        function reposition() {
            if (!anchorButton || !anchorButton.visible || !parent) {
                if (opened)
                    closeSilently()
                return
            }
            const popupW = Math.max(implicitWidth,
                                    speedControls.implicitWidth + leftPadding + rightPadding)
            const popupH = Math.max(implicitHeight,
                                    speedControls.implicitHeight + topPadding + bottomPadding)
            const pt = anchorButton.mapToItem(parent, anchorButton.width, anchorButton.height)
            x = Math.max(8, Math.min(parent.width - popupW - 8, pt.x - popupW))
            y = Math.max(8, Math.min(parent.height - popupH - 8, pt.y + 6))
        }

        function closeSilently() {
            if (!opened)
                return
            silentClose = true
            close()
            silentClose = false
        }

        function toggleFor(anchor) {
            if (opened) {
                close()
                return
            }
            if (!anchor || !parent)
                return
            if (scheduleEditor.opened)
                scheduleEditor.closeSilently()
            anchorButton = anchor
            scrollHost = findScrollHost()
            reposition()
            open()
        }

        parent: Overlay.overlay
        popupType: Popup.Item
        padding: 16
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        Connections {
            target: limitEditor.opened ? limitEditor.scrollHost : null
            function onContentYChanged() { limitEditor.closeSilently() }
            function onContentXChanged() { limitEditor.closeSilently() }
        }
        Connections {
            target: limitEditor.opened ? limitEditor.parent : null
            function onWidthChanged() { limitEditor.reposition() }
            function onHeightChanged() { limitEditor.reposition() }
        }
        Connections {
            target: limitEditor.opened ? root.ApplicationWindow.window : null
            ignoreUnknownSignals: true
            function onModalLayersChanged() {
                const win = root.ApplicationWindow.window
                if (win && Number(win["modalLayers"] || 0) > 0)
                    limitEditor.closeSilently()
            }
        }

        onAboutToShow: {
            speedControls.resetFromSettings()
            Qt.callLater(() => {
                if (limitEditor.visible)
                    speedControls.focusToggle(InputModality.reason)
            })
        }
        onOpened: speedControls.focusToggle(InputModality.reason)
        onAboutToHide: {
            if (!silentClose && root.visible && anchorButton && anchorButton.visible
                    && (limitEditor.activeFocus || InputModality.keyboard)) {
                const win = root.ApplicationWindow.window
                if (!win || Number(win["modalLayers"] || 0) === 0)
                    anchorButton.forceActiveFocus(InputModality.reason)
            }
        }
        onClosed: scrollHost = null

        contentItem: NativeSpeedLimit {
            id: speedControls
            settings: root.settings
            showApply: true
            onApplied: limitEditor.close()
        }
    }

    // Anchored Schedule popover (Siempre · Franja horaria · Empezar a las; strict A3 window close).
    Popup {
        id: scheduleEditor
        objectName: "schedulePopup"

        property Item anchorButton: null
        property Flickable scrollHost: null
        property bool silentClose: false

        property int draftMode: 0
        property int draftStartMinute: 23 * 60
        property int draftEndMinute: 7 * 60
        property int draftDaysMask: 0x7F
        property int draftOnceHour: 23
        property int draftOnceMinute: 0
        property int draftRelativeMinutes: 0

        readonly property bool draftOvernight: draftStartMinute > draftEndMinute

        function findScrollHost() {
            for (let p = root.parent; p; p = p.parent) {
                const flick = p as Flickable
                if (flick)
                    return flick
            }
            return null
        }

        function loadFromSettings() {
            draftMode = root.settings.scheduleMode
            draftStartMinute = root.settings.scheduleStartMinute
            draftEndMinute = root.settings.scheduleEndMinute
            draftDaysMask = root.settings.scheduleDaysMask
            draftRelativeMinutes = 0

            const startAtMs = root.settings.scheduleStartAtMs
            if (startAtMs > 0) {
                const dt = new Date(startAtMs)
                draftOnceHour = dt.getHours()
                draftOnceMinute = dt.getMinutes()
            } else {
                const next = new Date(Date.now() + 60 * 60000)
                draftOnceHour = next.getHours()
                draftOnceMinute = next.getMinutes()
            }

            startHourSpin.value = Math.floor(draftStartMinute / 60)
            startMinSpin.value = draftStartMinute % 60
            endHourSpin.value = Math.floor(draftEndMinute / 60)
            endMinSpin.value = draftEndMinute % 60
            onceHourSpin.value = draftOnceHour
            onceMinSpin.value = draftOnceMinute
        }

        function applyOnceChip(relativeMinutes, hour, minute) {
            if (relativeMinutes > 0) {
                const dt = new Date(Date.now() + relativeMinutes * 60000)
                draftOnceHour = dt.getHours()
                draftOnceMinute = dt.getMinutes()
                draftRelativeMinutes = relativeMinutes
            } else {
                draftOnceHour = hour
                draftOnceMinute = minute
                draftRelativeMinutes = 0
            }
            onceHourSpin.value = draftOnceHour
            onceMinSpin.value = draftOnceMinute
        }

        function applyDraft() {
            scheduleApplyButton.forceActiveFocus()
            if (draftMode === 0) {
                root.settings.setScheduleAlways()
            } else if (draftMode === 1) {
                const startM = startHourSpin.value * 60 + startMinSpin.value
                const endM = endHourSpin.value * 60 + endMinSpin.value
                root.settings.setScheduleWindow(startM, endM, draftDaysMask)
            } else {
                if (draftRelativeMinutes > 0) {
                    root.settings.setScheduleStartInMinutes(draftRelativeMinutes)
                } else {
                    root.settings.setScheduleStartAtLocalTime(onceHourSpin.value, onceMinSpin.value)
                }
            }
            close()
        }

        function reposition() {
            if (!anchorButton || !anchorButton.visible || !parent) {
                if (opened)
                    closeSilently()
                return
            }
            const popupW = Math.max(implicitWidth,
                                    scheduleContent.implicitWidth + leftPadding + rightPadding)
            const popupH = Math.max(implicitHeight,
                                    scheduleContent.implicitHeight + topPadding + bottomPadding)
            const pt = anchorButton.mapToItem(parent, 0, anchorButton.height)
            x = Math.max(8, Math.min(parent.width - popupW - 8, pt.x))
            y = Math.max(8, Math.min(parent.height - popupH - 8, pt.y + 6))
        }

        function closeSilently() {
            if (!opened)
                return
            silentClose = true
            close()
            silentClose = false
        }

        function toggleFor(anchor) {
            if (opened) {
                close()
                return
            }
            if (!anchor || !parent)
                return
            if (limitEditor.opened)
                limitEditor.closeSilently()
            anchorButton = anchor
            scrollHost = findScrollHost()
            loadFromSettings()
            reposition()
            open()
        }

        parent: Overlay.overlay
        popupType: Popup.Item
        padding: 16
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        Connections {
            target: scheduleEditor.opened ? scheduleEditor.scrollHost : null
            function onContentYChanged() { scheduleEditor.closeSilently() }
            function onContentXChanged() { scheduleEditor.closeSilently() }
        }
        Connections {
            target: scheduleEditor.opened ? scheduleEditor.parent : null
            function onWidthChanged() { scheduleEditor.reposition() }
            function onHeightChanged() { scheduleEditor.reposition() }
        }
        Connections {
            target: scheduleEditor.opened ? root.ApplicationWindow.window : null
            ignoreUnknownSignals: true
            function onModalLayersChanged() {
                const win = root.ApplicationWindow.window
                if (win && Number(win["modalLayers"] || 0) > 0)
                    scheduleEditor.closeSilently()
            }
        }

        onAboutToShow: {
            loadFromSettings()
            reposition()
            Qt.callLater(() => {
                if (scheduleEditor.visible)
                    modeAlwaysButton.forceActiveFocus(InputModality.reason)
            })
        }
        onAboutToHide: {
            if (!silentClose && root.visible && anchorButton && anchorButton.visible
                    && (scheduleEditor.activeFocus || InputModality.keyboard)) {
                const win = root.ApplicationWindow.window
                if (!win || Number(win["modalLayers"] || 0) === 0)
                    anchorButton.forceActiveFocus(InputModality.reason)
            }
        }
        onClosed: scrollHost = null

        contentItem: ColumnLayout {
            id: scheduleContent
            implicitWidth: 332
            spacing: 12

            Label {
                Layout.fillWidth: true
                text: "Horario de descargas"
                color: Theme.ink
                font.pixelSize: Theme.body
                font.weight: Font.DemiBold
                textFormat: Text.PlainText
            }

            // 3-way segmented mode selector.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                radius: Theme.radius
                color: Theme.canvas
                border.width: 1
                border.color: Theme.stroke

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 3
                    spacing: 3

                    component ModeSegment: AbstractButton {
                        id: seg
                        required property int modeValue
                        readonly property bool selected: scheduleEditor.draftMode === modeValue

                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        checkable: false
                        hoverEnabled: true
                        focusPolicy: Qt.StrongFocus
                        padding: 0
                        Accessible.role: Accessible.RadioButton
                        Accessible.name: text
                        Accessible.checked: selected
                        Accessible.onPressAction: seg.click()
                        Keys.onReturnPressed: event => {
                            event.accepted = true
                            seg.click()
                        }
                        Keys.onEnterPressed: event => {
                            event.accepted = true
                            seg.click()
                        }
                        onClicked: {
                            scheduleEditor.draftMode = seg.modeValue
                            Qt.callLater(scheduleEditor.reposition)
                        }

                        background: Rectangle {
                            radius: Theme.radiusSm
                            color: seg.selected ? Theme.raised
                                   : seg.hovered ? Theme.hoverSubtle : "transparent"
                            border.width: seg.selected ? 1 : 0
                            border.color: Qt.rgba(Theme.accentText.r, Theme.accentText.g,
                                                  Theme.accentText.b, 0.36)

                            Rectangle {
                                visible: seg.selected
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.leftMargin: 6
                                anchors.rightMargin: 6
                                height: 2
                                radius: 1
                                color: Theme.accent
                            }

                            FocusFrame {
                                visible: seg.activeFocus && InputModality.keyboard
                                radiusInside: Theme.radiusSm
                            }
                        }

                        contentItem: Label {
                            text: seg.text
                            color: seg.selected ? Theme.ink
                                   : seg.hovered ? Theme.ink : Theme.muted
                            font.pixelSize: Theme.caption
                            font.weight: seg.selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            Accessible.ignored: true
                        }
                    }

                    ModeSegment {
                        id: modeAlwaysButton
                        modeValue: 0
                        text: "Siempre"
                    }
                    ModeSegment {
                        modeValue: 1
                        text: "Franja horaria"
                    }
                    ModeSegment {
                        modeValue: 2
                        text: "Empezar a las"
                    }
                }
            }

            // Mode 0: Always.
            Label {
                visible: scheduleEditor.draftMode === 0
                Layout.fillWidth: true
                text: "La cola descarga en cualquier momento mientras no esté pausada."
                color: Theme.muted
                font.pixelSize: Theme.caption
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }

            // Mode 1: Recurring daily/weekly time window (strict A3 pause at close).
            ColumnLayout {
                visible: scheduleEditor.draftMode === 1
                Layout.fillWidth: true
                spacing: 10

                GridLayout {
                    Layout.fillWidth: true
                    columns: 4
                    columnSpacing: 8
                    rowSpacing: 8

                    Label {
                        Layout.preferredWidth: 42
                        text: "De"
                        color: Theme.muted
                        font.pixelSize: Theme.small
                        textFormat: Text.PlainText
                    }

                    SpinBox {
                        id: startHourSpin
                        Layout.preferredWidth: 92
                        from: 0
                        to: 23
                        wrap: true
                        editable: true
                        textFromValue: function(value) { return root.pad2(value) }
                        valueFromText: function(text) {
                            const n = parseInt(text, 10)
                            return Number.isNaN(n) ? 0 : Math.max(0, Math.min(23, n))
                        }
                        Accessible.name: "Hora de inicio"
                        onValueModified: scheduleEditor.draftStartMinute = value * 60 + startMinSpin.value
                    }

                    Label {
                        text: ":"
                        color: Theme.muted
                        font.pixelSize: Theme.small
                        font.weight: Font.DemiBold
                        textFormat: Text.PlainText
                    }

                    SpinBox {
                        id: startMinSpin
                        Layout.preferredWidth: 92
                        from: 0
                        to: 59
                        wrap: true
                        editable: true
                        textFromValue: function(value) { return root.pad2(value) }
                        valueFromText: function(text) {
                            const n = parseInt(text, 10)
                            return Number.isNaN(n) ? 0 : Math.max(0, Math.min(59, n))
                        }
                        Accessible.name: "Minutos de inicio"
                        onValueModified: scheduleEditor.draftStartMinute = startHourSpin.value * 60 + value
                    }

                    Label {
                        Layout.preferredWidth: 42
                        text: "a"
                        color: Theme.muted
                        font.pixelSize: Theme.small
                        textFormat: Text.PlainText
                    }

                    SpinBox {
                        id: endHourSpin
                        Layout.preferredWidth: 92
                        from: 0
                        to: 23
                        wrap: true
                        editable: true
                        textFromValue: function(value) { return root.pad2(value) }
                        valueFromText: function(text) {
                            const n = parseInt(text, 10)
                            return Number.isNaN(n) ? 0 : Math.max(0, Math.min(23, n))
                        }
                        Accessible.name: "Hora de fin"
                        onValueModified: scheduleEditor.draftEndMinute = value * 60 + endMinSpin.value
                    }

                    Label {
                        text: ":"
                        color: Theme.muted
                        font.pixelSize: Theme.small
                        font.weight: Font.DemiBold
                        textFormat: Text.PlainText
                    }

                    SpinBox {
                        id: endMinSpin
                        Layout.preferredWidth: 92
                        from: 0
                        to: 59
                        wrap: true
                        editable: true
                        textFromValue: function(value) { return root.pad2(value) }
                        valueFromText: function(text) {
                            const n = parseInt(text, 10)
                            return Number.isNaN(n) ? 0 : Math.max(0, Math.min(59, n))
                        }
                        Accessible.name: "Minutos de fin"
                        onValueModified: scheduleEditor.draftEndMinute = endHourSpin.value * 60 + value
                    }
                }

                // Overnight badge when start > end.
                Rectangle {
                    visible: scheduleEditor.draftOvernight
                    Layout.fillWidth: true
                    implicitHeight: overnightLabel.implicitHeight + 10
                    radius: Theme.radiusSm
                    color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                    border.width: 1
                    border.color: Qt.rgba(Theme.accentText.r, Theme.accentText.g, Theme.accentText.b, 0.28)

                    Label {
                        id: overnightLabel
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        anchors.topMargin: 5
                        anchors.bottomMargin: 5
                        text: "Cruza medianoche (hasta las "
                              + root.pad2(Math.floor(scheduleEditor.draftEndMinute / 60)) + ":"
                              + root.pad2(scheduleEditor.draftEndMinute % 60) + " del día siguiente)."
                        color: Theme.accentText
                        font.pixelSize: Theme.micro
                        font.weight: Font.Medium
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                    }
                }

                // Day pills L M X J V S D (bits 0..6 = Mon..Sun; at least 1 day stays active).
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    Repeater {
                        model: [
                            { shortLabel: "L", fullName: "Lunes" },
                            { shortLabel: "M", fullName: "Martes" },
                            { shortLabel: "X", fullName: "Miércoles" },
                            { shortLabel: "J", fullName: "Jueves" },
                            { shortLabel: "V", fullName: "Viernes" },
                            { shortLabel: "S", fullName: "Sábado" },
                            { shortLabel: "D", fullName: "Domingo" }
                        ]

                        AbstractButton {
                            id: dayPill
                            required property int index
                            required property var modelData
                            readonly property int bit: 1 << index
                            readonly property bool selected: (scheduleEditor.draftDaysMask & bit) !== 0

                            Layout.fillWidth: true
                            Layout.preferredHeight: 30
                            checkable: false
                            hoverEnabled: true
                            focusPolicy: Qt.StrongFocus
                            padding: 0
                            Accessible.role: Accessible.CheckBox
                            Accessible.name: modelData.fullName
                            Accessible.checked: selected
                            Accessible.onPressAction: dayPill.click()
                            Keys.onReturnPressed: event => {
                                event.accepted = true
                                dayPill.click()
                            }
                            Keys.onEnterPressed: event => {
                                event.accepted = true
                                dayPill.click()
                            }
                            onClicked: {
                                const next = scheduleEditor.draftDaysMask ^ dayPill.bit
                                if (next !== 0)
                                    scheduleEditor.draftDaysMask = next
                            }

                            background: Rectangle {
                                radius: Theme.radiusSm
                                color: dayPill.selected
                                       ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.20)
                                       : dayPill.hovered ? Theme.hover : Theme.canvas
                                border.width: 1
                                border.color: dayPill.selected
                                              ? Qt.rgba(Theme.accentText.r, Theme.accentText.g,
                                                        Theme.accentText.b, 0.55)
                                              : dayPill.hovered ? "#464e5c" : Theme.stroke

                                FocusFrame {
                                    visible: dayPill.activeFocus && InputModality.keyboard
                                    radiusInside: Theme.radiusSm
                                }
                            }

                            contentItem: Label {
                                text: dayPill.modelData.shortLabel
                                color: dayPill.selected ? Theme.accentText
                                       : dayPill.hovered ? Theme.ink : Theme.muted
                                font.pixelSize: Theme.caption
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                textFormat: Text.PlainText
                                Accessible.ignored: true
                            }
                        }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: "Al cerrarse la franja, las descargas normales se pausan al instante; las forzadas siguen hasta terminar."
                    color: Theme.muted
                    font.pixelSize: Theme.micro
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                }
            }

            // Mode 2: One-shot StartAt.
            ColumnLayout {
                visible: scheduleEditor.draftMode === 2
                Layout.fillWidth: true
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        text: "Iniciar a las"
                        color: Theme.muted
                        font.pixelSize: Theme.small
                        textFormat: Text.PlainText
                    }

                    SpinBox {
                        id: onceHourSpin
                        Layout.preferredWidth: 92
                        from: 0
                        to: 23
                        wrap: true
                        editable: true
                        textFromValue: function(value) { return root.pad2(value) }
                        valueFromText: function(text) {
                            const n = parseInt(text, 10)
                            return Number.isNaN(n) ? 0 : Math.max(0, Math.min(23, n))
                        }
                        Accessible.name: "Hora de inicio único"
                        onValueModified: {
                            scheduleEditor.draftOnceHour = value
                            scheduleEditor.draftRelativeMinutes = 0
                        }
                    }

                    Label {
                        text: ":"
                        color: Theme.muted
                        font.pixelSize: Theme.small
                        font.weight: Font.DemiBold
                        textFormat: Text.PlainText
                    }

                    SpinBox {
                        id: onceMinSpin
                        Layout.preferredWidth: 92
                        from: 0
                        to: 59
                        wrap: true
                        editable: true
                        textFromValue: function(value) { return root.pad2(value) }
                        valueFromText: function(text) {
                            const n = parseInt(text, 10)
                            return Number.isNaN(n) ? 0 : Math.max(0, Math.min(59, n))
                        }
                        Accessible.name: "Minutos de inicio único"
                        onValueModified: {
                            scheduleEditor.draftOnceMinute = value
                            scheduleEditor.draftRelativeMinutes = 0
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Repeater {
                        model: [
                            { label: "+1 h", rel: 60, h: 0, m: 0 },
                            { label: "+2 h", rel: 120, h: 0, m: 0 },
                            { label: "23:00", rel: 0, h: 23, m: 0 },
                            { label: "02:00", rel: 0, h: 2, m: 0 }
                        ]

                        AbstractButton {
                            id: chipBtn
                            required property var modelData

                            Layout.preferredHeight: 26
                            leftPadding: 10
                            rightPadding: 10
                            hoverEnabled: true
                            focusPolicy: Qt.StrongFocus
                            Accessible.role: Accessible.Button
                            Accessible.name: "Programar inicio: " + modelData.label
                            Accessible.onPressAction: chipBtn.click()
                            Keys.onReturnPressed: event => {
                                event.accepted = true
                                chipBtn.click()
                            }
                            Keys.onEnterPressed: event => {
                                event.accepted = true
                                chipBtn.click()
                            }
                            onClicked: scheduleEditor.applyOnceChip(chipBtn.modelData.rel,
                                                                    chipBtn.modelData.h,
                                                                    chipBtn.modelData.m)

                            background: Rectangle {
                                radius: Theme.radiusSm
                                color: chipBtn.down ? Theme.raised
                                       : chipBtn.hovered ? Theme.hover : Theme.canvas
                                border.width: 1
                                border.color: chipBtn.hovered ? "#424a57" : Theme.stroke

                                FocusFrame {
                                    visible: chipBtn.activeFocus && InputModality.keyboard
                                    radiusInside: Theme.radiusSm
                                }
                            }

                            contentItem: Label {
                                text: chipBtn.modelData.label
                                color: chipBtn.hovered ? Theme.ink : Theme.muted
                                font.pixelSize: Theme.caption
                                font.features: ({ "tnum": 1 })
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                textFormat: Text.PlainText
                                Accessible.ignored: true
                            }
                        }
                    }

                    Item { Layout.fillWidth: true }
                }

                Label {
                    Layout.fillWidth: true
                    text: "Al llegar la hora, la cola arranca una sola vez y vuelve a «Siempre»."
                    color: Theme.muted
                    font.pixelSize: Theme.micro
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 2
                spacing: 8

                Item { Layout.fillWidth: true }

                Button {
                    id: scheduleCancelButton
                    text: "Cancelar"
                    font.pixelSize: Theme.caption
                    topPadding: 4
                    bottomPadding: 4
                    leftPadding: 12
                    rightPadding: 12
                    Accessible.onPressAction: scheduleCancelButton.click()
                    Keys.onReturnPressed: event => {
                        event.accepted = true
                        scheduleCancelButton.click()
                    }
                    Keys.onEnterPressed: event => {
                        event.accepted = true
                        scheduleCancelButton.click()
                    }
                    onClicked: scheduleEditor.close()
                }

                AccentButton {
                    id: scheduleApplyButton
                    objectName: "scheduleApplyButton"
                    implicitHeight: 28
                    fontPixelSize: Theme.caption
                    leftPadding: 12
                    rightPadding: 12
                    text: "Aplicar"
                    Accessible.name: "Aplicar horario de descargas"
                    onClicked: scheduleEditor.applyDraft()
                }
            }
        }
    }
}
