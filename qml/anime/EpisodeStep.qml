import QtQuick
import AnimeHub

// The one thing an episode's state calls for, by the names of PlayDisc: what its download needs
// first, else watching it or downloading it.
QtObject {
    id: root

    required property AnimeView view
    required property real number
    required property bool hasFile
    required property string downloadState

    readonly property string kind: downloadState === "" ? (hasFile ? "play" : "download")
                                   : downloadState === "later" ? "start"
                                   : downloadState === "paused" ? "resume"
                                   : downloadState === "failed" ? "retry" : "pause"

    // «Ver episodio 3», «Pausar la descarga del episodio 3».
    function nameFor(label) {
        const episode = label.toLowerCase()
        return ({ play: "Ver " + episode, download: Theme.downloadLabel(episode), start: "Descargar " + episode,
                  pause: "Pausar la descarga del " + episode, resume: "Reanudar la descarga del " + episode,
                  retry: "Reintentar la descarga del " + episode })[kind]
    }

    function act() {
        switch (kind) {
        case "play":
            view.play(number)
            break
        case "download":
        case "start":
            view.download(number)
            break
        case "pause":
            view.pauseDownload(number)
            break
        case "resume":
            view.resumeDownload(number)
            break
        case "retry":
            view.retryDownload(number)
            break
        }
    }
}
