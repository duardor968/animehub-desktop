import AnimeHub.Controls

// A dialog of the app. Its dimming cannot reach the native title bar, so the window darkens that
// bar too while the dialog is open.
Dialog {
    onAboutToShow: {
        const window = ApplicationWindow.window
        if (window?.modalLayers !== undefined)
            window.modalLayers += 1
    }
    onAboutToHide: {
        const window = ApplicationWindow.window
        if (window?.modalLayers !== undefined)
            window.modalLayers -= 1
    }
}
