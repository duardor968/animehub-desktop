import QtQuick
import AnimeHub
import AnimeHub.Controls

// How the rows of a list move when a franchise shows its works or folds them: they come, they go
// and the ones below glide to their place. Any other change of the library is there at once.
QtObject {
    id: root

    required property LibraryModel library

    property bool folding: false
    readonly property Transition add: folding ? coming : null
    readonly property Transition remove: folding ? going : null
    readonly property Transition displaced: folding ? sliding : null

    readonly property Transition coming: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.medium }
    }
    readonly property Transition going: Transition {
        NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast }
    }
    readonly property Transition sliding: Transition {
        NumberAnimation { property: "y"; duration: Tokens.medium; easing.type: Easing.OutCubic }
        // One that was still coming when it is moved again.
        NumberAnimation { property: "opacity"; to: 1; duration: Tokens.medium }
    }
    readonly property Timer folded: Timer {
        interval: Tokens.medium + 60
        onTriggered: root.folding = false
    }
    readonly property Connections folds: Connections {
        target: root.library
        function onAboutToFold() {
            root.folding = true
            root.folded.restart()
        }
    }
}
