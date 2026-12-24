import QtQuick
import AnimeHub
import AnimeHub.Controls

// A short outcome at the bottom of the window ("12 episodios en cola"), with an optional action
// such as "Deshacer". It stays above the dialogs, and while the pointer is on it.
Item {
    id: root

    function show(text, problem, actionText, action) {
        label.text = text
        root.problem = Boolean(problem)
        root.actionText = actionText || ""
        root.action = action || null
        shown = true
        timer.restart()
        if (text !== "")
            root.Accessible.announce(text, root.problem ? Accessible.AnnouncementPoliteness.Assertive
                                                        : Accessible.AnnouncementPoliteness.Polite)
    }

    property bool shown: false
    property bool problem: false
    property string actionText
    property var action: null
    // Clear of the bars at the foot of the window; whoever owns them says so.
    property real bottomInset: 24
    readonly property bool acting: actionText !== ""

    function hide() {
        shown = false
        action = null
    }

    parent: Overlay.overlay
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: parent ? parent.height - height - bottomInset : 0
    z: 200
    width: row.implicitWidth + 18 + (acting ? 8 : 18)
    height: Math.max(44, row.implicitHeight + (acting ? 12 : 22))
    opacity: shown ? 1 : 0
    visible: opacity > 0
    enabled: shown
    Behavior on opacity { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    Accessible.role: Accessible.AlertMessage
    Accessible.name: label.text

    Surface { anchors.fill: parent }

    Row {
        id: row
        x: 18
        anchors.verticalCenter: parent.verticalCenter
        spacing: 12

        Glyph {
            visible: root.problem
            glyph: Theme.icon.warning
            color: Tokens.danger
            anchors.verticalCenter: parent.verticalCenter
        }
        Label {
            id: label
            width: Math.min(implicitWidth, root.parent ? Math.max(120, root.parent.width - 240) : 600)
            wrapMode: Text.Wrap
            anchors.verticalCenter: parent.verticalCenter
            Accessible.ignored: true
        }
        Button {
            visible: root.acting
            text: root.actionText
            anchors.verticalCenter: parent.verticalCenter
            onClicked: {
                const action = root.action
                root.hide()
                if (action)
                    action()
            }
        }
    }

    HoverHandler { id: hover }
    Timer {
        id: timer
        // Long enough to reach an action.
        interval: root.acting ? 8000 : root.problem ? 6000 : 3500
        onTriggered: hover.hovered ? restart() : root.hide()
    }
}
