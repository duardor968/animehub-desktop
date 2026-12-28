pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The bar at the foot of the window while something is unfinished, on every page but Descargas,
// which says all of it: what is downloading, how far (a line along its edge) and what went wrong;
// and, before it goes, what has just finished.
// The bar opens Descargas; its button does the one thing that applies to the queue.
FocusScope {
    id: root

    required property DownloadsView downloads

    signal clicked()

    readonly property bool active: downloads.barState === "active"
    readonly property bool failed: downloads.barState === "error"
    readonly property string headline: downloads.barBannerText !== "" ? downloads.barBannerText : downloads.barText
    // Nothing goes on for want of connection: neither what transfers nor what is still to be looked for.
    readonly property bool offline: downloads.disconnected || downloads.offline
    // Where there is no room for everything, how many run at once is the first to go: the page has it.
    readonly property bool roomy: width >= 1000
    readonly property string figures: active
        ? [roomy ? downloads.activeSlotsText : "", downloads.barSpeedText, downloads.barPercentText]
          .filter(part => part !== "").join(" · ") : ""

    readonly property bool done: downloads.barDone
    // It comes up from the edge of the window and goes back under it.
    property real presence: downloads.barVisible ? 1 : 0
    Behavior on presence { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

    implicitHeight: Math.round(Tokens.downloadBarHeight * presence)
    clip: presence < 1

    Rectangle {
        width: parent.width
        height: Tokens.downloadBarHeight
        color: Tokens.base

        Rectangle {
            visible: !Tokens.dark || Tokens.contrast
            width: parent.width
            height: 1
            color: Tokens.hairline
        }
    }

    AbstractButton {
        id: bar
        width: parent.width
        height: Tokens.downloadBarHeight
        focusPolicy: Qt.StrongFocus
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        Accessible.name: ["Descargas: " + root.headline, root.figures, root.downloads.barProblem, root.downloads.barNotice]
                         .filter(part => part !== "").join(", ")
        Accessible.onPressAction: click()
        onClicked: root.clicked()

        background: Rectangle {
            color: Tokens.layer(bar.down ? 0.02 : bar.hovered ? 0.04 : 0)
            Behavior on color { ColorAnimation { duration: Tokens.fast } }
            FocusRing { target: bar; radiusInside: 0; inset: true }
        }
        contentItem: Item {
            Glyph {
                id: mark
                x: 18
                anchors.verticalCenter: parent.verticalCenter
                glyph: root.failed ? Theme.icon.warning
                       : root.done ? Theme.icon.check
                       : root.offline ? Theme.icon.offline
                       : root.downloads.barWaitingSchedule ? Theme.icon.clock
                       : !root.active && root.downloads.canResumeAll ? Theme.icon.pause
                       : Theme.icon.download
                color: root.failed ? Tokens.danger : Tokens.secondary
            }
            // The anime's title is the first to be cut: its episodes and what they do stay.
            Label {
                id: words
                anchors.left: mark.right
                anchors.leftMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(Math.ceil(implicitWidth), Math.max(0, side.x - x - 20 - tail.width))
                text: root.headline.slice(0, root.headline.length - root.downloads.barTail.length)
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: root.offline ? Tokens.warning : Tokens.ink
                Accessible.ignored: true
                ToolTip.visible: bar.hovered && (truncated || tail.truncated)
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: root.headline
            }
            Label {
                id: tail
                // Right after the last letter: a cut title may end before its width does.
                x: words.x + Math.min(words.width, Math.ceil(words.contentWidth))
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(Math.ceil(implicitWidth), Math.max(0, side.x - words.x - 20))
                text: root.downloads.barTail
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: words.color
                Accessible.ignored: true
            }
            Row {
                id: side
                x: parent.width - width - (action.visible ? 62 : 18)
                anchors.verticalCenter: parent.verticalCenter
                spacing: 14

                // MEGA's or transfer.it's quota, while it holds something back.
                Label {
                    id: notice
                    visible: text !== ""
                    width: Math.min(Math.ceil(implicitWidth), Math.round(root.width * 0.4))
                    text: root.downloads.barNotice
                    elide: Text.ElideRight
                    color: Tokens.warning
                    font.pixelSize: Tokens.metaSize
                    Accessible.ignored: true
                    ToolTip.visible: bar.hovered && truncated && !words.truncated && !tail.truncated
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: text
                }
                Label {
                    visible: text !== ""
                    text: root.downloads.barProblem
                    color: Tokens.danger
                    font.pixelSize: Tokens.metaSize
                    font.weight: Font.DemiBold
                    Accessible.ignored: true
                }
                Label {
                    visible: text !== ""
                    text: root.figures
                    color: Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    font.features: ({ "tnum": 1 })
                    Accessible.ignored: true
                }
            }
        }
    }

    // How far, along the bar's own top edge.
    ProgressBar {
        width: parent.width
        visible: root.active || root.downloads.barProgress > 0
        indeterminate: root.active && !root.downloads.disconnected && root.downloads.barProgress <= 0
        value: root.downloads.barProgress
        tone: root.done || root.active && !root.downloads.disconnected ? Tokens.accent : Tokens.muted
        Accessible.name: "Progreso de la descarga"
    }

    ToolButton {
        id: action
        anchors.right: parent.right
        anchors.rightMargin: 10
        y: (Tokens.downloadBarHeight - height) / 2
        // Failures that cannot be tried again leave nothing to do from here, nor does the end.
        visible: root.downloads.barVisible && !root.done && !root.failed
                 || root.downloads.queueAction === DownloadsView.Retry
        display: AbstractButton.IconOnly
        text: root.downloads.queueActionText
        icon.source: Theme.source(root.downloads.queueAction === DownloadsView.Retry ? Theme.icon.retry
                                  : root.downloads.queueStarts ? Theme.icon.play : Theme.icon.pause)
        onClicked: root.downloads.toggleQueueRunning()
    }
}
