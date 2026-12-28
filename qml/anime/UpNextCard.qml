pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// One of the next episodes, as a card: its still with the disc that does what applies to it, its
// name with the «⋯» of its menu, and where it stands. EpisodeCard with a menu and files to drag.
Card {
    id: root

    required property AnimeView view
    required property EpisodeMenu menu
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
    required property bool hasFile
    required property string downloadState
    required property real downloadProgress
    required property bool selected
    required property bool first
    required fresh

    readonly property bool watched: watchState === 2
    readonly property bool failed: downloadState === "failed"
    readonly property bool pointed: hovered || disc.hovered || mark.hovered || more.hovered
    readonly property bool lit: pointed || focusShown
    readonly property EpisodeStep step: EpisodeStep {
        view: root.view
        number: root.number
        hasFile: root.hasFile
        downloadState: root.downloadState
    }

    text: label + (title !== "" ? " · " + title : "")
    caption: (date !== "" ? date + " · " : "") + standing
    order: index
    quickAction: step.kind
    implicitHeight: Math.round(width * 9 / 16) + 42 + line.height
    Accessible.name: [text, caption, fresh ? "nuevo" : "", selected ? "seleccionado" : ""].filter(part => part !== "").join(", ")
    Accessible.description: selecting ? "" : disc.text
    Accessible.checkable: selecting
    Accessible.checked: selected
    ToolTip.visible: (hovered || focusShown) && !disc.hovered && !more.hovered && (name.truncated || line.truncated)
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: name.truncated && line.truncated ? text + "\n" + caption : name.truncated ? text : caption
    onClicked: selecting ? choose(false) : step.act()
    onActed: step.act()
    Keys.onSpacePressed: event => choose(event.modifiers & Qt.ShiftModifier)
    Keys.onMenuPressed: menu.show(root, more)

    function choose(extend) { view.episodes.toggle(number, extend) }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menu.show(root, null)
    }
    FileDrag {
        ready: root.hasFile
        files: () => root.view.episodes.files(root.number)
    }

    HoverHandler { id: pointer }

    contentItem: Item {
        PictureFrame {
            id: frame
            width: parent.width
            height: Math.round(width * 9 / 16)
            lit: root.lit
            source: root.imageUrl
            marked: !disc.visible
            corner: mark

            SelectionMark {
                id: mark
                size: 42
                reach: 40
                checked: root.selected
                hand: pointer
                focused: root.focusShown
                selecting: root.selecting
                Accessible.name: "Seleccionar " + root.label.toLowerCase()
                onChosen: extend => {
                    root.forceActiveFocus(Qt.MouseFocusReason)
                    root.choose(extend)
                }
            }
            PlayDisc {
                id: disc
                anchors.centerIn: parent
                visible: !root.selecting
                kind: root.step.kind
                emphasized: root.lit
                labelled: true
                Accessible.name: root.step.nameFor(root.label)
                onClicked: root.acted()
            }
            NewBadge {
                visible: root.fresh
                x: 10
                y: 10
            }
            EdgeProgress {
                readonly property real reached: root.downloadState !== "" ? root.downloadProgress : root.progress
                anchors.fill: parent
                visible: reached > 0 && root.downloadState !== "resolving"
                value: reached
                tone: root.failed ? Tokens.danger : root.downloadState === "paused" ? Tokens.warning : Tokens.accent
                Accessible.name: root.standing
            }
            ProgressBar {
                visible: root.downloadState === "resolving"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: Tokens.pictureRadius
                anchors.rightMargin: Tokens.pictureRadius
                indeterminate: true
                Accessible.name: root.standing
            }
            FocusRing { target: root; radiusInside: Tokens.pictureRadius }
        }

        Label {
            id: name
            anchors.top: frame.bottom
            anchors.topMargin: 12
            width: parent.width - more.width - 4
            text: root.text
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        Label {
            id: line
            anchors.top: name.bottom
            anchors.topMargin: 3
            width: parent.width
            // What fits in a line stays in one, and «·» goes with what is before it.
            text: root.caption.split(" · ").map(part => metrics.advanceWidth(part + " ·") <= width
                                                        ? part.replace(/ /g, "\u00a0") : part).join("\u00a0· ")
            textFormat: Text.PlainText
            // A failure says why, whole.
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
            color: root.failed ? Tokens.danger : Tokens.muted
            font.pixelSize: Tokens.metaSize
            font.features: ({ "tnum": 1 })
            Accessible.ignored: true
            FontMetrics { id: metrics; font: line.font }
        }
        ToolButton {
            id: more
            anchors.right: parent.right
            anchors.rightMargin: -6
            anchors.top: frame.bottom
            anchors.topMargin: 6
            enabled: !root.selecting
            opacity: enabled ? 1 : 0
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Opciones de " + root.label.toLowerCase()
            Accessible.role: Accessible.ButtonMenu
            ToolTip.text: "Más opciones"
            onClicked: root.menu.show(root, more)
        }
    }
}
