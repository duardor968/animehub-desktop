pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What to do with the anime: the one main action, by what the person would do next, the quiet ones
// beside it and the rest under «⋯»; then its figures. Where they do not all fit in a line, the
// quietest go under «⋯» first: the folder, the bell, the star.
Flow {
    id: root

    required property AnimeView view
    // Over the art they bring a backing of their own.
    property bool onArt: false
    // Episodes are being chosen: their bar has the main action, and this one steps back.
    property bool selecting: false
    // Only the main one and «⋯», in the bar that stays when the page scrolls.
    property bool brief: false
    // Where the line of its buttons ends, and what it takes whole.
    readonly property real buttonsHeight: buttons.height
    readonly property real buttonsWidth: {
        let sum = tools.implicitWidth + 1
        for (const item of buttons.children)
            if (item !== tools && item.visible)
                sum += item.implicitWidth + buttons.spacing
        return sum
    }
    // In that bar there is one line.
    readonly property real most: brief ? width - tools.implicitWidth - buttons.spacing : width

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
    readonly property bool splits: brief ? downloadLeads && !archived : downloadLeads || view.showSecondaryDownload

    // The keyboard on the main one, or on what there is first.
    function enter(reason) {
        for (const item of buttons.children) {
            if (item.visible && item.enabled) {
                (item === tools ? moreButton : (item as SplitButton)?.button ?? item).forceActiveFocus(reason)
                return
            }
        }
    }

    // One height for the line; the quieter ones are a little lower than the main one.
    component Quiet: Button {
        height: Tokens.primaryHeight
        topInset: 2
        bottomInset: 2
        onArt: root.onArt
    }
    component Tool: ToolButton {
        height: Tokens.primaryHeight
        topInset: 2
        bottomInset: 2
        onArt: root.onArt
        display: AbstractButton.IconOnly
    }

    spacing: 28

    Flow {
        id: buttons

        // What the ones with a text take, without the folder's.
        readonly property real worded: {
            let sum = 0
            for (const item of children)
                if (item !== folder && item !== tools && item.visible)
                    sum += item.width + spacing
            return sum
        }
        // The icons that fit after them.
        readonly property int room: Math.floor((root.width - worded + tools.spacing) / (Tokens.primaryHeight + tools.spacing))
        // With a main action that leaves the usual one beside it, the first has the line for itself
        // unless all of them fit in it: no icon is left alone at its end.
        readonly property Item alone: root.brief ? null : root.archived ? restore : rewatch.visible ? main : null
        readonly property bool parted: alone !== null && room < (star.wanted ? 2 : 1) + (bell.wanted ? 1 : 0)
        // All of them where they have a line of their own anyway.
        readonly property int icons: parted || room <= 0 ? 3 : room

        width: parted ? Math.min(root.width, Math.max(alone.width, worded - alone.width - spacing + tools.width) + 1)
                      : Math.min(root.width, worded + tools.width + (folder.visible ? folder.width + spacing : 0) + 1)
        spacing: 8

        Quiet {
            id: restore
            visible: root.archived
            width: Math.min(implicitWidth, root.most)
            highlighted: !root.selecting
            topInset: highlighted ? 0 : 2
            bottomInset: topInset
            text: "Restaurar a la biblioteca"
            icon.source: Theme.source(Theme.icon.undo)
            onClicked: root.restoreAsked()
        }
        Button {
            id: main
            visible: root.leads && !root.downloadLeads && !(root.archived && root.brief)
            width: Math.min(implicitWidth, root.most)
            height: Tokens.primaryHeight
            topInset: highlighted ? 0 : 2
            bottomInset: topInset
            highlighted: !root.selecting && !root.view.primaryQuiet && !root.archived
            onArt: root.onArt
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
            readonly property string hint: root.view.primaryHint !== "" ? root.view.primaryHint
                                           : implicitWidth > root.most ? text : ""
            ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && hint !== ""
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: hint
            Accessible.description: root.view.primaryHint
            onClicked: root.view.primary()

            ProgressBar {
                visible: root.transferring && root.view.primaryProgress > 0
                x: 20
                y: main.height - 7
                width: main.width - 40
                value: root.view.primaryProgress
                tone: main.highlighted ? Tokens.accentInk : Tokens.accent
                Accessible.ignored: true
            }
        }
        // The one button to download, with the rest of what can be asked for behind its arrow.
        SplitButton {
            visible: root.splits
            readonly property bool loud: root.downloadLeads && !root.selecting && !root.archived
            width: Math.min(implicitWidth, root.most)
            height: Tokens.primaryHeight
            topPadding: loud ? 0 : 2
            bottomPadding: topPadding
            highlighted: loud
            onArt: root.onArt
            text: root.view.batchDownloadText
            iconSource: Theme.source(Theme.icon.download)
            menu: downloadMenu
            menuText: "Elegir qué descargar"
            onClicked: root.view.downloadUnwatched()
            onMenuRequested: downloadMenu.rebuild()
        }
        Quiet {
            id: rewatch
            visible: root.view.canRewatch && !root.brief
            text: root.view.rewatchText
            icon.source: Theme.source(root.view.rewatchDownloads ? Theme.icon.download : Theme.icon.play)
            onClicked: root.view.rewatch()
        }
        // Watching or downloading also adds it; this is for keeping it without either.
        Quiet {
            visible: root.view.loaded && !root.view.inLibrary && (!root.brief || !root.leads)
            highlighted: !root.leads && !root.selecting
            topInset: highlighted ? 0 : 2
            bottomInset: topInset
            text: "Añadir a la biblioteca"
            icon.source: Theme.source(Theme.icon.add)
            onClicked: root.view.joinLibrary()
        }
        Quiet {
            id: folder
            visible: !root.brief && root.view.onDiskCount > 0
                     && buttons.worded + implicitWidth + buttons.spacing + tools.width <= root.width
            text: "Abrir la carpeta"
            icon.source: Theme.source("e838")
            onClicked: root.view.openFolder()
        }
        Row {
            id: tools
            spacing: 8

            Tool {
                id: star
                readonly property bool wanted: root.view.loaded && !root.brief
                visible: wanted && buttons.icons > 1
                icon.source: Theme.source(root.view.favorite ? Theme.icon.starFilled : Theme.icon.star)
                text: root.view.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
                Accessible.checkable: true
                Accessible.checked: root.view.favorite
                onClicked: root.view.setFavorite(!root.view.favorite)
            }
            Tool {
                id: bell
                readonly property bool wanted: root.view.airing && root.view.inLibrary && !root.brief
                visible: wanted && buttons.icons > 2
                icon.source: Theme.source(root.view.notify ? Theme.icon.bell : Theme.icon.bellOff)
                text: "Episodios nuevos: " + root.newsTexts[root.news].toLowerCase()
                Accessible.role: Accessible.ButtonMenu
                onClicked: newsMenu.show(bell, true)
            }
            Tool {
                id: moreButton
                visible: root.view.loaded
                icon.source: Theme.source(Theme.icon.more)
                text: "Más opciones"
                Accessible.role: Accessible.ButtonMenu
                onClicked: {
                    moreMenu.folderExists = !folder.visible && root.view.hasFolder()
                    moreMenu.show(moreButton, true)
                }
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
                spacing: 3
                Accessible.role: Accessible.StaticText
                Accessible.name: modelData.caption + ": " + modelData.value

                Label {
                    text: figure.modelData.caption
                    color: Tokens.secondary
                    font.pixelSize: Tokens.metaSize
                    Accessible.ignored: true
                }
                Row {
                    spacing: 10
                    Label {
                        text: figure.modelData.value
                        color: figure.modelData.problem ? Tokens.danger : Tokens.ink
                        font.weight: Font.DemiBold
                        font.features: ({ "tnum": 1 })
                        Accessible.ignored: true
                    }
                    // «Reintentar ahora», while a download waits for its turn to try again, or
                    // «Usar este disco».
                    LinkText {
                        anchors.verticalCenter: parent.verticalCenter
                        height: 20
                        visible: text !== ""
                        text: figure.modelData.action ?? ""
                        color: Tokens.accentText
                        font.weight: Font.DemiBold
                        onClicked: figure.modelData.disk ? root.view.useDisk() : root.view.retryWaiting()
                    }
                }
                ProgressBar {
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
        view.setNotify(notify)
        view.setAutoDownload(downloads)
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

    ActionMenu {
        id: downloadMenu

        entries: [allEntry, rangeEntry, chooseEntry, activeSeparator, pauseEntry, resumeEntry, retryEntry, cancelEntry]

        MenuEntry {
            id: allEntry
            // The button leaves out what is watched.
            wanted: root.view.unwatchedMissingCount < root.view.missingCount
            text: "Descargar también los vistos (" + root.view.missingCount + ")"
            onTriggered: root.view.downloadMissing()
        }
        MenuEntry {
            id: rangeEntry
            wanted: root.view.missingCount > 1
            text: "Elegir un rango…"
            onTriggered: root.chooseRange()
        }
        MenuEntry {
            id: chooseEntry
            wanted: !root.selecting
            text: "Elegir episodios…"
            onTriggered: root.chooseEpisodes()
        }
        MenuSeparator {
            id: activeSeparator
            property bool separator: true
        }
        MenuEntry {
            id: pauseEntry
            wanted: root.view.downloadRunning
            text: "Pausar descargas"
            onTriggered: root.view.pauseSeries()
        }
        MenuEntry {
            id: resumeEntry
            wanted: root.view.downloadPaused
            text: "Reanudar descargas"
            onTriggered: root.view.resumeSeries()
        }
        MenuEntry {
            id: retryEntry
            wanted: root.view.failedCount > 0
            text: "Reintentar fallidos (" + root.view.failedCount + ")"
            onTriggered: root.view.retryFailed()
        }
        MenuEntry {
            id: cancelEntry
            wanted: root.view.hasDownloads
            text: "Cancelar descargas"
            onTriggered: root.view.cancelSeries(false)
        }
    }

    // What the buttons do not do, by kind: watching, downloading, the rest, and what removes
    // things, last and apart. The series' downloads are here only while no button has them.
    ActionMenu {
        id: moreMenu

        // Looked for when the menu opens: the folder appears with the first download.
        property bool folderExists: false

        entries: [watchedEntry, unwatchedEntry, positionEntry, laterEntry, favoriteEntry,
                  downloadsSeparator, watchedAgainEntry, automaticEntry, pauseAllEntry, resumeAllEntry, retryAllEntry,
                  otherSeparator, folderEntry, trailerEntry, sourceEntry, linkEntry, titleEntry,
                  removalSeparator, cancelAllEntry, trashWatchedEntry, trashFilmEntry, removeEntry]

        MenuEntry {
            id: watchedEntry
            wanted: root.view.watchedProgress < 1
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
            ticks: true
            on: root.view.watchLater
            text: "Ver más tarde"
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
        // Seen to the end, no button downloads: here it is, for having them again.
        MenuEntry {
            id: watchedAgainEntry
            wanted: !root.splits && !root.view.single && root.view.missingCount > 0
            text: "Descargar vistos (" + root.view.missingCount + ")"
            onTriggered: root.view.downloadMissing()
        }
        MenuEntry {
            id: automaticEntry
            wanted: !root.view.single
            text: "Avisos y descargas…"
            onTriggered: root.editSettings()
        }
        MenuEntry {
            id: pauseAllEntry
            wanted: !root.splits && !root.view.single && root.view.downloadRunning
                    && root.action !== AnimeView.PauseAll
            text: "Pausar descargas"
            onTriggered: root.view.pauseSeries()
        }
        MenuEntry {
            id: resumeAllEntry
            wanted: !root.splits && !root.view.single && root.view.downloadPaused
                    && root.action !== AnimeView.ResumeAll
            text: "Reanudar descargas"
            onTriggered: root.view.resumeSeries()
        }
        MenuEntry {
            id: retryAllEntry
            wanted: !root.splits && !root.view.single && root.view.failedCount > 0
                    && root.action !== AnimeView.Failed
            text: "Reintentar fallidos (" + root.view.failedCount + ")"
            onTriggered: root.view.retryFailed()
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
            wanted: !root.splits && root.view.hasDownloads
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
