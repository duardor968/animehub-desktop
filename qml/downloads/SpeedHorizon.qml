import QtQuick
import AnimeHub
import AnimeHub.Controls

// The speed of the last three minutes along the foot of the head of Descargas, into the page. The
// pointer or ← and → look at an instant, which the figures then say; pressed, it limits the speed.
Item {
    id: root

    required property DownloadsView downloads
    required property AppSettings settings
    // Where the words at its left end: it starts to appear there.
    property real clear: 0
    readonly property alias moment: curve.moment
    readonly property alias shared: curve.shared

    signal limitRequested()

    readonly property string said: [
        "Gráfica de velocidad: " + downloads.totalSpeedText,
        "máximo " + downloads.peakText,
        ...(downloads.jdActive ? ["AnimeHub " + downloads.nativeSpeedText, "JDownloader " + downloads.jdSpeedText] : []),
        ...(settings.nativeLimitEnabled ? ["límite " + settings.speedLimitText] : [])
    ].join(", ")

    function walk(readings) {
        const told = curve.walk(readings) ? [moment.agoText, moment.totalText,
                                             ...(shared ? ["AnimeHub " + moment.nativeText, "JDownloader " + moment.jdText] : [])]
                                          : ["ahora", downloads.totalSpeedText]
        Accessible.announce(told.join(", "))
    }

    height: 108
    activeFocusOnTab: true
    Accessible.role: Accessible.Chart
    Accessible.name: said
    Accessible.onPressAction: limitRequested()
    onActiveFocusChanged: if (!activeFocus) curve.leave()
    Keys.onPressed: event => {
        const by = ({ [Qt.Key_Left]: -1, [Qt.Key_Right]: 1, [Qt.Key_PageUp]: -5, [Qt.Key_PageDown]: 5,
                      [Qt.Key_Home]: -1000, [Qt.Key_End]: 1000 })[event.key]
        if (event.modifiers & Qt.AltModifier)
            return
        if (by !== undefined) {
            event.accepted = true
            walk(by)
        } else if (event.key === Qt.Key_Escape && moment.valid) {
            event.accepted = true
            curve.leave()
        } else if (!event.isAutoRepeat && [Qt.Key_Space, Qt.Key_Return, Qt.Key_Enter].includes(event.key)) {
            event.accepted = true
            limitRequested()
        }
    }

    SpeedCurve {
        id: curve
        anchors.fill: parent
        history: root.downloads.speedHistory
        limit: root.settings.nativeLimitEnabled ? root.settings.nativeLimitKBps * 1000 : 0
        clear: root.clear
        fade: Tokens.contrast ? 0 : (width - clear) * 0.30
        sliding: !Tokens.reducedMotion
        body: Tokens.contrast ? 0 : Tokens.dark ? 0.62 : 0.44
        glow: Tokens.contrast ? 0 : Tokens.dark ? 0.16 : 0.10
        tone: Tokens.accent
        second: Tokens.muted
        limitTone: Tokens.danger
        pointed: over.hovered ? place.x + over.point.position.x : -1
        Behavior on clear { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    }

    Rectangle {
        visible: curve.moment.valid
        x: Math.round(curve.mark.x)
        y: curve.topRoom - 2
        width: 1
        height: parent.height - y
        color: Tokens.edge(0.40)
    }
    Rectangle {
        visible: curve.moment.valid
        x: curve.mark.x - width / 2 + 0.5
        y: curve.mark.y - height / 2
        width: 9
        height: 9
        radius: 4.5
        color: Tokens.ink
        border.width: 2
        border.color: Tokens.accent
    }

    Item {
        id: place
        x: root.clear
        width: parent.width - x
        height: parent.height

        HoverHandler {
            id: over
            cursorShape: Qt.PointingHandCursor
        }
        TapHandler { onTapped: root.limitRequested() }
    }
    // Around all that is seen of the line, from where it starts to appear, and 2 px away from it.
    Item {
        x: root.clear
        y: 4
        width: parent.width - x
        height: parent.height + 1

        FocusRing { target: root; radiusInside: Tokens.fieldRadius; inset: true }
    }
}
