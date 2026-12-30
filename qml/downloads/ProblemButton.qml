import QtQuick
import AnimeHub
import AnimeHub.Controls

// The way out of what holds a series back: the action of its first problem (DownloadsView::fixProblem).
Button {
    id: root

    required property DownloadsView downloads
    property string slug
    property string title
    property string problem // DownloadProblem::action
    property string actionText
    // What is pressed was not meant for this series.
    property bool deaf: false

    wanted: problem !== ""
    text: actionText
    icon.source: Theme.source(({ retry: Theme.icon.retry, wait: Theme.icon.retry,
                                 remove: Theme.icon.cancel })[problem] ?? "")
    icon.width: 14
    icon.height: 14
    Accessible.name: text + ", " + title
    onClicked: {
        if (!deaf)
            downloads.fixProblem(slug, problem)
    }
}
