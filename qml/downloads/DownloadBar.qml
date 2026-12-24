pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The bar at the foot of the window while something is unfinished, on every page but Descargas,
// which says all of it: what is downloading, how far (a line along its edge) and what went wrong.
// The bar opens Descargas; its button does the one thing that applies to the queue.
FocusScope {
    id: root

    required property DownloadsView downloads

    signal clicked()

    readonly property bool active: downloads.barState === "active"
    readonly property bool failed: downloads.barState === "error"
    readonly property string headline: downloads.barBannerText !== "" ? downloads.barBannerText : downloads.barText
    readonly property string figures: active
        ? [downloads.activeSlotsText, downloads.barSpeedText, downloads.barPercentText]
          .filter(part => part !== "").join(" · ") : ""

    implicitHeight: Tokens.downloadBarHeight

    Rectangle {
        anchors.fill: parent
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
        anchors.fill: parent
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
                       : root.downloads.barWaitingSchedule ? Theme.icon.clock
                       : !root.active && root.downloads.canResumeAll ? Theme.icon.pause
                       : Theme.icon.download
                color: root.failed ? Tokens.danger : Tokens.secondary
            }
            Label {
                id: words
                anchors.left: mark.right
                anchors.leftMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(Math.ceil(implicitWidth), Math.max(0, side.x - x - 20))
                text: root.headline
                elide: Text.ElideRight
                Accessible.ignored: true
                ToolTip.visible: bar.hovered && truncated
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: text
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
                    width: Math.min(Math.ceil(implicitWidth), Math.round(root.width * 0.32))
                    text: root.downloads.barNotice
                    elide: Text.ElideRight
                    color: Tokens.warning
                    font.pixelSize: Tokens.metaSize
                    Accessible.ignored: true
                    ToolTip.visible: bar.hovered && truncated && !words.truncated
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
        indeterminate: root.active && root.downloads.barProgress <= 0
        value: root.downloads.barProgress
        tone: root.active ? Tokens.accent : Tokens.muted
        Accessible.name: "Progreso de la descarga"
    }

    ToolButton {
        id: action
        // The same words as in Descargas, where a closed schedule leaves «Pausar cola» beside
        // «Iniciar ahora».
        readonly property string step: root.failed ? (root.downloads.canRetryFailed ? "retry" : "")
            : !root.downloads.queueRunning ? "resume"
            : root.downloads.scheduleBlocked ? "now"
            : !root.active && root.downloads.canResumeAll ? "all" : "pause"

        anchors.right: parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        visible: step !== ""
        display: AbstractButton.IconOnly
        text: ({ retry: "Reintentar fallidos", now: "Iniciar ahora", resume: "Reanudar cola",
                 pause: "Pausar cola", all: "Reanudar todo" })[step] ?? ""
        icon.source: Theme.source(({ retry: Theme.icon.retry, now: Theme.icon.play, resume: Theme.icon.play,
                                     pause: Theme.icon.pause, all: Theme.icon.play })[step] ?? "")
        onClicked: {
            if (step === "retry")
                root.downloads.retryAllFailed()
            else if (step === "all")
                root.downloads.resumeAll()
            else
                root.downloads.toggleQueueRunning()
        }
    }
}
