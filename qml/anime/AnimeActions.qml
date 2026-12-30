pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What to do with the anime, in one bar: the main action, by what the person would do next, the
// quiet ones after it and the rest under «⋯»; under it, always, its figures. Where they do not all
// fit, the quietest make room first: the folder, the bell and the star go under «⋯», then seeing it
// again, adding and downloading stay as their icons.
Column {
    id: root

    required property AnimeView view
    // Episodes are being chosen: their bar has the main action, and this one steps back.
    property bool selecting: false
    // Only the main one and «⋯», in the bar that stays when the page scrolls.
    property bool brief: false
    // The widest its buttons may be: given apart where its own width follows theirs.
    property real room: width
    // Where the line of its buttons ends, and what it takes whole.
    readonly property real buttonsHeight: buttons.height
    readonly property real buttonsWidth: buttons.fullWidth
    // With one line of figures, had it any or not.
    readonly property real lineHeight: buttonsHeight + spacing + figureHeight
    readonly property real figureHeight: 40

    signal chooseRange()
    signal chooseEpisodes()
    // Turning on the automatic download says first where it goes.
    signal askAutoDownload(bool notify)
    signal editSettings()
    signal askPosition()
    signal askRemoval()
    signal restoreAsked()
    signal copied(string text, string outcome)

    readonly property int action: view.primaryAction
    // Put away: what there is to do first is to take it back, and the rest steps back.
    readonly property bool archived: view.archived
    // Not known yet (the anime or its episodes still load): the button holds its place.
    readonly property bool pending: action === AnimeView.None && view.problem === "" && (!view.loaded || view.refreshing)
    readonly property bool leads: pending || (action !== AnimeView.None && action !== AnimeView.Upcoming)
    readonly property bool downloadLeads: !view.single && action === AnimeView.DownloadAll
    readonly property bool transferring: [AnimeView.Downloading, AnimeView.Paused, AnimeView.PauseAll,
                                          AnimeView.ResumeAll].includes(action)
    readonly property bool downloads: brief ? downloadLeads && !archived : downloadLeads || view.showSecondaryDownload

    // The keyboard on the main one, or on what there is first.
    function enter(reason) { buttons.shown.find(item => item.enabled)?.forceActiveFocus(reason) }

    spacing: 28
    // Figures that come or go with the page on view make their room, or give it back, little by little:
    // what is under them glides. What the page opens or comes back with, or a window of another width
    // asks for, is there at once.
    height: implicitHeight
    clip: gliding.running
    Behavior on height {
        enabled: !opening.running
        NumberAnimation { id: gliding; duration: Tokens.medium; easing.type: Easing.OutCubic }
    }
    onWidthChanged: opening.restart()
    onVisibleChanged: opening.restart()
    readonly property string opened: view.slug + (pending ? "" : " here")
    onOpenedChanged: opening.restart()
    Timer {
        id: opening
        interval: 120
        running: true
    }

    Bar {
        id: buttons

        // The first of them: its text is what is cut if there is still no room.
        readonly property Item lead: root.archived ? restore : root.downloadLeads ? download : root.leads ? main : join

        available: root.room
        yields: [folder, bell, star, rewatch].concat(lead === join ? [] : join, lead === download ? [] : download)
        overflow: moreButton

        Button {
            id: restore
            wanted: root.archived
            width: implicitWidth - (buttons.lead === restore ? buttons.lacking : 0)
            highlighted: !root.selecting
            text: "Restaurar a la biblioteca"
            icon.source: Theme.source(Theme.icon.undo)
            onClicked: root.restoreAsked()
        }
        Button {
            id: main
            wanted: root.leads && !root.downloadLeads && !(root.archived && root.brief)
            width: implicitWidth - (buttons.lead === main ? buttons.lacking : 0)
            highlighted: !root.selecting && !root.view.primaryQuiet && !root.archived
            enabled: !root.pending && root.view.primaryEnabled
            text: root.pending ? "Cargando…" : root.view.primaryText
            icon.source: Theme.source(!enabled ? Theme.icon.clock : ({
                [AnimeView.Download]: Theme.icon.download,
                [AnimeView.PauseAll]: Theme.icon.pause,
                [AnimeView.Queued]: Theme.icon.pause,
                [AnimeView.Downloading]: Theme.icon.pause,
                // The triangle is for watching: a download goes on with its own arrow.
                [AnimeView.ResumeAll]: Theme.icon.download,
                [AnimeView.Paused]: Theme.icon.download,
                [AnimeView.Failed]: Theme.icon.retry
            })[root.action] ?? Theme.icon.play)
            hint: root.view.primaryHint
            Accessible.description: root.view.primaryHint
            onClicked: root.view.primary()

            ProgressBar {
                visible: root.transferring && root.view.primaryProgress > 0
                x: 20
                y: main.height - 9
                width: main.width - 40
                value: root.view.primaryProgress
                tone: main.highlighted ? main.ink : Tokens.accent
                Accessible.ignored: true
            }
        }
        // The rest of what can be asked for is under «⋯».
        Button {
            id: download
            wanted: root.downloads
            keepsIcon: buttons.lead !== download
            width: implicitWidth - (buttons.lead === download ? buttons.lacking : 0)
            highlighted: root.downloadLeads && !root.selecting && !root.archived
            text: root.view.batchDownloadText
            icon.source: Theme.source(Theme.icon.download)
            onClicked: root.view.downloadUnwatched()
        }
        Button {
            id: rewatch
            wanted: root.view.canRewatch && !root.brief
            keepsIcon: true
            text: root.view.rewatchText
            // Without its text, not the triangle of the main one again.
            icon.source: Theme.source(root.view.rewatchDownloads ? Theme.icon.download
                                      : narrowed ? Theme.icon.retry : Theme.icon.play)
            onClicked: root.view.rewatch()
        }
        // Watching or downloading also adds it; this is for keeping it without either.
        Button {
            id: join
            wanted: root.view.loaded && !root.view.inLibrary && (!root.brief || !root.leads)
            keepsIcon: buttons.lead !== join
            width: implicitWidth - (buttons.lead === join ? buttons.lacking : 0)
            highlighted: !root.leads && !root.selecting
            text: "Añadir a la biblioteca"
            icon.source: Theme.source(Theme.icon.add)
            onClicked: root.view.joinLibrary()
        }
        Button {
            id: folder
            wanted: !root.brief && root.view.onDiskCount > 0
            text: "Abrir la carpeta"
            icon.source: Theme.source("e838")
            onClicked: root.view.openFolder()
        }
        ToolButton {
            id: star
            wanted: root.view.loaded && !root.brief
            display: AbstractButton.IconOnly
            checked: root.view.favorite
            icon.source: Theme.source(root.view.favorite ? Theme.icon.starFilled : Theme.icon.star)
            text: root.view.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            Accessible.checkable: true
            Accessible.checked: root.view.favorite
            onClicked: root.view.setFavorite(!root.view.favorite)
        }
        ToolButton {
            id: bell
            wanted: root.view.airing && root.view.inLibrary && !root.brief
            display: AbstractButton.IconOnly
            icon.source: Theme.source(root.view.notify ? Theme.icon.bell : Theme.icon.bellOff)
            text: "Episodios nuevos: " + root.newsTexts[root.news].toLowerCase()
            Accessible.role: Accessible.ButtonMenu
            onClicked: newsMenu.show(bell, true)
        }
        ToolButton {
            id: moreButton
            wanted: root.view.loaded
            display: AbstractButton.IconOnly
            icon.source: Theme.source(Theme.icon.more)
            text: "Más opciones"
            Accessible.role: Accessible.ButtonMenu
            onClicked: {
                moreMenu.folderExists = !folder.visible && root.view.hasFolder()
                moreMenu.movable = root.view.canMoveToLater()
                moreMenu.show(moreButton, true)
            }
        }
    }

    Flow {
        id: numbers
        readonly property real line: {
            let sum = 0
            for (const item of children)
                sum += item.implicitWidth > 0 ? item.width + spacing : 0
            return sum
        }
        visible: figures.count > 0 && !root.brief
        width: Math.min(root.width, line)
        spacing: 28

        Repeater {
            id: figures
            model: root.view.figures

            Column {
                id: figure
                required property var modelData
                width: Math.min(implicitWidth, root.width)
                // Its bar hangs under it: coming and going, it moves nothing.
                height: root.figureHeight
                spacing: 3
                Accessible.role: Accessible.StaticText
                Accessible.name: modelData.caption + ": " + modelData.value

                Label {
                    height: 17
                    verticalAlignment: Text.AlignVCenter
                    text: figure.modelData.caption
                    color: Tokens.secondary
                    font.pixelSize: Tokens.metaSize
                    Accessible.ignored: true
                }
                Row {
                    spacing: 10
                    Label {
                        height: 20
                        verticalAlignment: Text.AlignVCenter
                        text: figure.modelData.value
                        color: figure.modelData.problem ? Tokens.danger : Tokens.ink
                        font.weight: Font.DemiBold
                        font.features: ({ "tnum": 1 })
                        Accessible.ignored: true
                    }
                    // «Reintentar ahora», while a download waits for its turn to try again; «Usar este
                    // disco», when another one has the place of its own; and «Mover a la Papelera»,
                    // once all of it is watched.
                    LinkText {
                        anchors.verticalCenter: parent.verticalCenter
                        height: 20
                        visible: text !== ""
                        text: figure.modelData.action ?? ""
                        color: Tokens.accentText
                        font.weight: Font.DemiBold
                        onClicked: {
                            if (activeFocus) // it goes with what it does
                                root.enter(InputModality.reason)
                            if (figure.modelData.kind === "clean")
                                root.view.trashWatched()
                            else if (figure.modelData.kind === "disk")
                                root.view.useDisk()
                            else
                                root.view.retryWaiting()
                        }
                    }
                }
                ProgressBar {
                    id: bar
                    visible: figure.modelData.progress >= 0
                    width: 88
                    value: Math.max(0, figure.modelData.progress)
                    Accessible.name: figure.modelData.caption
                }
            }
        }
    }

    // ---- New episodes: what happens when one comes out

    readonly property var newsTexts: ["No avisar", "Avisar", "Avisar y descargar", "Descargar sin avisar"]
    readonly property int news: view.autoDownload ? (view.notify ? 2 : 3) : view.notify ? 1 : 0

    function setNews(choice) {
        const downloads = choice >= 2
        const notify = choice === 1 || choice === 2
        if (downloads && !view.autoDownload) {
            askAutoDownload(notify)
            return
        }
        view.setNews(notify, downloads)
    }

    ActionMenu {
        id: newsMenu
        entries: [notifyEntry, bothEntry, quietEntry, downloadEntry, newsSeparator, settingsEntry]

        MenuEntry {
            id: notifyEntry
            ticks: true
            on: root.news === 1
            text: root.newsTexts[1]
            onTriggered: root.setNews(1)
        }
        MenuEntry {
            id: bothEntry
            ticks: true
            on: root.news === 2
            text: root.newsTexts[2]
            onTriggered: root.setNews(2)
        }
        MenuEntry {
            id: quietEntry
            ticks: true
            on: root.news === 0
            text: root.newsTexts[0]
            onTriggered: root.setNews(0)
        }
        // Only where it is so already: nobody looks for it.
        MenuEntry {
            id: downloadEntry
            wanted: root.news === 3
            ticks: true
            on: root.news === 3
            text: root.newsTexts[3]
            onTriggered: root.setNews(3)
        }
        MenuSeparator {
            id: newsSeparator
            property bool separator: true
        }
        MenuEntry {
            id: settingsEntry
            text: "Avisos y descargas…"
            onTriggered: root.editSettings()
        }
    }

    // What the buttons do not do, by kind: watching, downloading, the rest, and what removes
    // things, last and apart.
    ActionMenu {
        id: moreMenu

        // Looked for when the menu opens: the folder appears with the first download.
        property bool folderExists: false
        property bool movable: false

        entries: [watchedEntry, unwatchedEntry, positionEntry, laterEntry, favoriteEntry,
                  downloadsSeparator, missingEntry, rangeEntry, chooseEntry, automaticEntry, pauseAllEntry,
                  resumeAllEntry, retryAllEntry, asideEntry,
                  otherSeparator, folderEntry, trailerEntry, sourceEntry, linkEntry, titleEntry,
                  removalSeparator, cancelAllEntry, trashWatchedEntry, trashFilmEntry, removeEntry]

        MenuEntry {
            id: watchedEntry
            wanted: root.view.unwatchedLeft
            text: root.view.single ? "Marcar como visto" : "Marcar todo como visto"
            onTriggered: root.view.markAllWatched()
        }
        MenuEntry {
            id: unwatchedEntry
            wanted: root.view.started
            text: root.view.single ? "Marcar como no visto" : "Marcar todo como no visto"
            onTriggered: root.view.markAllUnwatched()
        }
        MenuEntry {
            id: positionEntry
            wanted: root.view.single && root.view.episodes.total > 0
            text: "Indicar dónde te quedaste…"
            onTriggered: root.askPosition()
        }
        MenuEntry {
            id: laterEntry
            text: root.view.watchLater ? "Quitar de Ver más tarde" : "Añadir a Ver más tarde"
            onTriggered: root.view.setWatchLater(!root.view.watchLater)
        }
        MenuEntry {
            id: favoriteEntry
            wanted: !star.visible
            text: root.view.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            onTriggered: root.view.setFavorite(!root.view.favorite)
        }
        MenuSeparator {
            id: downloadsSeparator
            property bool separator: true
        }
        // The button leaves out what is watched. Seen to the end there is none, and in the bar that
        // stays it may not be there.
        MenuEntry {
            id: missingEntry
            wanted: !root.view.single && root.view.missingCount > 0
                    && (text !== root.view.batchDownloadText || !root.downloads)
            text: root.view.missingText
            onTriggered: root.view.downloadMissing()
        }
        MenuEntry {
            id: rangeEntry
            wanted: !root.view.single && root.view.missingCount > 1
            text: Theme.downloadLabel("un rango", root.view.missingLater) + "…"
            onTriggered: root.chooseRange()
        }
        MenuEntry {
            id: chooseEntry
            wanted: !root.view.single && !root.selecting && root.view.episodes.total > 1
            text: "Elegir episodios…"
            onTriggered: root.chooseEpisodes()
        }
        MenuEntry {
            id: automaticEntry
            wanted: !root.view.single
            text: "Avisos y descargas…"
            onTriggered: root.editSettings()
        }
        MenuEntry {
            id: pauseAllEntry
            wanted: !root.view.single && root.view.downloadRunning
                    && root.action !== AnimeView.PauseAll
            text: "Pausar descargas"
            onTriggered: root.view.pauseSeries()
        }
        MenuEntry {
            id: resumeAllEntry
            wanted: !root.view.single && root.view.downloadPaused
                    && root.action !== AnimeView.ResumeAll
            text: "Reanudar descargas"
            onTriggered: root.view.resumeSeries()
        }
        MenuEntry {
            id: retryAllEntry
            wanted: !root.view.single && root.view.failedCount > 0
                    && root.action !== AnimeView.Failed
            text: "Reintentar fallidos (" + Theme.count(root.view.failedCount) + ")"
            onTriggered: root.view.retryFailed()
        }
        MenuEntry {
            id: asideEntry
            wanted: moreMenu.movable
            text: "Mover a Más tarde"
            onTriggered: root.view.moveToLater()
        }
        MenuSeparator {
            id: otherSeparator
            property bool separator: true
        }
        MenuEntry {
            id: folderEntry
            wanted: moreMenu.folderExists
            text: "Abrir la carpeta"
            onTriggered: root.view.openFolder()
        }
        MenuEntry {
            id: trailerEntry
            wanted: root.view.trailerUrl.toString() !== ""
            text: "Ver tráiler"
            onTriggered: root.view.openTrailer()
        }
        MenuEntry {
            id: sourceEntry
            wanted: root.view.sourceUrl !== ""
            text: "Ver en AnimeAV1"
            onTriggered: root.view.openSource()
        }
        MenuEntry {
            id: linkEntry
            wanted: root.view.shareUrl !== ""
            text: "Copiar enlace"
            onTriggered: root.copied(root.view.shareUrl, "Enlace copiado")
        }
        MenuEntry {
            id: titleEntry
            text: "Copiar título"
            onTriggered: root.copied(root.view.title, "Título copiado")
        }
        MenuSeparator {
            id: removalSeparator
            property bool separator: true
        }
        MenuEntry {
            id: cancelAllEntry
            wanted: root.view.hasDownloads
            text: root.view.single ? "Cancelar la descarga" : "Cancelar descargas"
            onTriggered: root.view.cancelSeries(false)
        }
        MenuEntry {
            id: trashWatchedEntry
            wanted: root.view.watchedOnDisk && !root.view.single
            text: "Mover los vistos a la Papelera"
            onTriggered: root.view.trashWatched()
        }
        MenuEntry {
            id: trashFilmEntry
            wanted: root.view.single && root.view.onDiskCount > 0
            text: "Mover a la Papelera"
            onTriggered: root.view.trashFile(root.view.firstNumber)
        }
        MenuEntry {
            id: removeEntry
            wanted: root.view.inLibrary
            text: root.archived ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: root.askRemoval()
        }
    }
}
