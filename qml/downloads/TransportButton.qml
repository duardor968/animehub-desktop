import QtQuick
import AnimeHub
import AnimeHub.Controls

// Pauses a series or lets it go on.
Button {
    id: root

    required property DownloadsView downloads
    property string slug
    property string title
    property bool pauses
    property bool resumes

    visible: pauses || resumes
    text: pauses ? "Pausar" : "Reanudar"
    icon.source: Theme.source(pauses ? Theme.icon.pause : Theme.icon.download)
    icon.width: 14
    icon.height: 14
    Accessible.name: text + ", " + title
    onClicked: pauses ? downloads.pauseSeries(slug) : downloads.resumeSeries(slug)
}
