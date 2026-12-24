pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// One episode in a row: its still, its name, when it came out and where it stands, the one action
// that calls for, by its name, and its menu. A scope with its controls side by side: the row itself
// is a button under them, never around them.
FocusScope {
    id: row

    required property AnimeView view
    required property EpisodeMenu menu
    // Where it is drawn: a list lays its rows from edge to edge.
    property real margin: 0
    property real span: width
    // The page is choosing episodes: the whole row chooses.
    property bool selecting: false

    required property int index
    required property real number
    required property string label
    required property string title
    required property string date
    required property string standing
    required property url imageUrl
    required property int watchState
    required property real progress
    required property bool fresh
    required property bool hasFile
    required property string downloadState
    required property real downloadProgress
    required property bool selected
    required property bool first

    readonly property bool compact: span < 560
    readonly property bool watched: watchState === 2
    readonly property bool failed: downloadState === "failed"
    readonly property bool lit: hover.hovered || (rowButton.activeFocus && InputModality.keyboard)
    readonly property string name: label + (title !== "" ? " · " + title : "")
    readonly property EpisodeStep step: EpisodeStep {
        view: row.view
        number: row.number
        hasFile: row.hasFile
        downloadState: row.downloadState
    }

    function enter(reason) { rowButton.forceActiveFocus(reason) }

    function choose(extend) { view.episodes.toggle(number, extend) }
    // A press on the row does what its state calls for, except stopping what is under way.
    function press() {
        if (selecting)
            choose(false)
        else if (step.kind !== "pause")
            step.act()
    }

    height: 88
    Keys.onMenuPressed: menu.show(row, more)

    Item {
        x: row.margin
        width: row.span
        height: row.height

        HoverHandler { id: hover }

        AbstractButton {
            id: rowButton
            anchors.fill: parent
            focus: true
            focusPolicy: Qt.StrongFocus
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.name, row.fresh ? "nuevo" : "", row.date, row.standing, row.selected ? "seleccionado" : ""]
                             .filter(part => part !== "").join(", ")
            Accessible.description: row.selecting ? "" : row.step.nameFor(row.label)
            Accessible.onPressAction: click()
            ToolTip.visible: row.lit && !stepButton.hovered && !more.hovered && (nameLabel.truncated || line.truncated)
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: row.name + "\n" + line.text
            onClicked: row.press()
            Keys.onReturnPressed: row.press()
            Keys.onEnterPressed: row.press()
            // The space bar marks the episode, as its corner does; with Mayús, all up to it.
            Keys.onSpacePressed: event => row.choose(event.modifiers & Qt.ShiftModifier)

            background: Rectangle {
                radius: Tokens.fieldRadius
                color: row.selected ? Qt.alpha(Tokens.accent, hover.hovered ? 0.14 : 0.09)
                       : Tokens.layer(rowButton.down ? 0.035 : hover.hovered ? 0.06 : 0)
                Behavior on color { ColorAnimation { duration: Tokens.fast } }

                FocusRing { target: rowButton; radiusInside: Tokens.fieldRadius; inset: true }
            }

            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: {
                    rowButton.forceActiveFocus(Qt.MouseFocusReason)
                    row.menu.show(row, null)
                }
            }
            FileDrag {
                ready: row.hasFile
                files: () => row.view.episodes.files(row.number)
            }
        }

        Item {
            id: still
            x: 8
            anchors.verticalCenter: parent.verticalCenter
            width: 128
            height: 72

            Picture {
                anchors.fill: parent
                radius: 8
                source: row.imageUrl
                shade: row.lit || !Tokens.dark ? 0 : Tokens.restShade
                opacity: row.watched ? 0.55 : 1
            }
            EdgeProgress {
                anchors.fill: parent
                visible: row.progress > 0
                radius: 8
                value: row.progress
                Accessible.name: row.standing
            }
            Rectangle {
                anchors.fill: parent
                visible: row.selected
                radius: 8
                color: "transparent"
                border.width: 2
                border.color: Tokens.accent
            }
            SelectionMark {
                anchors.top: parent.top
                anchors.right: parent.right
                size: 30
                radius: 8
                checked: row.selected
                selecting: row.selecting
                rowHovered: row.lit
                Accessible.name: "Seleccionar " + row.label.toLowerCase()
                // The row takes the focus, so that Esc and the space bar reach the page from here.
                onChosen: extend => {
                    rowButton.forceActiveFocus(Qt.MouseFocusReason)
                    row.choose(extend)
                }
            }
        }

        Column {
            anchors.left: still.right
            anchors.leftMargin: 16
            anchors.right: row.selecting ? parent.right : stepButton.left
            anchors.rightMargin: row.compact ? 4 : 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 5

            Row {
                width: parent.width
                spacing: 8

                Label {
                    id: nameLabel
                    width: Math.min(implicitWidth, parent.width - (badge.visible ? badge.width + 8 : 0))
                    text: row.name
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: row.watched ? Tokens.secondary : Tokens.ink
                    font.weight: Font.DemiBold
                    Accessible.ignored: true
                }
                NewBadge {
                    id: badge
                    visible: row.fresh
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
            Row {
                width: parent.width
                spacing: 6

                Glyph {
                    id: tick
                    visible: row.watched && !row.compact
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: Theme.icon.check
                    size: 12
                    color: Tokens.success
                }
                Label {
                    id: line
                    width: Math.min(implicitWidth, parent.width - (tick.visible ? 18 : 0))
                    text: (row.date !== "" ? row.date + " · " : "") + row.standing
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: row.failed ? Tokens.danger : Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    font.features: ({ "tnum": 1 })
                    Accessible.ignored: true
                }
            }
            ProgressBar {
                visible: row.downloadState === "resolving" || (row.downloadState !== "" && row.downloadProgress > 0)
                width: Math.min(parent.width, 240)
                value: row.downloadProgress
                indeterminate: row.downloadState === "resolving"
                tone: row.failed ? Tokens.danger : row.downloadState === "paused" ? Tokens.warning : Tokens.accent
                Accessible.name: row.standing
            }
        }

        Button {
            id: stepButton
            anchors.right: more.left
            anchors.rightMargin: 2
            anchors.verticalCenter: parent.verticalCenter
            visible: !row.selecting
            flat: true
            display: row.compact ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
            text: ({ play: "Ver", download: "Descargar", pause: "Pausar", resume: "Reanudar", retry: "Reintentar" })[row.step.kind]
            // The triangle is for watching: a download goes on with its own arrow.
            icon.source: Theme.source(({ play: Theme.icon.play, download: Theme.icon.download, pause: Theme.icon.pause,
                                         resume: Theme.icon.download, retry: Theme.icon.retry })[row.step.kind])
            icon.width: 14
            icon.height: 14
            Accessible.name: row.step.nameFor(row.label)
            ToolTip.visible: row.compact && hovered
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text
            onClicked: row.step.act()
        }
        ToolButton {
            id: more
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            visible: !row.selecting
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Opciones de " + row.label.toLowerCase()
            Accessible.role: Accessible.ButtonMenu
            ToolTip.text: "Más opciones"
            onClicked: row.menu.show(row, more)
        }
    }
}
