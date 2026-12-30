pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// An episode of the playlist: its handle, its still, whose it is and where it stands, the one
// action that calls for, by its name, and its menu. A scope with its controls side by side: the row
// itself is a button under them, never around them.
FocusScope {
    id: row

    required property int index
    required property string slug
    required property real number
    required property string title
    required property string label
    required property string detail
    required property url stillUrl
    required property real progress
    required property bool problem
    required property string action
    required property string actionText

    // Where it is drawn: a list lays its rows from edge to edge.
    property real margin: 0
    property real span: width
    // There are others to be moved among.
    property bool sortable: false
    // The one with the keyboard's stop: Tab goes through it, its button and its menu.
    property bool current: false
    // Under the pointer that carries it, over the others.
    property bool floating: false

    readonly property bool compact: span < 560
    readonly property bool lit: hover.hovered || (rowButton.activeFocus && InputModality.keyboard)
    readonly property bool hovered: hover.hovered
    readonly property alias moreButton: more
    readonly property string name: title + (label !== "" ? ", " + label : "")

    signal acted()
    // At `anchor`, or at the pointer without one.
    signal menuRequested(Item anchor)

    // What it does alone, except stopping what is under way.
    function press() {
        if (action !== "pause" && action !== "")
            acted()
    }

    height: 88
    activeFocusOnTab: current
    // Left, it is entered again by itself, not by the button that had the keyboard.
    onActiveFocusChanged: if (!activeFocus) rowButton.focus = true
    Keys.onMenuPressed: menuRequested(more)

    Item {
        x: row.margin
        width: row.span
        height: row.height

        HoverHandler { id: hover }

        AbstractButton {
            id: rowButton
            anchors.fill: parent
            focus: true
            focusPolicy: Qt.ClickFocus
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.title, row.label, row.detail].filter(part => part !== "").join(", ")
            Accessible.description: [row.actionText, row.sortable ? "Alt+↑ y Alt+↓ para moverlo" : ""]
                                    .filter(part => part !== "").join(". ")
            Accessible.onPressAction: click()
            // Under it: over the first row are the list's own actions.
            ToolTip {
                readonly property real beneath: rowButton.height + 6
                readonly property bool fits: visible && rowButton.mapToItem(null, 0, beneath + implicitHeight).y + 8 <= (row.ApplicationWindow.window?.height ?? 0)

                y: fits ? beneath : -implicitHeight - 6
                visible: row.lit && !row.floating && !stepButton.hovered && !more.hovered
                         && (titleLabel.truncated || labelLine.truncated || detailLine.truncated)
                delay: Tokens.tooltipDelay
                timeout: Tokens.tooltipTimeout
                text: [row.title, row.label, row.detail].filter(part => part !== "").join("\n")
            }
            onClicked: row.press()
            Keys.onReturnPressed: row.press()
            Keys.onEnterPressed: row.press()

            background: Rectangle {
                radius: Tokens.controlRadius
                color: row.floating ? Tokens.overlay
                       : Tokens.layer(rowButton.down ? 0.035 : hover.hovered ? 0.06 : 0)
                border.width: row.floating ? 1 : 0
                border.color: Tokens.overlayEdge
                Behavior on color { ColorAnimation { duration: Tokens.fast } }

                FocusRing { target: rowButton; radiusInside: Tokens.controlRadius; inset: true }
            }

            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: {
                    rowButton.forceActiveFocus(Qt.MouseFocusReason)
                    row.menuRequested(null)
                }
            }
        }

        Item {
            visible: row.sortable
            width: 36
            height: parent.height

            Glyph {
                anchors.centerIn: parent
                glyph: Theme.icon.grip
                size: 16
                color: row.lit || row.floating ? Tokens.ink : Tokens.muted
            }
            HoverHandler { cursorShape: row.floating ? Qt.ClosedHandCursor : Qt.OpenHandCursor }
        }

        Item {
            id: still
            x: row.sortable ? 40 : 8
            anchors.verticalCenter: parent.verticalCenter
            width: row.compact ? 96 : 128
            height: row.compact ? 54 : 72

            Picture {
                anchors.fill: parent
                radius: 8
                source: row.stillUrl
                shade: row.lit || !Tokens.dark ? 0 : Tokens.restShade
                opacity: row.action === "play" ? 1 : 0.55
            }
            EdgeProgress {
                anchors.fill: parent
                visible: row.progress > 0
                radius: 8
                value: row.progress
                tone: row.problem ? Tokens.danger : Tokens.accent
                Accessible.name: row.detail
            }
        }

        Column {
            anchors.left: still.right
            anchors.leftMargin: 16
            anchors.right: stepButton.visible ? stepButton.left : more.left
            anchors.rightMargin: row.compact ? 4 : 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            Label {
                id: titleLabel
                width: parent.width
                text: row.title
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
            Label {
                id: labelLine
                visible: text !== ""
                width: parent.width
                text: row.label
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Tokens.secondary
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
            Label {
                id: detailLine
                visible: text !== ""
                width: parent.width
                text: row.detail
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: row.problem ? Tokens.danger : Tokens.muted
                font.pixelSize: Tokens.metaSize
                font.features: ({ "tnum": 1 })
                Accessible.ignored: true
            }
        }

        Button {
            id: stepButton
            anchors.right: more.left
            anchors.rightMargin: 2
            anchors.verticalCenter: parent.verticalCenter
            visible: row.action !== ""
            flat: true
            focusPolicy: row.current ? Qt.TabFocus : Qt.NoFocus
            display: row.compact ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
            text: row.actionText
            // The triangle is for watching: a download goes on with its own arrow.
            icon.source: Theme.source(({ play: Theme.icon.play, pause: Theme.icon.pause,
                                         retry: Theme.icon.retry })[row.action] ?? Theme.icon.download)
            icon.width: 14
            icon.height: 14
            Accessible.name: text + ", " + row.name
            Keys.onBacktabPressed: rowButton.forceActiveFocus(Qt.BacktabFocusReason)
            ToolTip.visible: row.compact && hovered
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text
            onClicked: row.acted()
        }
        ToolButton {
            id: more
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            focusPolicy: row.current ? Qt.TabFocus : Qt.NoFocus
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Opciones de " + row.name
            Accessible.role: Accessible.ButtonMenu
            ToolTip.text: "Más opciones"
            Keys.onBacktabPressed: (stepButton.visible ? stepButton : rowButton).forceActiveFocus(Qt.BacktabFocusReason)
            onClicked: row.menuRequested(more)
        }
    }
}
