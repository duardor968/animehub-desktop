import QtQuick
import AnimeHub.Controls

// A page made the first time it is `shown`, and kept from then on as it was left. It begins under
// the window's tabs; one that says `property bool underTabs: true` takes its place from the
// window's top instead, for its art to reach there: it leaves Tokens.topBarHeight free above its
// content and lays a TabsScrim over what scrolls under them.
Loader {
    property bool shown: false
    readonly property bool underTabs: item !== null && item["underTabs"] === true

    anchors.fill: parent
    anchors.topMargin: underTabs ? 0 : Tokens.topBarHeight
    active: false
    visible: shown
    onShownChanged: if (shown) active = true
    // What leaves the view lets go of the keyboard: nothing answers unseen.
    onVisibleChanged: if (!visible && activeFocus) ApplicationWindow.window?.takeKeyboard()
    Component.onCompleted: if (shown) active = true
}
