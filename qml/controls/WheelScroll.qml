pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T

// Dual-path desktop scroll physics (Chromium / WinUI 3 standard) for vertical Flickable / ListView / GridView.
//
// Three input paths:
//   1. Native pixelDelta (Linux Wayland/libinput, macOS): exact 1:1 contentY -= pixelDelta.y, 0 ms lag.
//   2. Windows Precision Touchpad / high-res continuous wheel (pixelDelta.y === 0, fractional
//      angleDelta.y % 120 !== 0 OR dual-axis pan OR within 240 ms monotonic gesture latch):
//      0 ms lag, 0 boost, lossless floating-point displacement at 96 px / 120u scaled by wheelScrollLines.
//   3. Discrete notched mouse wheel (pixelDelta.y === 0, abs(angleDelta.y) % 120 === 0, outside latch):
//      100 px / notch scaled by wheelScrollLines, animated with adaptive OutCubic (135 -> 95 ms)
//      and instant mid-glide direction reversal (instant 0 ms step when Tokens.reducedMotion is true).
WheelHandler {
    id: root

    property Flickable view: (parent as Flickable) ?? (parent?.parent as Flickable)
    property T.ScrollBar scrollBar: view ? view.ScrollBar.vertical : null
    property real touchpadPxPer120: 96
    property real notchPx: 100
    property int minGlideDuration: 95
    property int maxGlideDuration: 135

    readonly property bool animating: glideAnim.running || restarting
    readonly property bool scrollable: view !== null && view.interactive && view.visible
        && view.flickableDirection !== Flickable.HorizontalFlick
        && (view.contentHeight + view.topMargin + view.bottomMargin - view.height) > 0.5

    // Emitted whenever a vertical wheel or touchpad scroll event is consumed.
    signal wheeled()

    property real goalY: 0
    property real animatedY: 0
    property real queuedNotches: 0
    property int glideDir: 0
    property bool restarting: false
    property bool directActive: false
    property bool applyingY: false
    property real lastAppliedY: 0

    // Never let WheelHandler auto-mutate properties on parent.
    target: null
    enabled: scrollable
    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
    acceptedModifiers: Qt.NoModifier
    blocking: true

    function minY(): real {
        return view ? view.originY - view.topMargin : 0
    }

    function maxY(): real {
        if (!view)
            return 0
        const lo = view.originY - view.topMargin
        return Math.max(lo, view.originY + view.contentHeight + view.bottomMargin - view.height)
    }

    function clampY(y: real): real {
        const lo = minY()
        const hi = maxY()
        return Math.max(lo, Math.min(y, hi))
    }

    function scrollLinesScale(): real {
        const raw = Application.styleHints.wheelScrollLines
        const lines = raw > 0 ? raw : 3
        return lines / 3.0
    }

    function showBar() {
        const bar = scrollBar as ScrollBar
        if (bar && bar.policy !== T.ScrollBar.AlwaysOn)
            bar.show()
    }

    // Stops any active discrete mouse wheel glide without clearing the touchpad gesture latch.
    function stopWheelAnimation() {
        if (glideAnim.running)
            glideAnim.stop()
        queuedNotches = 0
        glideDir = 0
    }

    // Full reset: stops wheel animation, clears the touchpad gesture latch and floating accumulator.
    function cancelAnimation() {
        stopWheelAnimation()
        highResLatch.stop()
        directActive = false
    }

    function setContentY(nextY: real) {
        if (!view)
            return
        applyingY = true
        view.contentY = nextY
        lastAppliedY = view.contentY
        applyingY = false
    }

    function classifyInput(pixelY: real, angleX: real, angleY: real): string {
        if (pixelY !== 0)
            return "pixel"
        const absY = Math.abs(angleY)
        if ((absY % 120 !== 0) || (angleX !== 0 && angleY !== 0) || highResLatch.running)
            return "highRes"
        return "wheel"
    }

    // Lossless floating-point accumulation across subpixel frames (even when view.pixelAligned rounds contentY).
    function applyDirectStep(stepPx: real) {
        highResLatch.restart()
        stopWheelAnimation()
        const baseY = (directActive && Math.abs(view.contentY - lastAppliedY) <= 0.5)
            ? goalY : view.contentY
        const lo = minY()
        const hi = maxY()
        const nextY = Math.max(lo, Math.min(baseY + stepPx, hi))
        setContentY(nextY)
        if (nextY === lo || nextY === hi) {
            goalY = view.contentY
            directActive = false
        } else {
            goalY = nextY
            directActive = true
        }
        showBar()
    }

    function applyPixelDelta(pixelY: real) {
        applyDirectStep(-pixelY)
    }

    function applyHighResTouchpad(angleY: real) {
        const stepPx = (-angleY / 120.0) * scrollLinesScale() * touchpadPxPer120
        applyDirectStep(stepPx)
    }

    function applyDiscreteWheel(angleY: real) {
        directActive = false
        const notches = -angleY / 120.0
        const dir = notches > 0 ? 1 : -1
        const stepPx = notches * scrollLinesScale() * notchPx

        if (Tokens.reducedMotion) {
            stopWheelAnimation()
            const nextY = clampY(view.contentY + stepPx)
            setContentY(nextY)
            goalY = view.contentY
            showBar()
            return
        }

        // Accumulate onto goalY only while gliding in the same direction; reverse immediately from live contentY.
        const sameGlideDir = glideAnim.running && glideDir === dir
            && ((dir > 0 && goalY > view.contentY) || (dir < 0 && goalY < view.contentY))
        const baseY = sameGlideDir ? goalY : view.contentY
        const nextY = clampY(baseY + stepPx)
        goalY = nextY

        if (Math.abs(nextY - view.contentY) < 0.5) {
            stopWheelAnimation()
            setContentY(nextY)
            showBar()
            return
        }

        const absNotches = Math.max(1, Math.abs(notches))
        const nextQueued = sameGlideDir ? Math.min(queuedNotches + absNotches, 6) : absNotches
        // Adaptive OutCubic duration: 135 ms for 1 notch down to 95 ms at >= 3 queued notches.
        const factor = Math.min(1.0, Math.max(0.0, (nextQueued - 1.0) / 2.0))
        const adaptiveMs = Math.round(maxGlideDuration - factor * (maxGlideDuration - minGlideDuration))

        const wasRunning = glideAnim.running
        if (wasRunning)
            restarting = true
        try {
            if (wasRunning)
                glideAnim.stop()
            queuedNotches = nextQueued
            glideDir = dir
            lastAppliedY = view.contentY
            animatedY = view.contentY
            glideAnim.from = view.contentY
            glideAnim.to = nextY
            glideAnim.duration = adaptiveMs
            glideAnim.start()
        } finally {
            restarting = false
        }
        showBar()
    }

    onAnimatedYChanged: {
        if (!glideAnim.running || !view)
            return
        const clamped = clampY(animatedY)
        setContentY(clamped)
        if (Math.abs(clamped - animatedY) > 0.5) {
            goalY = view.contentY
            stopWheelAnimation()
            showBar()
        }
    }

    onViewChanged: cancelAnimation()
    onEnabledChanged: if (!enabled) cancelAnimation()

    onWheel: event => {
        if (!view || !view.interactive || !view.visible
                || view.flickableDirection === Flickable.HorizontalFlick) {
            event.accepted = false
            return
        }
        const px = event.pixelDelta.x
        const py = event.pixelDelta.y
        const ax = event.angleDelta.x
        const ay = event.angleDelta.y

        // Ignore pure horizontal / horizontal-dominant events (e.g. Shelf pan or tilt wheel).
        const hasPixel = px !== 0 || py !== 0
        if (hasPixel) {
            if (py === 0 || Math.abs(px) > Math.abs(py)) {
                event.accepted = false
                return
            }
        } else {
            if (ay === 0 || Math.abs(ax) > Math.abs(ay)) {
                event.accepted = false
                return
            }
        }

        // Do not hijack wheel events when this view has no vertical scrollable range.
        if (maxY() <= minY() + 0.5) {
            event.accepted = false
            return
        }

        if (view.flicking)
            view.cancelFlick()

        event.accepted = true
        const kind = classifyInput(py, ax, ay)
        if (kind === "pixel")
            applyPixelDelta(py)
        else if (kind === "highRes")
            applyHighResTouchpad(ay)
        else
            applyDiscreteWheel(ay)
        wheeled()
    }

    readonly property Timer _highResLatch: Timer {
        id: highResLatch
        interval: 240
        repeat: false
        onTriggered: root.directActive = false
    }

    readonly property NumberAnimation _glide: NumberAnimation {
        id: glideAnim
        target: root
        property: "animatedY"
        duration: root.maxGlideDuration
        easing.type: Easing.OutCubic
        onFinished: {
            root.queuedNotches = 0
            root.glideDir = 0
            root.showBar()
        }
    }

    readonly property Connections _viewConnections: Connections {
        target: root.view
        function onDraggingChanged() {
            if (root.view && root.view.dragging)
                root.cancelAnimation()
        }
        function onFlickingChanged() {
            if (root.view && root.view.flicking)
                root.cancelAnimation()
        }
        function onVisibleChanged() {
            if (root.view && !root.view.visible)
                root.cancelAnimation()
        }
        function onContentYChanged() {
            if (root.applyingY || !root.view)
                return
            if (Math.abs(root.view.contentY - root.lastAppliedY) > 0.5) {
                if (root.animating)
                    root.stopWheelAnimation()
                root.directActive = false
            }
        }
    }

    readonly property Connections _scrollBarConnections: Connections {
        target: root.scrollBar
        function onPressedChanged() {
            if (root.scrollBar && root.scrollBar.pressed)
                root.cancelAnimation()
        }
    }

    readonly property Connections _tokensConnections: Connections {
        target: Tokens
        function onReducedMotionChanged() {
            if (Tokens.reducedMotion && root.animating) {
                root.stopWheelAnimation()
                root.setContentY(root.clampY(root.goalY))
            }
        }
    }
}
