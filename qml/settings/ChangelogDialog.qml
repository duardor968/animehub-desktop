pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import AnimeHub

// Offline-first in-app Changelog viewer showing bundled version history up to the installed
// version. Unread badges stay visible while reading and clear only when the dialog closes.
ModalDialog {
    id: dialog
    objectName: "changelogDialog"

    required property UpdateView updater
    required property AppSettings settings
    required property url releasesUrl

    signal openExternalRequested(url target)

    readonly property bool hasEntries: dialog.updater.releaseNotesHistory.length > 0
    readonly property bool compactFooter: width > 0 && width < 540

    width: Math.min(680, parent ? Math.max(360, parent.width - 72) : 680)
    height: Math.min(580, parent ? Math.max(320, parent.height - 84) : 580)
    padding: 0
    topPadding: 0
    bottomPadding: 0
    leftPadding: 0
    rightPadding: 0
    title: "Novedades"
    header: null
    footer: null
    focus: true

    onAboutToShow: autoOpenCheck.syncChecked()
    onOpened: {
        if (dialog.hasEntries)
            releaseList.positionViewAtBeginning()
        closeButton.forceActiveFocus(InputModality.reason)
    }
    // Advance lastSeenReleaseVersion ONLY on close so "Nuevo" badges stay visible while reading.
    onClosed: dialog.updater.markReleaseNotesSeen()

    component StatusPill: Rectangle {
        id: pill
        required property string labelText
        required property color fillColor
        required property color strokeColor
        required property color inkColor

        implicitWidth: Math.ceil(pillLabel.implicitWidth) + 14
        implicitHeight: 20
        radius: 10
        color: fillColor
        border.width: 1
        border.color: strokeColor

        Label {
            id: pillLabel
            anchors.centerIn: parent
            text: pill.labelText
            textFormat: Text.PlainText
            color: pill.inkColor
            font.pixelSize: Theme.micro
            font.weight: Font.DemiBold
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Keys.onPressed: event => {
            if (!dialog.hasEntries || releaseList.contentHeight <= releaseList.height)
                return
            const minY = releaseList.originY - releaseList.topMargin
            const maxY = Math.max(minY, releaseList.originY + releaseList.contentHeight
                                        + releaseList.bottomMargin - releaseList.height)
            const step = Math.max(120, Math.round(releaseList.height * 0.8))
            if (event.key === Qt.Key_PageDown) {
                releaseList.contentY = Math.min(maxY, releaseList.contentY + step)
                event.accepted = true
            } else if (event.key === Qt.Key_PageUp) {
                releaseList.contentY = Math.max(minY, releaseList.contentY - step)
                event.accepted = true
            }
        }

        // Header bar: title + top-right close button.
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 14
            Layout.bottomMargin: 12
            Layout.leftMargin: 24
            Layout.rightMargin: 12
            spacing: 12

            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: "Novedades"
                textFormat: Text.PlainText
                color: Theme.ink
                font.pixelSize: Theme.heading
                font.weight: Font.DemiBold
                elide: Text.ElideRight
                Accessible.role: Accessible.Heading
            }

            ToolButton {
                id: closeHeaderButton
                objectName: "changelogCloseHeaderButton"
                text: "Cerrar"
                display: AbstractButton.IconOnly
                icon.source: Theme.source(Theme.icon.cancel)
                ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                ToolTip.delay: Theme.tooltipDelay
                ToolTip.timeout: Theme.tooltipTimeout
                ToolTip.text: "Cerrar (Esc)"
                Accessible.name: "Cerrar novedades"
                Accessible.onPressAction: closeHeaderButton.click()
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    closeHeaderButton.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    closeHeaderButton.click()
                }
                onClicked: dialog.close()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 1
            Layout.rightMargin: 1
            Layout.preferredHeight: 1
            color: Theme.stroke
        }

        // Body: scrollable reverse-chronological release cards or empty fallback.
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0

            ListView {
                id: releaseList
                objectName: "changelogList"
                anchors.fill: parent
                visible: dialog.hasEntries
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: dialog.updater.releaseNotesHistory
                spacing: 12
                topMargin: 16
                bottomMargin: 20
                Accessible.role: Accessible.List
                Accessible.name: "Historial de versiones"

                ScrollBar.vertical: ScrollBar {
                    policy: releaseList.contentHeight > releaseList.height
                            ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
                }

                delegate: Item {
                    id: entryDelegate
                    required property var modelData

                    readonly property string entryVersion: String(modelData.version || "")
                    readonly property string entryDateLabel: String(modelData.dateLabel || "")
                    readonly property string entryNotesHtml: String(modelData.notesHtml || "")
                    readonly property bool entryIsCurrent: Boolean(modelData.isCurrent)
                    readonly property bool entryIsNew: Boolean(modelData.isNew)

                    width: releaseList.width
                    implicitHeight: card.implicitHeight
                    height: implicitHeight

                    Rectangle {
                        id: card
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 24
                        anchors.rightMargin: 24
                        implicitHeight: cardColumn.implicitHeight + 28
                        height: implicitHeight
                        radius: Theme.radiusLg
                        color: entryDelegate.entryIsNew
                               ? Qt.tint(Theme.raised,
                                         Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.07))
                               : Theme.raised
                        border.width: 1
                        border.color: entryDelegate.entryIsNew
                                      ? Qt.rgba(Theme.accentText.r, Theme.accentText.g,
                                                Theme.accentText.b, 0.32)
                                      : Theme.stroke

                        ColumnLayout {
                            id: cardColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 14
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Label {
                                    text: "v" + entryDelegate.entryVersion
                                    textFormat: Text.PlainText
                                    color: Theme.ink
                                    font.pixelSize: Theme.subheading
                                    font.weight: Font.DemiBold
                                    Accessible.role: Accessible.Heading
                                }

                                StatusPill {
                                    visible: entryDelegate.entryIsCurrent
                                    labelText: "Actual"
                                    fillColor: Qt.rgba(Theme.success.r, Theme.success.g,
                                                       Theme.success.b, 0.15)
                                    strokeColor: Qt.rgba(Theme.success.r, Theme.success.g,
                                                         Theme.success.b, 0.35)
                                    inkColor: Theme.success
                                }

                                StatusPill {
                                    visible: entryDelegate.entryIsNew
                                    labelText: "Nuevo"
                                    fillColor: Qt.rgba(Theme.accent.r, Theme.accent.g,
                                                       Theme.accent.b, 0.18)
                                    strokeColor: Qt.rgba(Theme.accentText.r, Theme.accentText.g,
                                                         Theme.accentText.b, 0.38)
                                    inkColor: Theme.accentText
                                }

                                Item {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                }

                                Label {
                                    visible: entryDelegate.entryDateLabel !== ""
                                    text: entryDelegate.entryDateLabel
                                    textFormat: Text.PlainText
                                    color: Theme.muted
                                    font.pixelSize: Theme.caption
                                }
                            }

                            Label {
                                visible: entryDelegate.entryNotesHtml !== ""
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: entryDelegate.entryNotesHtml
                                textFormat: Text.RichText
                                wrapMode: Text.WordWrap
                                color: Theme.ink
                                font.pixelSize: Theme.small
                                lineHeight: 1.45
                                lineHeightMode: Text.ProportionalHeight
                            }
                        }
                    }
                }
            }

            ColumnLayout {
                id: emptyState
                objectName: "changelogEmptyState"
                anchors.centerIn: parent
                width: Math.min(parent.width - 64, 360)
                visible: !dialog.hasEntries
                spacing: 12

                Glyph {
                    Layout.alignment: Qt.AlignHCenter
                    glyph: Theme.icon.info
                    size: 28
                    color: Theme.faint
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: "No hay historial local disponible."
                    textFormat: Text.PlainText
                    color: Theme.muted
                    font.pixelSize: Theme.body
                }

                Button {
                    id: emptyGithubButton
                    objectName: "changelogEmptyGithubButton"
                    Layout.alignment: Qt.AlignHCenter
                    text: "Ver en GitHub"
                    icon.source: Theme.source(Theme.icon.openExternal)
                    icon.width: 13
                    icon.height: 13
                    Accessible.name: "Ver historial de versiones en GitHub"
                    Accessible.onPressAction: emptyGithubButton.click()
                    Keys.onReturnPressed: event => {
                        event.accepted = true
                        emptyGithubButton.click()
                    }
                    Keys.onEnterPressed: event => {
                        event.accepted = true
                        emptyGithubButton.click()
                    }
                    onClicked: dialog.openExternalRequested(dialog.releasesUrl)
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 1
            Layout.rightMargin: 1
            Layout.preferredHeight: 1
            color: Theme.stroke
        }

        // Footer bar on Fluent's lower dialog band.
        Rectangle {
            id: footerBar
            Layout.fillWidth: true
            Layout.leftMargin: 1
            Layout.rightMargin: 1
            Layout.bottomMargin: 1
            Layout.preferredHeight: footerLayout.implicitHeight + 20
            color: dialog.palette.window
            bottomLeftRadius: 7
            bottomRightRadius: 7

            GridLayout {
                id: footerLayout
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 20
                columns: dialog.compactFooter ? 1 : 2
                columnSpacing: 12
                rowSpacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: 10

                    Button {
                        id: githubButton
                        objectName: "changelogGithubButton"
                        flat: true
                        text: "Ver en GitHub"
                        icon.source: Theme.source(Theme.icon.openExternal)
                        icon.width: 12
                        icon.height: 12
                        icon.color: hovered ? Theme.ink : Theme.muted
                        Accessible.name: "Ver historial de versiones en GitHub"
                        Accessible.onPressAction: githubButton.click()
                        Keys.onReturnPressed: event => {
                            event.accepted = true
                            githubButton.click()
                        }
                        Keys.onEnterPressed: event => {
                            event.accepted = true
                            githubButton.click()
                        }
                        onClicked: dialog.openExternalRequested(dialog.releasesUrl)
                    }

                    CheckBox {
                        id: autoOpenCheck
                        objectName: "changelogAutoOpenCheck"
                        // Synced via helper property instead of a direct `checked:` binding so user
                        // clicks never break future updates from SettingsDialog.
                        property bool syncedChecked: dialog.settings.autoOpenReleaseNotes

                        function syncChecked() {
                            if (checked !== syncedChecked)
                                checked = syncedChecked
                        }

                        text: "Mostrar novedades al actualizar"
                        font.pixelSize: Theme.caption
                        spacing: 8
                        padding: 0
                        indicator: Rectangle {
                            x: autoOpenCheck.leftPadding
                            y: autoOpenCheck.topPadding + Math.round((autoOpenCheck.availableHeight - height) / 2)
                            implicitWidth: 18
                            implicitHeight: 18
                            radius: Theme.radiusSm
                            color: autoOpenCheck.checked
                                   ? (autoOpenCheck.down ? Qt.darker(Theme.accent, 1.15) : Theme.accent)
                                   : (autoOpenCheck.hovered ? Theme.hover : Theme.canvas)
                            border.width: autoOpenCheck.checked ? 0 : 1
                            border.color: autoOpenCheck.hovered ? Theme.muted : Theme.stroke

                            Glyph {
                                anchors.centerIn: parent
                                visible: autoOpenCheck.checked
                                glyph: Theme.icon.check
                                size: 11
                                color: Theme.accentInk
                            }
                        }
                        Component.onCompleted: syncChecked()
                        onSyncedCheckedChanged: syncChecked()
                        onToggled: {
                            dialog.settings.autoOpenReleaseNotes = checked
                            syncChecked()
                        }
                        Accessible.name: text
                        Accessible.onPressAction: autoOpenCheck.click()
                        Keys.onReturnPressed: event => {
                            event.accepted = true
                            autoOpenCheck.click()
                        }
                        Keys.onEnterPressed: event => {
                            event.accepted = true
                            autoOpenCheck.click()
                        }
                    }

                    Item {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                    }
                }

                AccentButton {
                    id: closeButton
                    objectName: "changelogCloseButton"
                    Layout.alignment: dialog.compactFooter ? Qt.AlignRight : Qt.AlignVCenter
                    text: "Cerrar"
                    fontPixelSize: Theme.small
                    implicitHeight: 32
                    leftPadding: 16
                    rightPadding: 16
                    Accessible.name: "Cerrar novedades"
                    onClicked: dialog.close()
                }
            }
        }
    }
}
