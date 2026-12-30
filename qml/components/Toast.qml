import QtQuick
import AnimeHub
import AnimeHub.Controls

// A short outcome at the bottom of the window ("12 episodios en cola"), with an optional action
// such as "Deshacer" and, before it, the way out of what it says that waits ("Reanudar cola"). It
// stays above the dialogs, and while the pointer is on it. The keyboard goes back from its actions to
// whoever had it.
Item {
    id: root

    // One that stays until something else is said: what waits.
    function stay(text, problem, actionText, action) {
        show(text, problem, actionText, action)
        staying = true
        timer.stop()
    }
    function show(text, problem, actionText, action, wayOutText, wayOut) {
        staying = false
        if (act.button.activeFocus && !actionText || out.button.activeFocus && !wayOutText)
            giveBack()
        label.text = text
        root.problem = Boolean(problem)
        root.actionText = actionText || ""
        root.action = action || null
        root.wayOutText = wayOutText || ""
        root.wayOut = wayOut || null
        shown = true
        timer.restart()
        if (text !== "")
            root.Accessible.announce(text, root.problem ? Accessible.AnnouncementPoliteness.Assertive
                                                        : Accessible.AnnouncementPoliteness.Polite)
    }

    property bool shown: false
    property bool staying: false
    readonly property alias text: label.text
    property bool problem: false
    property string actionText
    property var action: null
    property string wayOutText
    property var wayOut: null
    // Clear of the bars at the foot of the window; whoever owns them says so.
    property real bottomInset: 24
    readonly property bool undoable: shown && actionText === "Deshacer"
    readonly property bool acting: actionText !== "" || wayOutText !== ""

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
        if (focused === act.button || focused === out.button) {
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
        if (act.button.activeFocus || out.button.activeFocus)
            giveBack()
        shown = false
        staying = false
        action = null
        wayOut = null
    }
    function take(action) {
        hide()
        action?.()
    }

    // It has another place: it shows up there, instead of crossing the window.
    function reappear() {
        if (shown)
            arrival.restart()
    }
    onShownChanged: arrival.stop()
    NumberAnimation {
        id: arrival
        target: root
        property: "opacity"
        from: 0.01 // never out of sight: it may have the keyboard
        to: 1
        duration: Tokens.medium
        easing.type: Easing.OutCubic
    }

    parent: Overlay.overlay
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: parent ? parent.height - height - bottomInset : 0
    z: 200
    width: row.implicitWidth + 18 + (acting ? 14 + offers.width : 18)
    height: Math.max(Tokens.controlHeight, row.implicitHeight + 22)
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
            readonly property real room: (root.parent?.width ?? 840) - 240 - (out.visible ? out.width : 0)
            width: Math.min(implicitWidth, Math.max(120, Math.min(room, 720)))
            wrapMode: Text.Wrap
            anchors.verticalCenter: parent.verticalCenter
            Accessible.ignored: true
        }
    }
    Row {
        id: offers
        anchors.right: parent.right
        height: parent.height

        NoticeAction {
            id: out
            height: parent.height
            roundEnd: !act.visible
            text: root.wayOutText
            button.objectName: "noticeWayOut"
            onClicked: root.take(root.wayOut)
        }
        NoticeAction {
            id: act
            height: parent.height
            text: root.actionText
            button.objectName: "noticeAction"
            button.hint: root.undoable ? "Deshacer (Ctrl+Z)" : ""
            onClicked: root.take(root.action)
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
