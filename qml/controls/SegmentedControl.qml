import QtQuick
import QtQuick.Layouts

// The track its SegmentButtons share. `Accessible.name` says what they choose. `onArt`, over a picture.
Rectangle {
    id: track

    property bool onArt: false
    default property alias segments: row.data

    implicitWidth: row.implicitWidth + 6
    implicitHeight: row.implicitHeight + 6
    radius: height / 2
    color: onArt ? Tokens.onArtTrack : Tokens.layer(0.07)
    border.width: Tokens.outline
    border.color: Tokens.outlineOf(enabled)
    Accessible.role: Accessible.Grouping

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 3
        spacing: 3
    }
}
