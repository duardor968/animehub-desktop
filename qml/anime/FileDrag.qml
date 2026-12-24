import QtQuick
import AnimeHub
import AnimeHub.Controls

// Drags files out of the window: to the Explorer, a pen drive or any app that takes them. It goes
// straight inside the control that stands for them, whose clicks stay as they are: on an item over
// it, it would take them.
DragHandler {
    id: root

    // There is something to take.
    property bool ready: false
    // Asked when a drag starts: the files that go.
    property var files: () => []
    // The system keeps the release of a drag for itself: starting over lets go of the handler.
    property bool resting: false

    enabled: ready && !resting
    target: null
    dragThreshold: 8
    grabPermissions: PointerHandler.CanTakeOverFromAnything
    onActiveChanged: {
        const taken = active ? files() : []
        if (taken.length === 0)
            return
        const item = parent
        item.Drag.dragType = Drag.Automatic
        // Only a copy: the library keeps its own.
        item.Drag.supportedActions = Qt.CopyAction
        item.Drag.proposedAction = Qt.CopyAction
        item.Drag.imageSourceSize = Qt.size(48, 48)
        item.Drag.imageSource = Theme.source(Theme.icon.video) + "?color=" + String(Tokens.accent).slice(1)
        item.Drag.hotSpot = Qt.point(-10, -10)
        item.Drag.mimeData = { "text/uri-list": taken.map(file => String(file)).join("\r\n") }
        // The system's drag runs until the drop, wherever it is, and then puts this back.
        item.Drag.active = true
    }

    readonly property Connections finish: Connections {
        target: root.parent?.Drag ?? null
        function onDragFinished() {
            root.resting = true
            Qt.callLater(() => root.resting = false)
        }
    }
}
