pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Novedades: every version in one page, newest first, and their list on the left, which marks the one
// being read and takes to any of them. It comes with the app, so it needs no connection. What is new
// stays marked while reading, until it closes.
ModalDialog {
    id: dialog
    objectName: "changelogDialog"

    required property UpdateView updater
    required property url releasesUrl

    signal openExternalRequested(url target)

    readonly property var versions: updater.releaseNotesHistory

    // Of the badges: what is new stands out.
    function badgeOf(row) { return row.isCurrent ? "Actual" : row.isNew ? "Nueva" : "" }

    width: Math.min(760, parent ? parent.width - 48 : 760)
    height: Math.min(560, parent ? parent.height - 64 : 560)
    title: "Novedades"
    bottomPadding: 16
    onAboutToShow: notes.restart()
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
            // The arrows go to a version; reading on only marks it.
            onCurrentIndexChanged: if (!notes.marking) notes.open(currentIndex)
            Accessible.role: Accessible.List
            Accessible.name: "Versiones"
            Keys.onPressed: event => notes.turnPage(event)
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }

            delegate: ItemDelegate {
                id: version

                required property int index
                readonly property var row: dialog.versions[index] ?? ({})
                readonly property string badge: dialog.badgeOf(row)

                // Clear of the bar while there is more than fits.
                width: list.width - (list.contentHeight > list.height ? 12 : 0)
                implicitHeight: 38
                text: row.version ?? ""
                highlighted: ListView.isCurrentItem
                // The list holds the focus for the arrow keys; Tab goes on to the notes.
                focus: ListView.isCurrentItem
                focusPolicy: Qt.ClickFocus
                Accessible.name: "Versión " + text + (badge !== "" ? ", " + badge : "")
                onClicked: {
                    notes.mark(index)
                    notes.open(index) // also the one already marked, from the middle of it
                }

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

        ListView {
            id: notes
            objectName: "changelogNotes"

            // The list is following what is read; and it was asked for a version, which stays marked
            // until the page moves by itself.
            property bool marking: false
            property bool asked: false
            readonly property real end: originY + Math.max(0, contentHeight - height)

            function within(y) { return Math.max(originY, Math.min(y, end)) }
            function restart() {
                glide.stop()
                positionViewAtBeginning()
                mark(0)
                list.positionViewAtBeginning()
            }
            function mark(index) {
                marking = true
                list.currentIndex = index
                marking = false
            }
            // Where a version is, if it is near.
            function near(index) {
                const item = itemAtIndex(index)
                return item && Math.abs(item.y - contentY) < 2 * height ? item : null
            }
            // One that is near slides in; one that is far is there.
            function open(index) {
                const item = near(index)
                if (!item)
                    glide.stop()
                asked = true
                if (item)
                    glide.from(contentY, item.y)
                else
                    positionViewAtIndex(index, ListView.Beginning)
            }
            function scrollBy(step) {
                asked = false
                follow()
                glide.from(contentY, (glide.running ? glide.goal : contentY) + step)
            }
            // To one end: where it is, is known once the version there has been made.
            function leaveFor(index) {
                glide.stop()
                follow()
                if (near(index))
                    glide.from(contentY, index === 0 ? originY : end)
                else if (index === 0)
                    positionViewAtBeginning()
                else
                    positionViewAtEnd()
            }
            function turnPage(event) {
                event.accepted = true
                if (event.key === Qt.Key_PageDown)
                    scrollBy(0.8 * height)
                else if (event.key === Qt.Key_PageUp)
                    scrollBy(-0.8 * height)
                else if (event.key === Qt.Key_Home)
                    leaveFor(0)
                else if (event.key === Qt.Key_End)
                    leaveFor(count - 1)
                else
                    event.accepted = false
            }
            // The one being read is that of the first lines on view. The last ones never get there: over
            // the last stretch, the line that counts goes down to the foot of the page.
            function follow() {
                if (asked || count === 0)
                    return
                const late = Math.max(0, 1 - (end - contentY) / Math.max(1, height))
                const index = indexAt(0, contentY + 32 + late * (height - 64))
                if (index >= 0)
                    mark(index)
            }

            Layout.fillWidth: true
            Layout.fillHeight: true
            // By number, as the list; nothing of it while the dialog is closed.
            model: dialog.visible ? dialog.versions.length : 0
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            // Only those on view are made to open it, and the rest in its spare time: how long the
            // page is, which the bar shows, is a guess until then. Enough for some sixty versions.
            cacheBuffer: 32000
            // A page to read: none of its versions has the keyboard, which would bring that one on
            // view. A list makes one the current one with each new count.
            currentIndex: -1
            onCurrentIndexChanged: {
                if (currentItem)
                    currentItem.focus = false
                currentIndex = -1
            }
            highlightFollowsCurrentItem: false
            keyNavigationEnabled: false
            activeFocusOnTab: true
            Accessible.role: Accessible.List
            Accessible.name: "Novedades de cada versión"
            Keys.onDownPressed: scrollBy(48)
            Keys.onUpPressed: scrollBy(-48)
            Keys.onPressed: event => turnPage(event)
            onContentYChanged: follow()
            // The wheel or the bar takes over from whatever was moving it.
            onMovingChanged: if (moving) glide.stop()
            ScrollBar.vertical: ScrollBar {
                policy: ScrollBar.AlwaysOn
                onPressedChanged: if (pressed) glide.stop()
            }

            Glide {
                id: glide

                function from(place, goal) {
                    if (!running)
                        put(place)
                    go(notes.within(goal))
                }
                function stop() {
                    notes.asked = false
                    put(notes.contentY)
                }
                onValueChanged: notes.contentY = notes.within(value)
            }

            delegate: Item {
                id: section

                required property int index
                readonly property var row: dialog.versions[index] ?? ({})
                readonly property string badge: dialog.badgeOf(row)

                width: notes.width - 14
                height: body.height + (index < notes.count - 1 ? 36 : ring)
                // The keyboard's ring round the link, whole inside the page.
                readonly property int ring: 5

                Column {
                    id: body
                    x: section.ring
                    width: parent.width - x
                    spacing: 10

                    Item {
                        width: parent.width
                        height: number.height

                        Label {
                            id: number
                            text: section.row.version ?? ""
                            font.family: Tokens.display
                            font.pixelSize: Tokens.sectionSize
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            Accessible.name: "Versión " + text + (section.badge !== "" ? ", " + section.badge : "")
                        }
                        Label {
                            anchors.left: number.right
                            anchors.leftMargin: 10
                            anchors.baseline: number.baseline
                            text: section.badge
                            color: section.badge === "Nueva" ? Tokens.accentText : Tokens.muted
                            font.pixelSize: Tokens.metaSize
                            font.weight: section.badge === "Nueva" ? Font.DemiBold : Font.Normal
                            Accessible.ignored: true
                        }
                        Label {
                            anchors.right: parent.right
                            anchors.baseline: number.baseline
                            text: section.row.dateLabel ?? ""
                            color: Tokens.muted
                            font.pixelSize: Tokens.metaSize
                        }
                    }
                    Label {
                        width: parent.width
                        text: section.row.notesHtml ?? ""
                        textFormat: Text.RichText
                        wrapMode: Text.Wrap
                        color: Tokens.secondary
                        lineHeight: 1.35
                    }
                    LinkText {
                        visible: (section.row.changesUrl ?? "") !== ""
                        text: "Ver todos los cambios"
                        color: Tokens.ink
                        font.weight: Font.DemiBold
                        // One stop for Tab: that of the version being read.
                        focusPolicy: section.index === list.currentIndex ? Qt.StrongFocus : Qt.ClickFocus
                        Accessible.name: text + " de la versión " + (section.row.version ?? "")
                        onClicked: dialog.openExternalRequested(section.row.changesUrl)
                    }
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
            // That of the version being read, once it is there.
            onClicked: {
                const row = dialog.versions[list.currentIndex]
                dialog.openExternalRequested(!row?.changesUrl ? dialog.releasesUrl : dialog.releasesUrl.toString()
                                                                    .replace(/v[^/]*$/, "v" + row.version))
            }
        }
    }
}
