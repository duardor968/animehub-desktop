import QtQuick
import AnimeHub.Controls

// A dialog of the app. Its dimming cannot reach the native title bar, so the window darkens that
// bar too while the dialog is open.
Dialog {
    // The window that counts it as open. One may go without closing, with the page that made it.
    property var over: null

    function countIn(window) {
        if (over)
            over.modalLayers -= 1
        over = window?.modalLayers === undefined ? null : window
        if (over)
            over.modalLayers += 1
    }

    onAboutToShow: countIn(ApplicationWindow.window)
    onAboutToHide: countIn(null)
    Component.onDestruction: countIn(null)
}
