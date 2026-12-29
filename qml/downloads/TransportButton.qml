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
    // As wide whichever it says, for what goes beside it to stay in its place.
    property bool steady: false
    readonly property real widest: Math.ceil(Math.max(letters.advanceWidth("Pausar"), letters.advanceWidth("Reanudar")))

    wanted: pauses || resumes
    margin: (flat ? 14 : 18) + (steady ? Math.max(0, widest - Math.ceil(letters.advanceWidth(text))) / 2 : 0)
    text: pauses ? "Pausar" : "Reanudar"
    icon.source: Theme.source(pauses ? Theme.icon.pause : Theme.icon.play)
    icon.width: 14
    icon.height: 14
    Accessible.name: text + ", " + title
    onClicked: pauses ? downloads.pauseSeries(slug) : downloads.resumeSeries(slug)

    FontMetrics { id: letters; font: root.font }
}
