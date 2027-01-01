pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import AnimeHub
import AnimeHub.Controls

// Ajustes by category, as in Steam's and Windows' settings: the categories on the left, one page
// on the right. Every change applies at once; Esc or the close button leave. A page is made the
// first time it is opened and stays as it was left.
ModalDialog {
    id: dialog
    objectName: "settingsDialog"

    required property AppController app

    signal openChangelogRequested()

    // A category shows while it has something to offer: its page, or the file of one that comes
    // apart, when this AnimeHub has it. Its root is a SettingsPage or, when it is a long list,
    // any item with SettingsPage's `app`, `shown` and `margin`.
    readonly property var categories: [
        { key: "general", name: "General", page: generalPage },
        { key: "appearance", name: "Apariencia", page: appearancePage },
        { key: "library", name: "Biblioteca", page: libraryPage },
        { key: "playback", name: "Reproducción", page: playbackPage },
        { key: "downloads", name: "Descargas", page: downloadsPage },
        { key: "storage", name: "Almacenamiento", file: fileOf("StoragePage") },
        { key: "network", name: "Red", page: networkPage },
        { key: "anilist", name: "AniList", file: app.anilist.available ? fileOf("AniListPage") : "" },
        { key: "linked-devices", name: "Dispositivos vinculados", page: linkedDevicesPage },
        { key: "about", name: "Acerca de", page: aboutPage }
    ].filter(category => category.page || category.file)
    readonly property Item currentPage: (sheets.itemAt(nav.currentIndex) as Loader)?.item as Item
    // The category in front, by its key; empty while it is closed.
    readonly property string place: visible ? categories[nav.currentIndex].key : ""
    // At both sides of a page and of its title.
    readonly property int margin: pages.width < 560 ? 24 : 36

    // The file of a type of this module; empty when there is none.
    function fileOf(type) {
        const component = Qt.createComponent("AnimeHub", type)
        return component.status === Component.Ready ? component.url.toString() : ""
    }

    // Opens on the category with that key; false when there is none.
    function openAt(key) {
        const index = categories.findIndex(category => category.key === key)
        if (index < 0)
            return false
        nav.currentIndex = index
        open()
        return true
    }

    // Clear of the window's edges down to its minimum size.
    width: Math.min(960, parent ? parent.width - 48 : 960)
    height: Math.min(680, parent ? parent.height - 40 : 680)
    padding: 0
    topPadding: 0
    bottomPadding: 0
    title: "Ajustes"
    header: null
    footer: null
    onOpened: nav.forceActiveFocus(InputModality.reason)

    Component { id: generalPage; GeneralSettingsPage { app: dialog.app } }
    Component { id: playbackPage; PlaybackSettingsPage { app: dialog.app } }
    Component {
        id: libraryPage
        LibrarySettingsPage {
            app: dialog.app
            backup: dialog.fileOf("BackupSection")
        }
    }
    Component { id: appearancePage; AppearanceSettingsPage { app: dialog.app } }
    Component { id: downloadsPage; DownloadsSettingsPage { app: dialog.app } }
    Component { id: networkPage; NetworkSettingsPage { app: dialog.app } }
    Component { id: linkedDevicesPage; LinkedDevicesPage { app: dialog.app } }
    Component {
        id: aboutPage
        AboutPage {
            app: dialog.app
            onNotesRequested: dialog.openChangelogRequested()
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // The categories, a shade apart from the page.
        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: 232
            Layout.margins: 1
            Layout.rightMargin: 0
            color: Tokens.layer(0.035)
            topLeftRadius: 15
            bottomLeftRadius: 15

            ColumnLayout {
                anchors.fill: parent
                anchors.topMargin: 20
                anchors.bottomMargin: 14
                spacing: 0

                Label {
                    Layout.leftMargin: 22
                    Layout.bottomMargin: 12
                    text: dialog.title
                    font.family: Tokens.display
                    font.pixelSize: Tokens.sectionSize
                    font.weight: Font.DemiBold
                    Accessible.role: Accessible.Heading
                }

                ListView {
                    id: nav
                    objectName: "settingsCategories"

                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.leftMargin: 10
                    Layout.rightMargin: 10
                    spacing: 2
                    model: dialog.categories
                    clip: contentHeight > height
                    interactive: contentHeight > height
                    boundsBehavior: Flickable.StopAtBounds
                    keyNavigationEnabled: true
                    activeFocusOnTab: true
                    focus: true
                    highlightMoveDuration: 0
                    Accessible.role: Accessible.List
                    Accessible.name: "Categorías"
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }
                    WheelScroll {}

                    delegate: ItemDelegate {
                        id: navItem
                        required property int index
                        required property var modelData

                        width: ListView.view.width
                        implicitHeight: 38
                        text: modelData.name
                        highlighted: ListView.isCurrentItem
                        // The list holds the focus for the arrow keys; Tab goes on to the page.
                        focus: ListView.isCurrentItem
                        focusPolicy: Qt.ClickFocus
                        Accessible.name: text + (news.visible ? ", novedades sin leer" : "")
                        onClicked: nav.currentIndex = index

                        Rectangle {
                            id: news
                            visible: navItem.modelData.key === "about"
                                     && dialog.app.updater.hasUnreadReleaseNotes
                            anchors.right: parent.right
                            anchors.rightMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            width: 7
                            height: 7
                            radius: 3.5
                            color: Tokens.accent
                        }
                    }
                }

                // Acerca de says it itself.
                UpdateFoot {
                    Layout.fillWidth: true
                    Layout.leftMargin: 20
                    Layout.rightMargin: 20
                    Layout.topMargin: 14
                    visible: wanted && dialog.categories[nav.currentIndex].key !== "about"
                    updater: dialog.app.updater
                    onNotesRequested: dialog.openChangelogRequested()
                }
            }

            // Under high contrast there are no shades.
            Rectangle {
                visible: Tokens.contrast
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: 1
                color: Tokens.hairline
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            Label {
                Layout.fillWidth: true
                Layout.topMargin: 24
                Layout.bottomMargin: 10
                Layout.leftMargin: dialog.margin
                Layout.rightMargin: 56 // clear of the close button
                text: dialog.categories[nav.currentIndex].name
                font.family: Tokens.display
                font.pixelSize: Tokens.titleSize
                font.weight: Font.DemiBold
                elide: Text.ElideRight
                Accessible.role: Accessible.Heading
            }

            Item {
                id: pages
                objectName: "settingsPages"
                Layout.fillWidth: true
                Layout.fillHeight: true

                Repeater {
                    id: sheets
                    model: dialog.categories

                    Loader {
                        id: sheet

                        required property int index
                        required property var modelData
                        readonly property bool shown: nav.currentIndex === index && dialog.visible

                        function make() {
                            if (modelData.page)
                                sourceComponent = modelData.page
                            else
                                setSource(modelData.file, { app: dialog.app })
                        }

                        anchors.fill: parent
                        visible: nav.currentIndex === index
                        onShownChanged: {
                            if (shown && status === Loader.Null)
                                make()
                        }

                        Binding {
                            when: sheet.status === Loader.Ready
                            target: sheet.item
                            property: "shown"
                            value: sheet.shown
                        }
                        Binding {
                            when: sheet.status === Loader.Ready
                            target: sheet.item
                            property: "margin"
                            value: dialog.margin
                        }
                    }
                }
            }
        }
    }

    // Declared after the pages: last in the Tab order.
    ToolButton {
        anchors.top: parent.top
        anchors.topMargin: 14
        anchors.right: parent.right
        anchors.rightMargin: 14
        text: "Cerrar"
        display: T.AbstractButton.IconOnly
        icon.source: Theme.source(Theme.icon.cancel)
        icon.width: 14
        icon.height: 14
        ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: "Cerrar (Esc)"
        Accessible.name: "Cerrar ajustes"
        onClicked: dialog.close()
    }
}
