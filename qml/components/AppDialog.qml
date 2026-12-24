import QtQuick
import QtQuick.Templates as T
import AnimeHub.Controls

// A dialog in AnimeHub's own style. Its dimming cannot reach the native title bar, so the window
// darkens that bar too while the dialog is open. ModalDialog is the same for the pages that still
// wear FluentWinUI3, and goes with the last of them.
Dialog {
    onAboutToShow: {
        const window = T.ApplicationWindow.window
        if (window?.modalLayers === undefined)
            return
        window.styledLayers += 1
        window.modalLayers += 1
    }
    onAboutToHide: {
        const window = T.ApplicationWindow.window
        if (window?.modalLayers === undefined)
            return
        window.styledLayers -= 1
        window.modalLayers -= 1
    }
}
