import QtQuick
import QtTest
import AnimeHub.Controls

// Verifies dual-path Chromium / WinUI 3 desktop scroll physics (WheelScroll) across:
//   - Windows Precision Touchpad fractional WM_MOUSEWHEEL (96 px / 120u, 0 ms lag, 240 ms latch)
//   - Discrete notched mouse wheel (100 px / notch, adaptive OutCubic, reducedMotion instant)
//   - Mid-glide direction reversal from live contentY
//   - Native Linux/macOS pixelDelta 1:1 (0 ms lag)
//   - originY != 0 and topMargin / bottomMargin strict clamping
//   - Modifier passthrough (Shift+Wheel, Ctrl+Wheel) and horizontal wheel passthrough
//   - Cancellation on programmatic jump, scrollbar drag, and visibility loss
//   - ScrollView integration and unscrollable child passthrough
Item {
    id: root

    width: 640
    height: 480

    Flickable {
        id: scroller
        x: 0
        y: 0
        width: 200
        height: 300
        contentWidth: width
        contentHeight: 3000
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        ScrollBar.vertical: ScrollBar {
            id: scrollerBar
            policy: ScrollBar.AlwaysOn
        }
        WheelScroll {
            id: wheelScroll
        }

        // Child Shift+Wheel handler (like Shelf.qml) to verify Shift+Wheel is never hijacked.
        Item {
            id: shiftChild
            width: scroller.width
            height: scroller.height
            property int shiftCount: 0

            WheelHandler {
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                acceptedModifiers: Qt.ShiftModifier
                onWheel: event => {
                    shiftChild.shiftCount += 1
                    event.accepted = true
                }
            }
        }
    }

    // BottomToTop ListView produces a real non-zero (negative) originY; combine with top/bottom margins.
    ListView {
        id: originList
        x: 210
        y: 0
        width: 200
        height: 300
        topMargin: 60
        bottomMargin: 40
        model: 40
        verticalLayoutDirection: ListView.BottomToTop
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        ScrollBar.vertical: ScrollBar { id: originBar }
        WheelScroll {
            id: originWheel
        }
        delegate: Item {
            required property int index
            width: 200
            height: 50
        }
    }

    ScrollView {
        id: scrollView
        x: 420
        y: 0
        width: 200
        height: 200
        clip: true

        Column {
            width: 180
            Repeater {
                model: 40
                Item {
                    width: 180
                    height: 40
                }
            }
        }
    }

    // Outer scrollable Flickable containing an inner unscrollable Flickable.
    Flickable {
        id: outerScroll
        x: 0
        y: 310
        width: 200
        height: 160
        contentWidth: width
        contentHeight: 1600
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        WheelScroll {
            id: outerWheel
        }

        Flickable {
            id: innerUnscrollable
            width: 200
            height: 160
            contentWidth: width
            contentHeight: 100
            boundsBehavior: Flickable.StopAtBounds
            WheelScroll {
                id: innerWheel
            }
        }
    }

    // pixelAligned Flickable with sub-0.5 px touchpad steps (48 / 120 = 0.4 px per unit) to verify no stall.
    Flickable {
        id: subpixelFlickable
        x: 210
        y: 310
        width: 200
        height: 160
        contentWidth: width
        contentHeight: 1600
        pixelAligned: true
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        WheelScroll {
            id: subpixelWheel
            touchpadPxPer120: 48
        }
    }

    TestCase {
        name: "WheelScroll"
        when: windowShown

        SignalSpy {
            id: wheeledSpy
            target: wheelScroll
            signalName: "wheeled"
        }

        SignalSpy {
            id: animatingSpy
            target: wheelScroll
            signalName: "animatingChanged"
        }

        function scale(): real {
            const raw = Application.styleHints.wheelScrollLines
            const lines = raw > 0 ? raw : 3
            return lines / 3.0
        }

        function init() {
            Tokens.unseen = false
            wheelScroll.cancelAnimation()
            originWheel.cancelAnimation()
            outerWheel.cancelAnimation()
            innerWheel.cancelAnimation()
            subpixelWheel.cancelAnimation()
            scroller.visible = true
            scroller.contentY = 0
            shiftChild.shiftCount = 0
            outerScroll.contentY = 0
            subpixelFlickable.contentY = 0
            const svFlickable = scrollView.contentItem as Flickable
            if (svFlickable) {
                svFlickable.visible = false
                svFlickable.visible = true
                svFlickable.contentY = 0
            }
            wheeledSpy.clear()
            animatingSpy.clear()
        }

        function cleanup() {
            Tokens.unseen = false
            wheelScroll.cancelAnimation()
            subpixelWheel.cancelAnimation()
            scroller.visible = true
        }

        // 1. Windows Precision Touchpad: 10 x angleDelta = -12 @ 16 ms, pixelDelta = (0,0) -> exact 96.0 px, 0 ms lag,
        //    240 ms monotonic latch keeps fast ±120 direct, and expiry (> 260 ms) returns cleanly to 100 px smooth wheel.
        function test_windowsPrecisionTouchpadExact96Px() {
            const s = scale()
            for (let i = 1; i <= 10; ++i) {
                wheelEvents.send(scroller, 0, 0, 0, -12)
                verify(!wheelScroll.animating, `step ${i}: touchpad must have 0 ms lag (no animation)`)
                fuzzyCompare(scroller.contentY, i * 9.6 * s, 0.05, `step ${i}: cumulative touchpad displacement`)
                wait(16)
            }
            fuzzyCompare(scroller.contentY, 96.0 * s, 0.05)
            compare(wheeledSpy.count, 10)

            // Monotonic 240 ms gesture latch: a fast touchpad frame hitting -120 stays on the 1:1 96 px path.
            const beforeLatch = scroller.contentY
            wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(!wheelScroll.animating, "monotonic latch must keep fast ±120 touchpad frame direct")
            fuzzyCompare(scroller.contentY - beforeLatch, 96.0 * s, 0.05)

            // After highResLatch expires (> 260 ms), a discrete -120 tick returns cleanly to 100 px smooth wheel.
            wait(280)
            const beforeDiscrete = scroller.contentY
            wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "discrete -120 after latch expiry must use smooth wheel glide")
            tryVerify(() => !wheelScroll.animating, 1000)
            fuzzyCompare(scroller.contentY - beforeDiscrete, 100.0 * s, 0.5)

            // Dual-axis vertical-dominant touchpad frame (angleX != 0, angleY = -120) outside latch stays direct 96 px.
            const beforeDual = scroller.contentY
            wheelEvents.send(scroller, 0, 0, -10, -120)
            verify(!wheelScroll.animating, "dual-axis touchpad frame must stay direct 0 ms")
            fuzzyCompare(scroller.contentY - beforeDual, 96.0 * s, 0.05)
        }

        // 2. Discrete mouse wheel: 1 x -120 = 100.0 px (smooth normal, instant reducedMotion),
        //    4 x -120 = 400.0 px with ZERO animating flicker (exactly 2 animatingChanged emissions).
        function test_discreteMouseWheelSingleFourAndReducedMotion() {
            const s = scale()

            // Single notch in normal mode: animates smoothly to 100.0 px.
            wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "discrete wheel must glide in normal mode")
            tryVerify(() => !wheelScroll.animating, 1000)
            fuzzyCompare(scroller.contentY, 100.0 * s, 0.5)
            compare(wheeledSpy.count, 1)
            compare(animatingSpy.count, 2, "single notch emits animatingChanged twice (false->true, true->false)")

            // Four rapid queued notches: linear 400.0 px with zero true->false->true flicker.
            scroller.contentY = 0
            wheelScroll.cancelAnimation()
            animatingSpy.clear()
            for (let i = 0; i < 4; ++i)
                wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "four queued notches must animate")
            tryVerify(() => !wheelScroll.animating, 1000)
            fuzzyCompare(scroller.contentY, 400.0 * s, 0.5)
            compare(animatingSpy.count, 2, "four rapid discrete notches must emit animatingChanged exactly twice")

            // Mid-flight queued notches must also keep animating strictly true with zero flicker.
            scroller.contentY = 0
            wheelScroll.cancelAnimation()
            animatingSpy.clear()
            wheelEvents.send(scroller, 0, 0, 0, -120)
            tryVerify(() => scroller.contentY > 5 && wheelScroll.animating, 500)
            for (let i = 0; i < 3; ++i)
                wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "mid-flight accumulation must keep animating true")
            tryVerify(() => !wheelScroll.animating, 1000)
            fuzzyCompare(scroller.contentY, 400.0 * s, 0.5)
            compare(animatingSpy.count, 2, "mid-flight queued notches must emit animatingChanged exactly twice")

            // Reduced motion: instant 0 ms step of exact 100.0 px.
            scroller.contentY = 0
            wheelScroll.cancelAnimation()
            animatingSpy.clear()
            Tokens.unseen = true
            verify(Tokens.reducedMotion, "Tokens.unseen must engage reducedMotion")
            wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(!wheelScroll.animating, "reducedMotion must step instantly with no animation")
            fuzzyCompare(scroller.contentY, 100.0 * s, 0.05)
            compare(animatingSpy.count, 0, "reducedMotion must not toggle animating")
        }

        // 3. Mid-glide direction reversal: 4 x -120 then +120 mid-glide reverses strictly upward by -100.0 px.
        function test_midGlideDirectionReversal() {
            const s = scale()
            scroller.contentY = 500
            animatingSpy.clear()
            for (let i = 0; i < 4; ++i)
                wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "downward glide should be running")
            tryVerify(() => scroller.contentY > 510 && wheelScroll.animating, 500)

            const midY = scroller.contentY
            verify(midY < 500 + 400 * s - 20, `captured mid-glide position (${midY}) before arrival`)

            wheelEvents.send(scroller, 0, 0, 0, 120)
            verify(wheelScroll.animating, "upward reversal glide should be running")
            tryVerify(() => !wheelScroll.animating, 1000)
            verify(scroller.contentY < midY, `expected upward movement from ${midY}, got ${scroller.contentY}`)
            fuzzyCompare(scroller.contentY - midY, -100.0 * s, 0.5)
            compare(animatingSpy.count, 2, "mid-glide direction reversal must not flicker animating")
        }

        // 4. Native pixelDelta (Linux Wayland/libinput, macOS): -48 moves exact 48.0 px 1:1 with 0 ms lag.
        function test_nativePixelDeltaExact1To1() {
            wheelEvents.send(scroller, 0, -48, 0, 0)
            verify(!wheelScroll.animating, "native pixelDelta must have 0 ms lag")
            fuzzyCompare(scroller.contentY, 48.0, 0.05)

            wheelEvents.send(scroller, 0, 20, 0, 0)
            verify(!wheelScroll.animating)
            fuzzyCompare(scroller.contentY, 28.0, 0.05)
            compare(wheeledSpy.count, 2)
        }

        // 5. originY != 0 and topMargin / bottomMargin strict clamping.
        function test_originYAndMarginsClamping() {
            originList.forceLayout()
            verify(originList.originY !== 0, `BottomToTop ListView must have non-zero originY, got ${originList.originY}`)
            const minY = originList.originY - originList.topMargin
            const maxY = originList.originY + originList.contentHeight + originList.bottomMargin - originList.height
            verify(maxY > minY + 100, "originList must be vertically scrollable")

            // Scroll far upward: must clamp strictly at minY = originY - topMargin.
            originList.contentY = minY + 80
            wheelEvents.send(originList, 0, 500, 0, 0)
            fuzzyCompare(originList.contentY, minY, 0.05)

            // Discrete wheel past top bound must not overscroll above minY.
            originWheel.cancelAnimation()
            wheelEvents.send(originList, 0, 0, 0, 240)
            tryVerify(() => !originWheel.animating, 1000)
            verify(originList.contentY >= minY - 0.01, `overscrolled above minY: ${originList.contentY} < ${minY}`)
            fuzzyCompare(originList.contentY, minY, 0.05)

            // Scroll far downward: must clamp strictly at maxY = originY + contentHeight + bottomMargin - height.
            originList.contentY = maxY - 80
            originWheel.cancelAnimation()
            wheelEvents.send(originList, 0, -500, 0, 0)
            fuzzyCompare(originList.contentY, maxY, 0.05)

            // Discrete wheel past bottom bound must not overscroll below maxY.
            originWheel.cancelAnimation()
            wheelEvents.send(originList, 0, 0, 0, -240)
            tryVerify(() => !originWheel.animating, 1000)
            verify(originList.contentY <= maxY + 0.01, `overscrolled past maxY: ${originList.contentY} > ${maxY}`)
            fuzzyCompare(originList.contentY, maxY, 0.05)

            // Wheeling inside topMargin area (y = 10 < topMargin 60) must still be handled by WheelScroll
            // on both ListView and Flickable, and must reveal the auto-hide ScrollBar (`wanted`).
            originList.contentY = minY
            originWheel.cancelAnimation()
            wheelEvents.sendAt(originList, 100, 10, 0, -40, 0, 0)
            fuzzyCompare(originList.contentY, minY + 40.0, 0.05, "ListView wheel inside topMargin must scroll")
            verify(originBar.wanted, "auto-hide ScrollBar must reveal when WheelScroll scrolls")

            scroller.topMargin = 60
            scroller.bottomMargin = 40
            scroller.contentY = -60
            wheelScroll.cancelAnimation()
            wheelEvents.sendAt(scroller, 100, 10, 0, -40, 0, 0)
            fuzzyCompare(scroller.contentY, -20.0, 0.05, "Flickable wheel inside topMargin must scroll")
            scroller.topMargin = 0
            scroller.bottomMargin = 0
        }

        // 6. Shift+Wheel, Ctrl+Wheel, and horizontal wheel are NOT intercepted.
        function test_modifiersAndHorizontalNotIntercepted() {
            wheelEvents.send(shiftChild, 0, 0, 0, -120, Qt.ShiftModifier)
            compare(shiftChild.shiftCount, 1, "Shift+Wheel must reach child handler")
            compare(wheeledSpy.count, 0, "WheelScroll must not intercept Shift+Wheel")
            compare(scroller.contentY, 0)

            wheelEvents.send(scroller, 0, 0, 0, -120, Qt.ControlModifier)
            compare(wheeledSpy.count, 0, "WheelScroll must not intercept Ctrl+Wheel")
            compare(scroller.contentY, 0)

            wheelEvents.send(scroller, 0, 0, -120, 0)
            compare(wheeledSpy.count, 0, "WheelScroll must not intercept horizontal wheel")
            compare(scroller.contentY, 0)
        }

        // 7. External programmatic scroll, scrollbar drag, and hiding view cancel running glide immediately.
        function test_externalScrollBarAndVisibilityCancelGlide() {
            // Programmatic jump (like positionViewAtIndex) cancels glide and is never overwritten.
            for (let i = 0; i < 4; ++i)
                wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating)
            scroller.contentY = 1200
            verify(!wheelScroll.animating, "external contentY jump must stop glide immediately")
            wait(180)
            fuzzyCompare(scroller.contentY, 1200, 0.5)

            // Scrollbar grab cancels glide immediately.
            scroller.contentY = 0
            wheelScroll.cancelAnimation()
            for (let i = 0; i < 4; ++i)
                wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating)
            mousePress(scrollerBar, scrollerBar.width / 2, 16)
            verify(scrollerBar.pressed, "scrollbar should be pressed")
            verify(!wheelScroll.animating, "pressing ScrollBar must cancel glide immediately")
            const heldY = scroller.contentY
            mouseRelease(scrollerBar, scrollerBar.width / 2, 16)
            wait(180)
            fuzzyCompare(scroller.contentY, heldY, 0.5)

            // Hiding the view cancels glide immediately.
            scroller.contentY = 0
            wheelScroll.cancelAnimation()
            for (let i = 0; i < 4; ++i)
                wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating)
            scroller.visible = false
            verify(!wheelScroll.animating, "hiding view must cancel glide immediately")
        }

        // 8. ScrollView integration, lossless pixelAligned touchpad accumulation, and unscrollable passthrough.
        function test_scrollViewAndUnscrollablePassthrough() {
            const s = scale()
            const svFlickable = scrollView.contentItem as Flickable
            verify(svFlickable !== null, "ScrollView must expose its internal Flickable")
            compare(svFlickable.boundsBehavior, Flickable.StopAtBounds)
            verify(svFlickable.pixelAligned, "ScrollView internal Flickable must be pixelAligned")

            wheelEvents.send(scrollView, 0, 0, 0, -120)
            tryVerify(() => Math.abs(svFlickable.contentY - 100.0 * s) < 0.5, 1000)

            // Fractional touchpad accumulation on pixelAligned ScrollView must be lossless:
            // 40 x -3, 60 x -2, and 120 x -1 must all land at exact 96 px (±1 px).
            svFlickable.contentY = 0
            for (let i = 0; i < 40; ++i)
                wheelEvents.send(scrollView, 0, 0, 0, -3)
            fuzzyCompare(svFlickable.contentY, 96.0 * s, 1.0, "ScrollView 40 x -3 must land at 96 px")

            svFlickable.contentY = 0
            for (let i = 0; i < 60; ++i)
                wheelEvents.send(scrollView, 0, 0, 0, -2)
            fuzzyCompare(svFlickable.contentY, 96.0 * s, 1.0, "ScrollView 60 x -2 must land at 96 px")

            svFlickable.contentY = 0
            for (let i = 0; i < 120; ++i)
                wheelEvents.send(scrollView, 0, 0, 0, -1)
            fuzzyCompare(svFlickable.contentY, 96.0 * s, 1.0, "ScrollView 120 x -1 must land at 96 px")

            // Sub-0.5 px per-frame steps (0.4 px * s) on pixelAligned Flickable must never stall at 0.
            subpixelFlickable.contentY = 0
            for (let i = 0; i < 120; ++i)
                wheelEvents.send(subpixelFlickable, 0, 0, 0, -1)
            fuzzyCompare(subpixelFlickable.contentY, 48.0 * s, 1.0, "sub-0.5 px pixelAligned steps must not stall")

            // Hitting top clamp boundary clears accumulated debt so reversing starts cleanly from 0.
            wheelEvents.send(subpixelFlickable, 0, 0, 0, 1200)
            compare(subpixelFlickable.contentY, 0)
            for (let i = 0; i < 120; ++i)
                wheelEvents.send(subpixelFlickable, 0, 0, 0, -1)
            fuzzyCompare(subpixelFlickable.contentY, 48.0 * s, 1.0, "post-clamp subpixel touchpad must land at 48 px")

            // Unscrollable child Flickable lets wheel pass through to outer scrollable Flickable.
            wheelEvents.send(innerUnscrollable, 0, 0, 0, -120)
            tryVerify(() => !outerWheel.animating && outerScroll.contentY > 0, 1000)
            fuzzyCompare(outerScroll.contentY, 100.0 * s, 0.5)
            compare(innerUnscrollable.contentY, 0)
        }

        // 9. Frame-0 discrete wheel immediately followed by cancelAnimation() + reset to originY must not drift.
        function test_frame0CancelAtOriginLeavesViewClean() {
            scroller.contentY = 0
            wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "frame-0 discrete wheel starts glide")
            compare(scroller.contentY, 0, "at frame 0 contentY is still at originY")
            // Immediately cancel and reset (like switching anime / resetting view while already at originY).
            wheelScroll.cancelAnimation()
            scroller.contentY = 0
            verify(!wheelScroll.animating, "cancelAnimation stops frame-0 glide immediately")
            wait(220)
            compare(scroller.contentY, 0, "cancelled frame-0 glide must never move view after reset")
            verify(!wheelScroll.animating)

            // Frame-0 opposite direction reversal at originY stops downward glide cleanly without moving.
            wheelEvents.send(scroller, 0, 0, 0, -120)
            verify(wheelScroll.animating, "frame-0 downward wheel starts glide")
            wheelEvents.send(scroller, 0, 0, 0, 120)
            verify(!wheelScroll.animating, "frame-0 upward reversal at originY must cancel downward glide")
            wait(220)
            compare(scroller.contentY, 0, "reversed frame-0 glide at originY must remain at 0")
        }
    }
}
