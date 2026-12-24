import QtQuick
import AnimeHub
import AnimeHub.Controls

// What a page is about and what to do with it, kept under the window's tabs while the header that
// says it is out of sight: a page is long, and its main action is always at hand. The page says
// when (`shown`), and has its list count it as covered: `pinnedTop: y + reach`.
//
//     PinnedBar {
//         y: Tokens.topBarHeight
//         shown: …                       // the header's own actions have gone under it
//         title: …; posterUrl: …
//         margin: page.side; span: page.contentWidth
//         actions: Component { … }       // the main one, with its arrow, and «⋯»
//         onYielded: reason => …            // it goes with the keyboard in it: who takes it
//     }
//
// Declared before the page's list, Tab goes through it first; it goes over it by itself.
Item {
    id: root

    property bool shown: false
    property string title
    property url posterUrl
    // Where its content is, in the page's column.
    property real margin: 0
    property real span: width - 2 * margin
    // Made the first time it is needed, and kept.
    property Component actions
    readonly property Item actionsItem: loader.item as Item
    // How much of the page it covers now.
    readonly property real reach: shown ? height : 0

    signal yielded(int reason)

    onShownChanged: {
        if (shown)
            loader.active = true
        else if (scope.activeFocus)
            yielded(InputModality.reason) // before it is disabled, which would drop the keyboard
        enabled = shown
    }

    z: 1
    width: parent?.width ?? 0
    height: 64
    opacity: shown ? 1 : 0
    visible: opacity > 0
    enabled: false
    Accessible.role: Accessible.ToolBar
    Accessible.name: title
    Behavior on opacity { NumberAnimation { duration: Tokens.fast } }

    // Solid, and up to the window's top: whatever the art, what is under it does not show through.
    Rectangle {
        y: -root.y
        width: parent.width
        height: root.y + root.height
        color: Tokens.canvas

        // What scrolls by under it is not there for the pointer.
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.AllButtons
            onWheel: wheel => wheel.accepted = false
        }
    }
    Rectangle {
        x: root.margin
        anchors.bottom: parent.bottom
        width: root.span
        height: 1
        color: Tokens.hairline
    }

    FocusScope {
        id: scope
        x: root.margin
        width: root.span
        height: parent.height - 1

        Picture {
            id: poster
            anchors.verticalCenter: parent.verticalCenter
            width: 32
            height: 46
            radius: 4
            source: root.posterUrl
        }
        Label {
            id: name
            anchors.left: poster.right
            anchors.leftMargin: 12
            anchors.right: loader.left
            anchors.rightMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            text: root.title
            textFormat: Text.PlainText
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            // Said by the bar.
            Accessible.ignored: true

            HoverHandler { id: over }
            ToolTip.visible: over.hovered && name.truncated
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: root.title
        }
        Loader {
            id: loader
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            active: false
            sourceComponent: root.actions
        }
    }
}
