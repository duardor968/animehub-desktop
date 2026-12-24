pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Novedades: the versions on the left, newest first, and what the chosen one brought. It comes with
// the app, so it needs no connection. What is new stays marked while reading, until it closes.
ModalDialog {
    id: dialog
    objectName: "changelogDialog"

    required property UpdateView updater
    required property url releasesUrl

    signal openExternalRequested(url target)

    readonly property var versions: updater.releaseNotesHistory
    readonly property var entry: versions[list.currentIndex] ?? null

    width: Math.min(760, parent ? parent.width - 48 : 760)
    height: Math.min(560, parent ? parent.height - 64 : 560)
    title: "Novedades"
    bottomPadding: 16
    onAboutToShow: {
        list.currentIndex = 0
        list.positionViewAtBeginning()
    }
    onOpened: (versions.length > 0 ? list : closeButton).forceActiveFocus(InputModality.reason)
    onClosed: updater.markReleaseNotesSeen()

    RowLayout {
        anchors.fill: parent
        visible: dialog.versions.length > 0
        spacing: 24

        ListView {
            id: list
            objectName: "changelogList"

            Layout.preferredWidth: 164
            Layout.fillHeight: true
            // By number: what changes in a version keeps the one being read.
            model: dialog.versions.length
            clip: true
            spacing: 2
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: true
            activeFocusOnTab: true
            highlightMoveDuration: 0
            onCurrentIndexChanged: notes.scrollBy(-notes.contentHeight)
            Accessible.role: Accessible.List
            Accessible.name: "Versiones"
            Keys.onPressed: event => {
                const step = notes.height * 0.8
                if (event.key === Qt.Key_PageDown || event.key === Qt.Key_PageUp) {
                    notes.scrollBy(event.key === Qt.Key_PageDown ? step : -step)
                    event.accepted = true
                }
            }
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }

            delegate: ItemDelegate {
                id: version

                required property int index
                readonly property var row: dialog.versions[index] ?? ({})
                readonly property string badge: row.isCurrent ? "Actual" : row.isNew ? "Nueva" : ""

                // Clear of the bar while there is more than fits.
                width: list.width - (list.contentHeight > list.height ? 12 : 0)
                implicitHeight: 38
                text: row.version ?? ""
                highlighted: ListView.isCurrentItem
                // The list holds the focus for the arrow keys; Tab goes on to the notes.
                focus: ListView.isCurrentItem
                focusPolicy: Qt.ClickFocus
                Accessible.name: "Versión " + text + (badge !== "" ? ", " + badge : "")
                onClicked: list.currentIndex = index

                Label {
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: version.badge
                    color: version.badge === "Nueva" ? Tokens.accentText : Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    font.weight: version.badge === "Nueva" ? Font.DemiBold : Font.Normal
                    Accessible.ignored: true
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    text: "AnimeHub " + (dialog.entry?.version ?? "")
                    font.family: Tokens.display
                    font.pixelSize: Tokens.sectionSize
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Accessible.role: Accessible.Heading
                }
                Label {
                    text: dialog.entry?.dateLabel ?? ""
                    color: Tokens.muted
                    font.pixelSize: Tokens.metaSize
                }
            }
            ScrollView {
                id: notes

                function scrollBy(step) {
                    const view = contentItem as Flickable
                    view.contentY = Math.max(0, Math.min(view.contentHeight - view.height, view.contentY + step))
                }

                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                rightPadding: 14
                clip: true
                activeFocusOnTab: true
                ScrollBar.vertical.policy: ScrollBar.AlwaysOn
                Accessible.name: "Novedades de la versión " + (dialog.entry?.version ?? "")
                Keys.onDownPressed: scrollBy(48)
                Keys.onUpPressed: scrollBy(-48)
                Keys.onPressed: event => {
                    if (event.key === Qt.Key_PageDown || event.key === Qt.Key_PageUp) {
                        scrollBy((event.key === Qt.Key_PageDown ? 0.8 : -0.8) * height)
                        event.accepted = true
                    }
                }

                Label {
                    width: notes.availableWidth
                    text: dialog.entry?.notesHtml ?? ""
                    textFormat: Text.RichText
                    wrapMode: Text.Wrap
                    color: Tokens.secondary
                    lineHeight: 1.35
                }
            }
        }
    }

    EmptyState {
        objectName: "changelogEmptyState"
        anchors.centerIn: parent
        width: Math.min(parent.width, 420)
        visible: dialog.versions.length === 0
        glyph: Theme.icon.info
        title: "Sin novedades guardadas"
        detail: "Esta copia de AnimeHub no trae las notas de sus versiones."
    }

    // Windows order: the main action, then the other one.
    footer: DialogButtonBox {
        defaultButton: closeButton
        Button {
            id: closeButton
            objectName: "changelogCloseButton"
            text: "Cerrar"
            Accessible.name: "Cerrar novedades"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        Button {
            objectName: "changelogGithubButton"
            flat: true
            text: "Ver en GitHub"
            Accessible.name: "Ver las versiones en GitHub"
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            // That of the version on view.
            onClicked: dialog.openExternalRequested(dialog.releasesUrl.toString()
                           .replace(/v[^/]*$/, dialog.entry ? "v" + dialog.entry.version : "$&"))
        }
    }
}
