import QtQuick
import AnimeHub.Controls

// Takes a value to where it is wanted: fast at once, slower as it arrives, and never past it. Asked
// for another place on the way, it goes on from where it is at the speed it has, so that asking
// twice adds up. With reduced motion it is there straight away.
QtObject {
    id: root

    property real value: 0
    readonly property real goal: d.goal
    // Per millisecond.
    readonly property real speed: d.speed
    readonly property bool running: clock.running
    // This near, it is there.
    property real least: 0.5

    signal arrived()

    // `pull` is how hard it goes: 0.018 covers 99 % of the way in 370 ms.
    function go(goal: real, pull = 0.018) {
        d.goal = goal
        d.pull = pull
        if (Tokens.reducedMotion || !clock.running && Math.abs(goal - value) < least) {
            put(goal)
            arrived()
        } else if (!clock.running) {
            d.past = 0
            clock.start()
        }
    }
    // There, without the way.
    function put(value: real) {
        clock.stop()
        d.speed = 0
        d.goal = value
        root.value = value
    }

    readonly property QtObject motion: QtObject {
        id: d

        property real goal: 0
        property real speed: 0
        property real pull: 0
        // Milliseconds since it left, now and in the frame before.
        property real now: 0
        property real past: 0

        // A critically damped spring, solved for the time of the frame: the same way at any rate.
        onNowChanged: {
            if (!clock.running)
                return
            // A frame that came late does not make it jump.
            const ms = Math.min(now - past, 34)
            past = now
            const away = root.value - goal
            const push = (speed + pull * away) * ms
            const left = Math.exp(-pull * ms)
            const next = (away + push) * left
            speed = (speed - pull * push) * left
            if (Math.abs(next) < root.least || away * next < 0) {
                root.put(goal)
                root.arrived()
            } else {
                root.value = goal + next
            }
        }
    }
    readonly property NumberAnimation frames: NumberAnimation {
        id: clock
        target: d
        property: "now"
        from: 0
        to: 3600000
        duration: 3600000
    }
}
