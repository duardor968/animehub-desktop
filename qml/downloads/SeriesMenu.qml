import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with a series of Descargas, in line or finished: only what applies.
ActionMenu {
    id: root

    required property DownloadsView downloads
    // Of the series it was opened for, as it was then.
    property string slug
    property string name
    property bool finished
    property var series: ({})
    property bool chosen
    readonly property int broken: series.broken ?? 0

    signal animeRequested(string slug)
    signal chooseRequested(string slug)
    signal cancelRequested(string slug, string name, string consequence, int count)
    signal removeRequested(string slug, string name, int files, string diskText)

    // `row` has the roles of DownloadSeriesModel; without an anchor, at the pointer.
    function showFor(row, anchor, done, picked) {
        slug = row.slug
        name = row.title
        finished = done
        chosen = picked
        const problems = {}
        for (const problem of row.problems)
            problems[problem.action] = problem
        series = {
            retryNow: !done && row.canRetryNow, retry: !done && row.canRetry, failed: row.failed,
            jdownloader: problems["jdownloader"]?.actionText ?? "",
            servers: problems["servers"]?.actionText ?? "",
            disk: problems["disk"]?.actionText ?? "",
            broken: problems["remove"]?.count ?? 0,
            force: !done && row.hasForceable, first: row.first, last: row.last, later: !done && downloads.canMoveToLater(row.slug),
            pause: !done && row.canPause, resume: !done && row.canResume,
            watch: done && !row.filesGone ? row.watchText : "", again: done && row.filesGone,
            folder: row.hasFolder, consequence: row.cancelText, count: row.cancelCount,
            files: row.filesOnDisk, diskText: row.diskText
        }
        if (anchor)
            show(anchor, true)
        else
            showAtPointer()
    }

    entries: [now, retry, jdownloader, servers, disk, drop, force, first, last, later, pause, resume, watch,
        again, folder, anime, choose, line, cancel, remove]

    MenuEntry {
        id: now
        wanted: root.series.retryNow === true
        text: "Reintentar ahora"
        onTriggered: root.downloads.retryWaiting(root.slug)
    }
    MenuEntry {
        id: retry
        wanted: root.series.retry === true
        text: root.series.failed === 1 ? "Reintentar" : "Reintentar fallidos"
        onTriggered: root.downloads.retryFailed(root.slug)
    }
    MenuEntry {
        id: jdownloader
        wanted: text !== ""
        text: root.series.jdownloader ?? ""
        onTriggered: root.downloads.fixProblem(root.slug, "jdownloader")
    }
    MenuEntry {
        id: servers
        wanted: text !== ""
        text: root.series.servers ?? ""
        onTriggered: root.downloads.fixProblem(root.slug, "servers")
    }
    MenuEntry {
        id: disk
        wanted: text !== ""
        text: root.series.disk ?? ""
        onTriggered: root.downloads.fixProblem(root.slug, "disk")
    }
    MenuEntry {
        id: drop
        wanted: root.broken > 0
        text: root.broken === 1 ? "Quitar 1 episodio con error" : "Quitar " + Theme.count(root.broken) + " episodios con error"
        onTriggered: root.downloads.fixProblem(root.slug, "remove")
    }
    MenuEntry {
        id: force
        wanted: root.series.force === true
        text: "Forzar descarga"
        onTriggered: root.downloads.forceSeries(root.slug)
    }
    MenuEntry {
        id: first
        wanted: !root.finished && root.series.first === false
        text: "Mover al principio"
        onTriggered: root.downloads.move(root.slug, DownloadsView.First)
    }
    MenuEntry {
        id: last
        wanted: !root.finished && root.series.last === false
        text: "Mover al final"
        onTriggered: root.downloads.move(root.slug, DownloadsView.Last)
    }
    MenuEntry {
        id: later
        wanted: root.series.later === true
        text: "Mover a Más tarde"
        onTriggered: root.downloads.moveToLater(root.slug)
    }
    MenuEntry {
        id: pause
        wanted: root.series.pause === true
        text: "Pausar"
        onTriggered: root.downloads.pauseSeries(root.slug)
    }
    MenuEntry {
        id: resume
        wanted: root.series.resume === true
        text: "Reanudar"
        onTriggered: root.downloads.resumeSeries(root.slug)
    }
    MenuEntry {
        id: watch
        wanted: text !== ""
        text: root.series.watch ?? ""
        onTriggered: root.downloads.watchNext(root.slug)
    }
    MenuEntry {
        id: again
        wanted: root.series.again === true
        text: Theme.againLabel
        onTriggered: root.downloads.downloadAgain(root.slug)
    }
    MenuEntry {
        id: folder
        wanted: root.series.folder === true
        text: "Abrir la carpeta"
        onTriggered: root.downloads.openSeriesFolder(root.slug)
    }
    MenuEntry {
        id: anime
        text: "Ver ficha"
        onTriggered: root.animeRequested(root.slug)
    }
    MenuEntry {
        id: choose
        text: root.chosen ? "Quitar de la selección" : "Seleccionar"
        onTriggered: root.chooseRequested(root.slug)
    }
    MenuSeparator {
        id: line
        property bool separator: true
    }
    MenuEntry {
        id: cancel
        wanted: !root.finished
        text: (root.series.count === 1 ? "Cancelar 1 episodio" : "Cancelar " + Theme.count(root.series.count) + " episodios")
              + (root.series.consequence ? "…" : "")
        onTriggered: root.cancelRequested(root.slug, root.name, root.series.consequence, root.series.count)
    }
    MenuEntry {
        id: remove
        wanted: root.finished
        text: root.series.files > 0 ? "Quitar…" : "Quitar de la lista"
        onTriggered: root.removeRequested(root.slug, root.name, root.series.files, root.series.diskText)
    }
}
