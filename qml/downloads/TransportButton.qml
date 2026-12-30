import QtQuick
import AnimeHub
import AnimeHub.Controls

// Pauses a series or lets it go on. As wide whichever it says, for what goes beside it to stay in its
// place.
Button {
    id: root

    required property DownloadsView downloads
    property string slug
    property string title
    property bool pauses
    property bool resumes
    // What is pressed was not meant for this series.
    property bool deaf: false
    // The widest text of those that take turns in its place.
    property real place: Math.ceil(Math.max(pausing.implicitWidth, resuming.implicitWidth))

    wanted: pauses || resumes
    readonly property real spare: Math.max(0, place - Math.ceil((pauses ? pausing : resuming).implicitWidth))
    // In a row its text ends where those of the others do.
    margin: flat ? 14 : 18 + spare / 2
    leftPadding: horizontalPadding + (flat ? spare : 0)
    text: pauses ? "Pausar" : "Reanudar"
    icon.source: Theme.source(pauses ? Theme.icon.pause : Theme.icon.play)
    icon.width: 14
    icon.height: 14
    Accessible.name: text + ", " + title
    onClicked: {
        if (deaf)
            return
        if (pauses)
            downloads.pauseSeries(slug)
        else
            downloads.resumeSeries(slug)
    }

    component Measure: Text { visible: false; font: root.font }
    Measure { id: pausing; text: "Pausar" }
    Measure { id: resuming; text: "Reanudar" }
}
