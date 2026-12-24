import QtQuick
import AnimeHub
import AnimeHub.Controls

// A short outcome at the bottom of the window ("12 episodios en cola"), with an optional action
// such as "Deshacer". It stays above the dialogs, and while the pointer is on it. The keyboard goes
// back from its action to whoever had it.
Item {
    id: root

    function show(text, problem, actionText, action) {
        if (!actionText && act.activeFocus)
            giveBack()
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

    // Nobody that had the keyboard is there to take it back.
    signal yielded()

    // Who has the keyboard but for the notice, and then the stops of Tab around it up to its list:
    // rows come and go.
    property var holders: []
    // Those from before a dialog that took it from the notice: closed, it gives it back to the
    // notice, which may be gone by then.
    property var behind: null
    property Item dialog: null
    property bool held: false
    readonly property Item focused: Window.activeFocusItem
    onFocusedChanged: {
        if (focused === act) {
            holders = behind ?? holders
            behind = null
            held = true
        } else if (!isNowhere(focused)) {
            const layer = layerOf(focused)
            if (!layer) {
                behind = null
            } else if (held && layer !== layerOf(holders[0])) {
                behind = holders
                dialog = layer
            }
            held = false
            const stops = [focused]
            for (let outer = focused.parent; outer; outer = outer.parent) {
                if (outer.activeFocusOnTab || outer instanceof Flickable)
                    stops.push(outer)
                if (outer instanceof Flickable)
                    break
            }
            holders = stops
        }
    }
    // The window's own root has it when nothing does.
    function isNowhere(item) { return !item?.parent || item === Overlay.overlay || !item.visible || !item.enabled }
    // The dialog or menu it is in, if any.
    function layerOf(item) {
        while (item && item.parent !== Overlay.overlay)
            item = item.parent
        return item ?? null
    }
    // Once it is out of sight, not while it leaves: only then does it give anything back.
    Connections {
        target: root.dialog
        function onParentChanged() { Qt.callLater(root.recover) }
        function onVisibleChanged() { Qt.callLater(root.recover) }
    }
    function recover() {
        if (behind && !(dialog?.parent && dialog.visible) && isNowhere(focused)) {
            holders = behind
            behind = null
            giveBack()
        }
    }
    function giveBack() {
        const to = holders.find(item => item?.visible && item.enabled)
        if (to)
            to.forceActiveFocus(InputModality.reason)
        else
            yielded()
    }

    function hide() {
        if (act.activeFocus)
            giveBack()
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
            id: act
            objectName: "noticeAction"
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
