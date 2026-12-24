import QtQuick

// The pieces of a Bar, side by side. They know it by their parent, and by it their place: the first
// and the last have the bar's round corners, and `given` are those that made room for the others.
Row {
    property Item first: null
    property Item last: null
    property bool roundStart: true
    property bool roundEnd: true
    property var given: []
    // «⋯», there as soon as something went into it.
    property Item overflow: null
}
