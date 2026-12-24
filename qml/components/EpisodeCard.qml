import QtQuick
import AnimeHub
import AnimeHub.Controls

// An episode as a 16:9 picture: the disc that does what applies to it, how far it is along the
// bottom edge, its name and one line of detail. On an anime's page it can be chosen, by its corner.
Card {
    id: root

    property url stillUrl
    // 0..1 watched or downloaded; nothing at 0 or below. `busy`: under way, nothing to measure yet.
    property real progress: -1
    property bool busy: false
    // Of the caption and the progress: "bad" for a download that failed.
    property string mood: ""
    property int titleLines: 1
    // The disc says what it does.
    property bool labelled: false

    property bool selectable: false
    property bool selected: false
    // Others are chosen: the whole card chooses, and its corner shows at half strength.
    property bool selecting: false
    signal chosen(bool extend)

    readonly property bool lit: hovered || disc.hovered || focusShown

    implicitWidth: 240
    implicitHeight: Math.round(width * 9 / 16) + 54 + (titleLines - 1) * 19
    Accessible.description: quickAction !== "" ? disc.text + " (Mayús+Intro)" : ""
    Accessible.checkable: selectable && selecting
    Accessible.checked: selected
    ToolTip.visible: (hovered || focusShown) && !disc.hovered && (title.truncated || line.truncated)
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: title.truncated && line.truncated ? text + "\n" + caption : title.truncated ? text : caption

    contentItem: Item {
        PictureFrame {
            id: frame
            width: parent.width
            height: Math.round(width * 9 / 16)
            lit: root.lit
            source: root.stillUrl
            marked: !disc.visible

            Rectangle {
                anchors.fill: parent
                visible: root.selected
                radius: Tokens.pictureRadius
                color: "transparent"
                border.width: 2
                border.color: Tokens.accent
            }
            SelectionMark {
                anchors.top: parent.top
                anchors.right: parent.right
                visible: root.selectable
                size: 34
                radius: Tokens.pictureRadius
                checked: root.selected
                rowHovered: root.lit
                selecting: root.selecting
                Accessible.name: "Seleccionar " + root.text
                onChosen: extend => root.chosen(extend)
            }
            PlayDisc {
                id: disc
                anchors.centerIn: parent
                visible: root.quickAction !== "" && !root.selecting
                kind: root.quickAction || "play"
                emphasized: root.lit
                labelled: root.labelled
                Accessible.name: text + ", " + root.text
                onClicked: root.acted()
            }
            NewBadge {
                visible: root.fresh
                x: 10
                y: 10
            }
            EdgeProgress {
                anchors.fill: parent
                visible: root.progress > 0 && !root.busy
                value: root.progress
                tone: root.mood === "bad" ? Tokens.danger : Tokens.accent
                Accessible.name: root.caption
            }
            ProgressBar {
                visible: root.busy
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: Tokens.pictureRadius
                anchors.rightMargin: Tokens.pictureRadius
                indeterminate: true
                Accessible.name: root.caption
            }
            FocusRing { target: root; radiusInside: Tokens.pictureRadius }
        }

        Label {
            id: title
            anchors.top: frame.bottom
            anchors.topMargin: 10
            width: parent.width
            text: root.text
            wrapMode: Text.Wrap
            maximumLineCount: root.titleLines
            elide: Text.ElideRight
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        Label {
            id: line
            anchors.top: title.bottom
            anchors.topMargin: 3
            width: parent.width
            text: root.caption
            elide: Text.ElideRight
            color: root.mood === "bad" ? Tokens.danger : Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
    }
}
