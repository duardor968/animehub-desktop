import QtQuick

// The pieces of a Bar, side by side. They know it by their parent, and by it their place: the first
// and the last have the bar's round corners.
Row {
    property Item first: null
    property Item last: null
    property bool roundStart: true
    property bool roundEnd: true
    // Those that made room for the others: they left, or are down to their icon. All of them are where
    // the bar itself is a piece that did.
    property var folded: []
    property var narrowed: []
    property bool narrow: false
    // How wide the line between two of them is: as many of the screen's own pixels at every joint.
    readonly property real joint: Math.max(1, Math.floor(Screen.devicePixelRatio)) / Screen.devicePixelRatio
    // «⋯», there as soon as something went into it.
    property Item overflow: null
}
