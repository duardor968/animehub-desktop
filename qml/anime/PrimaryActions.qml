import QtQuick
import AnimeHub
import AnimeHub.Controls

// Dual-role primary controls for an anime page:
// - When 0 episodes are on disk (idle or downloading an individual episode), the primary accent
//   control stays global as one SplitButton ("Descargar todo (N) | ▾" or
//   "Descargar restantes (N) | ▾"), never mutating into a single-episode pause action.
// - When the next episode is on disk and others remain missing, primary plays/continues it while a
//   secondary neutral SplitButton offers the remaining batch (compacting to "↓ (N) | ▾" on narrow
//   windows so trailing toolbar icons never clip).
Row {
    id: root

    required property AnimeView view
    // Episodes are being chosen: the selection's bar holds the blue action, and this one steps
    // back.
    property bool selecting: false
    // Narrow ActionBar (< 760 px): compact the secondary batch SplitButton to "↓ (N) | ▾".
    property bool compact: false

    signal chooseRange()
    signal chooseEpisodes()

    readonly property int action: view.primaryAction
    readonly property bool mainIsAll: !view.single && action === AnimeView.DownloadAll
                                      && view.unwatchedMissingCount > 0
    readonly property bool offersAll: view.showSecondaryDownload

    // Not known yet (the anime or its episodes still load): the button holds its place, disabled,
    // so the bar does not change shape when it is. Waiting for the next airing is told by a
    // figure, not by a button that cannot be pressed; with no episodes there is nothing to press.
    readonly property bool pending: action === AnimeView.None
                                    && (!view.loaded || view.refreshing)
    // A failed load is not on its way: the page says why beside its own retry.
    visible: (pending && view.problem === "")
             || (action !== AnimeView.None && action !== AnimeView.Upcoming)
    height: Tokens.controlHeight
    spacing: 8

    SplitButton {
        id: primarySplit
        visible: root.mainIsAll
        enabled: !root.pending && root.view.primaryEnabled
        height: parent.height
        highlighted: !root.selecting && enabled
        text: root.view.primaryText
        iconSource: Theme.source(Theme.icon.download)
        hint: root.view.primaryHint
        menu: downloadMenu
        menuText: "Elegir qué descargar"
        onClicked: root.view.primary()
        onMenuRequested: downloadMenu.rebuild()
    }

    Button {
        id: main
        readonly property bool transferring: root.action === AnimeView.Downloading
                                             || root.action === AnimeView.Paused
                                             || root.action === AnimeView.PauseAll
                                             || root.action === AnimeView.ResumeAll
        visible: !root.mainIsAll
        // It steps back too when nothing of the anime waits to be watched.
        highlighted: !root.selecting && !root.view.primaryQuiet
        enabled: !root.pending && root.view.primaryEnabled
        height: parent.height
        text: root.pending ? "Cargando…" : mainText.elidedText
        icon.source: Theme.source(!enabled ? Theme.icon.clock : ({
            [AnimeView.Play]: Theme.icon.play,
            [AnimeView.Rewatch]: Theme.icon.play,
            [AnimeView.NextSeason]: Theme.icon.play,
            [AnimeView.Download]: Theme.icon.download,
            [AnimeView.DownloadAll]: Theme.icon.download,
            [AnimeView.PauseAll]: Theme.icon.pause,
            [AnimeView.ResumeAll]: Theme.icon.download,
            [AnimeView.Queued]: Theme.icon.pause,
            [AnimeView.Downloading]: Theme.icon.pause,
            // Play is for watching: resuming a download keeps the download glyph.
            [AnimeView.Paused]: Theme.icon.download,
            [AnimeView.Failed]: Theme.icon.retry
        })[root.action] ?? Theme.icon.play)
        readonly property string hint: mainText.elidedText !== root.view.primaryText
                                       ? root.view.primaryText : root.view.primaryHint
        ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && hint !== ""
        ToolTip.delay: Theme.tooltipDelay
        ToolTip.timeout: Theme.tooltipTimeout
        ToolTip.text: hint
        Accessible.name: root.pending ? text : root.view.primaryText
        Accessible.description: root.view.primaryHint
        onClicked: root.view.primary()

        // "Seguir con" and a title of any length.
        TextMetrics {
            id: mainText
            text: root.view.primaryText
            font: main.font
            elide: Text.ElideRight
            elideWidth: root.compact ? 220 : 340
        }

        ProgressBar {
            visible: main.transferring && root.view.primaryProgress > 0
            x: 10
            y: main.height - 6
            width: main.width - 20
            value: root.view.primaryProgress
            tone: main.highlighted ? Tokens.accentInk : Tokens.accent
            Accessible.ignored: true
        }
    }

    // A film or a series seen, beside what follows it.
    Button {
        visible: root.view.canRewatch
        height: parent.height
        text: "Volver a ver"
        onClicked: root.view.rewatch()
    }

    // Secondary batch download SplitButton when primary plays/continues an episode on disk while
    // other episodes remain unqueued. Compacts to "↓ (N) | ▾" on narrow panes.
    SplitButton {
        id: secondarySplit
        visible: root.offersAll
        height: parent.height
        text: root.compact ? "(" + root.view.unwatchedMissingCount + ")" : root.view.batchDownloadText
        iconSource: Theme.source(Theme.icon.download)
        actionName: root.view.batchDownloadText
        hint: root.view.batchDownloadText + ": " + root.view.unwatchedMissingText
        menu: downloadMenu
        menuText: "Elegir qué descargar"
        onClicked: root.view.downloadUnwatched()
        onMenuRequested: downloadMenu.rebuild()
    }

    ActionMenu {
        id: downloadMenu

        entries: [watchedEntry, rangeEntry, chooseEntry,
                  activeSep, pauseEntry, resumeEntry, retryEntry, cancelEntry]

        MenuEntry {
            id: watchedEntry
            // The button leaves out what is watched.
            wanted: root.view.unwatchedMissingCount < root.view.missingCount
            text: "Descargar también los vistos (" + root.view.missingCount + ")"
            onTriggered: root.view.downloadMissing()
        }
        MenuEntry {
            id: rangeEntry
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
            id: activeSep
            property bool separator: true
        }
        MenuEntry {
            id: pauseEntry
            wanted: root.view.downloadRunning && root.action !== AnimeView.PauseAll
            text: "Pausar descargas"
            onTriggered: root.view.pauseSeries()
        }
        MenuEntry {
            id: resumeEntry
            wanted: root.view.downloadPaused && root.action !== AnimeView.ResumeAll
            text: "Reanudar descargas"
            onTriggered: root.view.resumeSeries()
        }
        MenuEntry {
            id: retryEntry
            wanted: root.view.failedCount > 0 && root.action !== AnimeView.Failed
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
}
