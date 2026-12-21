import QtQuick
import QtQuick.Controls
import AnimeHub

// A short outcome at the bottom of the window ("12 episodios en cola"), with an
// optional action such as "Deshacer". Lives on Overlay.overlay so it stays above ModalDialogs.
Rectangle {
    id: root

    function show(text, problem, actionText, action) {
        label.text = text
        root.problem = Boolean(problem)
        root.actionText = actionText || ""
        root.action = action || null
        opacity = 1
        timer.restart()
        if (text !== "")
            root.Accessible.announce(text, root.problem ? Accessible.AnnouncementPoliteness.Assertive
                                                        : Accessible.AnnouncementPoliteness.Polite)
    }

    property bool problem: false
    property string actionText
    property var action: null
    // Bottom clearance above DownloadBar / SelectionBar; callers bind this when bars show.
    property real bottomInset: 24

    parent: Overlay.overlay
    anchors.horizontalCenter: parent ? parent.horizontalCenter : undefined
    anchors.bottom: parent ? parent.bottom : undefined
    anchors.bottomMargin: bottomInset
    z: 200
    width: Math.min(row.implicitWidth + 32, parent ? Math.max(0, parent.width - 48) : row.implicitWidth + 32)
    height: row.implicitHeight + 20
    radius: Theme.radius
    color: Theme.raised
    border.color: problem ? Theme.danger : Theme.stroke
    opacity: 0
    visible: opacity > 0
    enabled: opacity > 0.5
    Behavior on opacity { NumberAnimation { duration: 180 } }
    Accessible.role: Accessible.AlertMessage
    Accessible.name: label.text

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 10

        Glyph {
            glyph: root.problem ? Theme.icon.warning : Theme.icon.check
            color: root.problem ? Theme.danger : Theme.success
            anchors.verticalCenter: parent.verticalCenter
        }

        Label {
            id: label
            color: Theme.ink
            font.pixelSize: Theme.body
            width: Math.min(implicitWidth, root.parent ? Math.max(120, root.parent.width - 240) : 600)
            wrapMode: Text.Wrap
            anchors.verticalCenter: parent.verticalCenter
        }

        Button {
            id: actionButton
            visible: root.actionText !== ""
            enabled: root.opacity > 0.5 && root.action !== null
            flat: true
            text: root.actionText
            anchors.verticalCenter: parent.verticalCenter
            Keys.onReturnPressed: event => {
                event.accepted = true
                actionButton.click()
            }
            Keys.onEnterPressed: event => {
                event.accepted = true
                actionButton.click()
            }
            Accessible.onPressAction: actionButton.click()
            onClicked: {
                timer.stop()
                const action = root.action
                root.action = null
                root.opacity = 0
                if (action)
                    action()
            }
        }
    }

    Timer {
        id: timer
        // Long enough to reach an action.
        interval: root.actionText !== "" ? 8000 : root.problem ? 6000 : 3500
        onTriggered: {
            root.action = null
            root.opacity = 0
        }
    }
}
