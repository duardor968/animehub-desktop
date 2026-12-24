import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls as Style

ApplicationWindow {
    id: window

    required property AppController app
    property bool smokeHidden: false

    function showPage(index) {
        tabs.currentIndex = index
    }

    // Where the user has been, for ← and → as in Steam: the tab and what it showed. A new place
    // drops the places ahead of the current one, as a browser does.
    property var history: []
    property int historyIndex: -1
    property bool travelling: false
    // What had the keyboard in each place when it was left, to give it back on returning:
    // {item, reason} by history index.
    property var focusAt: ({})
    // What had it when something opened a new place, until that place is recorded.
    property var leaving: null
    function here() {
        return { page: tabs.currentIndex, library: libraryPage.location(),
                 catalog: catalogPage.depth > 1 ? app.catalogAnime.slug : "",
                 catalogFrom: catalogPage.from }
    }
    function remember() {
        if (travelling)
            return
        const now = here()
        if (historyIndex >= 0 && JSON.stringify(history[historyIndex]) === JSON.stringify(now))
            return
        if (leaving && historyIndex >= 0)
            focusAt[historyIndex] = leaving
        leaving = null
        history = history.slice(0, historyIndex + 1).concat([now])
        historyIndex = history.length - 1
    }
    function travel(step) {
        const index = historyIndex + step
        if (index < 0 || index >= history.length)
            return
        const reason = openingReason()
        focusAt[historyIndex] = { item: activeFocusItem }
        travelling = true
        const place = history[index]
        tabs.currentIndex = place.page
        libraryPage.restore(place.library)
        if (place.catalog)
            catalogPage.openAnime(place.catalog, place.catalogFrom, true)
        else
            catalogPage.home()
        historyIndex = index
        travelling = false
        arrive(index, reason)
    }
    // The keyboard back where it was in that place; else on the title of the page there.
    function arrive(index, reason) {
        const last = focusAt[index]
        try {
            if (last && last.item && last.item.visible) {
                last.item.forceActiveFocus(reason)
                return
            }
        } catch (gone) {
            // The item went with its page.
        }
        if (tabs.currentIndex === 0)
            libraryPage.focusTitle(reason)
        else if (tabs.currentIndex === 1)
            catalogPage.focusTitle(reason)
    }
    // Esc: back where the user was; at the first place, up to the tab's start.
    function goBack() {
        if (historyIndex > 0)
            travel(-1)
        else if (tabs.currentIndex === 0)
            libraryPage.select("")
        else if (tabs.currentIndex === 1)
            catalogPage.home()
    }
    // How a place is being opened, and what had the keyboard: the new page shows its focus frame
    // only while the keyboard is in use (InputModality), as Fluent's controls show none for a click.
    function openingReason() {
        const item = activeFocusItem
        if (!travelling && item)
            leaving = { item: item }
        return InputModality.reason
    }
    // Places change after the click that changes them: one record per move, not per property.
    Timer {
        id: rememberLater
        interval: 0
        onTriggered: window.remember()
    }

    // An anime's page: in the library if it is there, otherwise in the catalog. Opened from
    // Downloads or Schedule, its breadcrumb leads back there.
    function openAnime(slug, from) {
        const external = from === "downloads" || from === "schedule"
        if (app.library.contains(slug)) {
            showPage(0)
            libraryPage.select(slug, external ? from : "library")
        } else {
            showPage(1)
            catalogPage.openAnime(slug, external ? from : "catalog")
        }
    }

    function openCatalogGenre(slug) {
        showPage(1)
        if (typeof catalogPage.filterByGenre === "function") {
            catalogPage.filterByGenre(slug)
        } else {
            catalogPage.home()
            app.catalog.clearFilters()
            app.catalog.genre = slug
        }
    }

    function searchCatalog(text) {
        showPage(1)
        catalogPage.search(text)
    }

    function focusSearch() {
        if (tabs.currentIndex === 1) {
            catalogPage.focusSearch()
        } else {
            showPage(0)
            libraryPage.focusSearch()
        }
    }

    width: app.settings.value("window/width", 1280)
    height: app.settings.value("window/height", 820)
    minimumWidth: 820
    minimumHeight: 600
    // main() supplies visibility; construction itself never exposes a native window.
    visible: false
    title: "AnimeHub"
    color: Theme.canvas
    // The brand accent where a control can be used; Fluent's own where it cannot.
    palette.active.accent: Theme.accent
    palette.inactive.accent: Theme.accent
    palette.disabled.accent: Theme.accentDisabled
    palette.highlight: Theme.accent
    palette.window: Theme.canvas
    // What dims the window under a dialog and shades popups; Linux's own is light.
    palette.shadow: "#000000"

    // Post-update version deferred while started hidden in the tray so the toast/dialog is seen.
    property string pendingPostUpdateVersion: ""
    function deliverPostUpdate(version) {
        if (!version)
            return
        if (window.app.settings.autoOpenReleaseNotes) {
            changelogDialog.open()
        } else {
            toast.show("AnimeHub se ha actualizado a " + version, false, "Ver novedades",
                       () => changelogDialog.open())
        }
    }
    onVisibleChanged: {
        if (visible && pendingPostUpdateVersion !== "") {
            const v = pendingPostUpdateVersion
            pendingPostUpdateVersion = ""
            deliverPostUpdate(v)
        }
    }

    // Open modal dialogs. Their dimming covers the content, not the native title bar, which
    // is darkened by the same amount: Fluent dims with 30 % black per dialog, and the dialogs in
    // AnimeHub's own style (AppDialog, also counted apart) with their veil.
    property int modalLayers: 0
    property int styledLayers: 0
    onModalLayersChanged: tintTitleBar()
    function tintTitleBar() {
        const light = Math.pow(1 - Style.Tokens.veil.a, styledLayers)
                      * Math.pow(0.7, modalLayers - styledLayers)
        const dimming = Qt.rgba(0, 0, 0, 1 - light)
        app.tintTitleBar(window, Qt.tint(Theme.pane, dimming), Qt.tint(Theme.ink, dimming))
    }

    Binding {
        target: Style.Tokens
        property: "keyboardInUse"
        value: InputModality.keyboard
    }

    // INI settings come back as text.
    function showAsLeft() {
        if (smokeHidden)
            return
        if (String(app.settings.value("window/maximized", false)) === "true")
            showMaximized()
        else
            show()
    }

    Component.onCompleted: {
        // It opens on the page it was left on.
        const page = Number(app.settings.value("window/page", 0))
        tabs.currentIndex = page >= 0 && page <= 3 ? page : 0
        rememberLater.restart()
        tintTitleBar()
        // Started in the tray, it stays hidden until asked for.
        if (visible)
            showAsLeft()
    }

    onClosing: close => {
        app.settings.setValue("window/maximized", visibility === Window.Maximized)
        if (visibility !== Window.Maximized) {
            app.settings.setValue("window/width", width)
            app.settings.setValue("window/height", height)
        }
        if (app.quitting) {
            close.accepted = true
            return
        }
        close.accepted = false
        app.requestClose()
    }

    Connections {
        target: window.app
        function onShowRequested() {
            if (window.smokeHidden)
                return
            if (!window.visible)
                window.showAsLeft()
            window.raise()
            window.requestActivate()
        }
        function onHideRequested() { window.hide() }
        function onCloseDecisionNeeded() { closeDialog.open() }
        function onAnimeRequested(slug) { window.openAnime(slug) }
        function onPageRequested(page) {
            window.showPage(page)
            if (page === 0)
                libraryPage.select("")
        }
    }

    header: Rectangle {
        implicitHeight: 48
        color: Theme.pane

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 8
            spacing: 8

            TabBar {
                id: tabs
                Layout.alignment: Qt.AlignBottom
                background: null
                onCurrentIndexChanged: {
                    window.app.settings.setValue("window/page", currentIndex)
                    rememberLater.restart()
                }
                // The tab of the page on view takes that page back to its start, as in Steam.
                PageTab {
                    text: "Biblioteca"
                    onReselected: libraryPage.select("")
                }
                PageTab {
                    text: "Catálogo"
                    onReselected: catalogPage.home()
                }
                PageTab { text: "Horario" }
                PageTab { text: "Descargas" }
            }

            Item { Layout.fillWidth: true }

            AbstractButton {
                id: updateHeaderPill
                objectName: "updateHeaderPill"
                visible: window.app.updater.pillVisible
                Layout.alignment: Qt.AlignVCenter
                implicitHeight: 28
                implicitWidth: pillRow.implicitWidth + leftPadding + rightPadding
                padding: 0
                leftPadding: 11
                rightPadding: 12
                hoverEnabled: true
                focusPolicy: Qt.StrongFocus
                activeFocusOnTab: true
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    updateHeaderPill.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    updateHeaderPill.click()
                }
                Accessible.role: Accessible.Button
                Accessible.name: window.app.updater.pillLabel
                Accessible.onPressAction: click()
                ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard))
                                 && window.app.updater.pillTooltip !== ""
                ToolTip.delay: Theme.tooltipDelay
                ToolTip.timeout: Theme.tooltipTimeout
                ToolTip.text: window.app.updater.pillTooltip
                onClicked: window.app.updater.handlePillClick()

                background: Rectangle {
                    radius: 14
                    color: updateHeaderPill.down
                           ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.28)
                           : updateHeaderPill.hovered
                             ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                             : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.13)
                    border.width: 1
                    border.color: updateHeaderPill.hovered
                                  ? Qt.rgba(Theme.accentText.r, Theme.accentText.g, Theme.accentText.b, 0.55)
                                  : Qt.rgba(Theme.accentText.r, Theme.accentText.g, Theme.accentText.b, 0.30)
                    Behavior on color { ColorAnimation { duration: 110 } }
                }

                contentItem: RowLayout {
                    id: pillRow
                    spacing: 6

                    Glyph {
                        Layout.alignment: Qt.AlignVCenter
                        glyph: window.app.updater.pillIcon
                        size: 12
                        color: Theme.accentText
                    }

                    Label {
                        Layout.alignment: Qt.AlignVCenter
                        text: window.app.updater.pillLabel
                        color: Theme.accentText
                        font.pixelSize: Theme.caption
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        Accessible.ignored: true
                    }
                }

                FocusFrame {
                    visible: updateHeaderPill.activeFocus && InputModality.keyboard
                    radiusInside: 14
                }
            }

            ToolButton {
                id: settingsButton
                icon.source: Theme.source(Theme.icon.settings)
                display: AbstractButton.IconOnly
                text: "Ajustes"
                Accessible.onPressAction: settingsButton.click()
                ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                ToolTip.delay: Theme.tooltipDelay
                ToolTip.timeout: Theme.tooltipTimeout
                ToolTip.text: window.app.updater.hasUnreadReleaseNotes
                              ? "Ajustes (hay novedades sin leer)" : "Ajustes (Ctrl+,)"

                Rectangle {
                    visible: window.app.updater.hasUnreadReleaseNotes
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.topMargin: 6
                    anchors.rightMargin: 6
                    width: 7
                    height: 7
                    radius: 3.5
                    color: Theme.accent
                }
                onClicked: settingsDialog.open()
            }
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: Theme.stroke
        }
    }

    StackLayout {
        anchors.fill: parent
        currentIndex: tabs.currentIndex

        LibraryPage {
            id: libraryPage
            objectName: "libraryPage"
            app: window.app
            onActionFailed: text => toast.show(text, true)
            onBrowseCatalog: window.showPage(1)
            onSearchCatalog: text => window.searchCatalog(text)
            onBack: window.goBack()
            onOpenSchedule: window.showPage(2)
            onShowDownloads: window.showPage(3)
            onSelectedChanged: rememberLater.restart()
            onSelectedGroupChanged: rememberLater.restart()
            onShowGridChanged: rememberLater.restart()
        }

        CatalogPage {
            id: catalogPage
            objectName: "catalogPage"
            app: window.app
            active: StackLayout.isCurrentItem
            onDepthChanged: rememberLater.restart()
            onBack: window.goBack()
            onShowDownloads: window.showPage(3)
        }

        SchedulePage {
            id: schedulePage
            objectName: "schedulePage"
            app: window.app
            active: StackLayout.isCurrentItem
            onOpenAnime: slug => window.openAnime(slug, "schedule")
        }

        DownloadsPage {
            objectName: "downloadsPage"
            app: window.app
            onBrowseCatalog: window.showPage(1)
            onOpenAnime: slug => window.openAnime(slug, "downloads")
        }
    }

    Connections {
        target: libraryPage
        ignoreUnknownSignals: true
        function onOpenGenre(slug) { window.openCatalogGenre(slug) }
    }
    Connections {
        target: catalogPage
        ignoreUnknownSignals: true
        function onOpenGenre(slug) { window.openCatalogGenre(slug) }
        function onOpenSchedule() { window.showPage(2) }
        function onShowSchedule() { window.showPage(2) }
    }

    // The mouse's side buttons go back and forward, as in Explorer; other buttons pass through.
    MouseArea {
        anchors.fill: parent
        z: 100
        enabled: window.modalLayers === 0
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        onClicked: mouse => window.travel(mouse.button === Qt.BackButton ? -1 : 1)
    }

    footer: DownloadBar {
        id: downloadBar
        downloads: window.app.downloads
        visible: window.app.downloads.barVisible && tabs.currentIndex !== 3
        onClicked: window.showPage(3)
    }

    Toast {
        id: toast
        readonly property bool selectionBarVisible:
            (tabs.currentIndex === 0 && libraryPage.selected !== ""
             && window.app.libraryAnime.episodes.selectedCount > 0)
            || (tabs.currentIndex === 1 && catalogPage.selectionBarVisible)
        bottomInset: (downloadBar.visible ? downloadBar.height : 0)
                     + (selectionBarVisible ? 68 : 0) + 24
    }

    Connections {
        target: window.app
        function onMessage(text, problem) { toast.show(text, problem) }
        function onPostUpdateReady(version) {
            if (!window.visible) {
                window.pendingPostUpdateVersion = version
                return
            }
            window.deliverPostUpdate(version)
        }
    }
    Connections {
        target: window.app.updater
        function onOpenAboutRequested() { settingsDialog.openAt("about") }
        function onRestartConfirmationRequested() { updateRestartDialog.open() }
    }
    Connections {
        target: window.app.libraryAnime
        function onMessage(text, problem) { toast.show(text, problem) }
        function onQueuedHeld(slug, count) {
            toast.show(count === 1 ? "Episodio añadido a la cola"
                                   : count + " episodios añadidos a la cola",
                       false, "Forzar", () => window.app.downloads.forceSeries(slug))
        }
    }
    Connections {
        target: window.app.catalogAnime
        function onMessage(text, problem) { toast.show(text, problem) }
        function onSlugChanged() { rememberLater.restart() }
        function onQueuedHeld(slug, count) {
            toast.show(count === 1 ? "Episodio añadido a la cola"
                                   : count + " episodios añadidos a la cola",
                       false, "Forzar", () => window.app.downloads.forceSeries(slug))
        }
    }
    Connections {
        target: window.app.libraryAnime
        function onUndoable(text) { toast.show(text, false, "Deshacer", () => window.app.libraryAnime.undo()) }
    }
    Connections {
        target: window.app.catalogAnime
        function onUndoable(text) { toast.show(text, false, "Deshacer", () => window.app.catalogAnime.undo()) }
    }
    // Whatever adds an anime (watching it, downloading it, a star) says so, with the way to it.
    Connections {
        target: window.app.libraryAnime
        function onAddedToLibrary(slug, title) {
            toast.show("Añadido a la biblioteca", false, "Abrir", () => window.openAnime(slug))
        }
    }
    Connections {
        target: window.app.catalogAnime
        function onAddedToLibrary(slug, title) {
            toast.show("Añadido a la biblioteca", false, "Abrir", () => window.openAnime(slug))
        }
    }
    Connections {
        target: window.app.downloads
        function onMessage(text, problem) { toast.show(text, problem) }
        function onUndoable(text) { toast.show(text, false, "Deshacer", () => window.app.downloads.undo()) }
    }

    SettingsDialog {
        id: settingsDialog
        app: window.app
        onOpenChangelogRequested: changelogDialog.open()
    }

    ChangelogDialog {
        id: changelogDialog
        updater: window.app.updater
        settings: window.app.settings
        releasesUrl: window.app.releasesUrl
        onOpenExternalRequested: target => window.app.openUrl(target)
    }

    CloseDialog {
        id: closeDialog
        app: window.app
    }

    UpdateRestartDialog {
        id: updateRestartDialog
        app: window.app
    }

    // What follows an episode no enabled server has; it waits while the window is hidden.
    Binding {
        target: window.app.downloads
        property: "windowShown"
        value: window.visible && window.visibility !== Window.Minimized
    }
    Binding {
        target: window.app.library
        property: "windowShown"
        value: window.visible && window.visibility !== Window.Minimized
    }
    // What is on view, so that no notice repeats it.
    Binding {
        target: window.app
        property: "place"
        value: {
            if (tabs.currentIndex === 3)
                return "downloads"
            if (tabs.currentIndex === 1 && catalogPage.depth > 1)
                return "anime/" + window.app.catalogAnime.slug
            if (tabs.currentIndex !== 0 || libraryPage.selectedGroup || libraryPage.showGrid)
                return ""
            return libraryPage.selected ? "anime/" + libraryPage.selected : "library"
        }
    }
    DownloadOffer {
        id: downloadOffer
        downloads: window.app.downloads
        onSetupRequested: jdSetup.begin(0, false)
    }
    JDownloaderSetup {
        id: jdSetup
        app: window.app
    }

    Shortcut { sequence: "Alt+Left"; enabled: window.modalLayers === 0; onActivated: window.travel(-1) }
    Shortcut { sequence: "Alt+Right"; enabled: window.modalLayers === 0; onActivated: window.travel(1) }
    Shortcut { sequence: "Ctrl+1"; enabled: window.modalLayers === 0; onActivated: window.showPage(0) }
    Shortcut { sequence: "Ctrl+2"; enabled: window.modalLayers === 0; onActivated: window.showPage(1) }
    Shortcut { sequence: "Ctrl+3"; enabled: window.modalLayers === 0; onActivated: window.showPage(2) }
    Shortcut { sequence: "Ctrl+4"; enabled: window.modalLayers === 0; onActivated: window.showPage(3) }
    Shortcut { sequences: [StandardKey.Find]; enabled: window.modalLayers === 0; onActivated: window.focusSearch() }
    Shortcut { sequence: "Ctrl+,"; enabled: window.modalLayers === 0; onActivated: settingsDialog.open() }
    Shortcut { sequence: "Ctrl+Q"; enabled: window.modalLayers === 0; onActivated: window.app.quit() }
}
