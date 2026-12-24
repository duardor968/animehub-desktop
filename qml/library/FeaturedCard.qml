import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Full-width atmospheric Hero spotlight at the top of LibraryHome: dominant-color ambient glow
// (or real backdrop) behind a crisp poster and clean typography, with primary play and secondary
// details actions side by side — never overlaying buttons on artwork.
Item {
    id: root

    // LibraryModel.featured
    required property var featured
    property bool compact: width > 0 && width < 560

    signal open(string slug)
    signal act(string slug)
    // → from the card: on to the posters below it.
    signal next()

    readonly property int pad: compact ? 16 : 22

    readonly property string kickerPrimary: (featured && featured.actionText === "Empezar")
                                            ? "Empezar a ver" : "Continuar viendo"

    readonly property string kickerMeta: {
        const f = featured ?? ({})
        const parts = []
        if (f.statusText)
            parts.push(f.statusText)
        if ((f.unwatchedOnDisk ?? 0) > 1)
            parts.push(f.unwatchedOnDisk + " episodios en disco")
        return parts.join(" · ")
    }

    readonly property string subtitleText: {
        const f = featured ?? ({})
        const ep = f.episodeLabel ?? ""
        const rem = f.remainingText ?? ""
        const det = f.detail ?? ""
        if (ep !== "" && rem !== "")
            return ep + " · " + rem
        if (ep === "" && rem !== "")
            return rem
        if (det !== "") {
            const sep = det.indexOf(" · ")
            if (ep !== "" && sep >= 0)
                return ep + det.slice(sep)
            return ep !== "" ? ep : det
        }
        return ep
    }

    readonly property string primaryActionText: {
        const f = featured ?? ({})
        const base = f.actionText || "Continuar"
        const ep = (f.episodeLabel ?? "").replace(/^Episodio\s+/, "ep. ")
        return ep !== "" ? base + " " + ep : base
    }

    // The keyboard arrives here from the shelf below (← from its first poster): focus the title
    // control whose `.text` matches `featured.title`.
    function forceFocus(reason) { heroTitleBtn.forceActiveFocus(reason) }

    implicitHeight: Math.max(compact ? 186 : 216, layout.implicitHeight + 2 * pad)

    Backdrop {
        anchors.fill: parent
        source: root.featured?.backdropUrl ?? ""
        fallback: root.featured?.posterUrl ?? ""
    }

    RowLayout {
        id: layout
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: root.pad
        anchors.rightMargin: root.pad
        spacing: root.pad

        // Crisp poster beside the copy, completely clean of overlaid controls.
        Picture {
            id: heroPoster
            Layout.preferredWidth: root.compact ? 102 : 122
            Layout.preferredHeight: root.compact ? 144 : 172
            Layout.alignment: Qt.AlignVCenter
            source: root.featured.posterUrl ?? ""

            TapHandler { onTapped: root.open(root.featured.slug) }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.alignment: Qt.AlignVCenter
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Label {
                    text: root.kickerPrimary
                    color: Theme.accentText
                    font.pixelSize: Theme.caption
                    font.weight: Font.DemiBold
                }

                Label {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    visible: root.kickerMeta !== ""
                    text: "· " + root.kickerMeta
                    color: Theme.muted
                    font.pixelSize: Theme.caption
                    elide: Text.ElideRight
                }
            }

            AbstractButton {
                id: heroTitleBtn

                Layout.fillWidth: true
                padding: 0
                hoverEnabled: true
                focusPolicy: Qt.StrongFocus
                text: root.featured.title ?? ""
                background: Item { FocusRing { target: heroTitleBtn; radiusInside: 4 } }
                onClicked: root.open(root.featured.slug)
                Keys.onReturnPressed: event => { event.accepted = true; clicked() }
                Keys.onEnterPressed: event => { event.accepted = true; clicked() }
                Keys.onRightPressed: root.next()
                Accessible.name: text + (root.subtitleText !== "" ? ", " + root.subtitleText : "")
                Accessible.onPressAction: clicked()
                ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard))
                                 && titleLabel.truncated
                ToolTip.delay: Theme.tooltipDelay
                ToolTip.timeout: Theme.tooltipTimeout
                ToolTip.text: text

                contentItem: Label {
                    id: titleLabel
                    text: heroTitleBtn.text
                    color: Theme.ink
                    font.pixelSize: root.compact ? Theme.heading : 23
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignTop
                    Accessible.ignored: true
                }
            }

            Label {
                Layout.fillWidth: true
                visible: text !== ""
                text: root.subtitleText
                color: Theme.muted
                font.pixelSize: Theme.body
                elide: Text.ElideRight
            }

            ProgressBar {
                Layout.fillWidth: true
                Layout.maximumWidth: 320
                Layout.topMargin: 2
                visible: (root.featured.progress ?? -1) >= 0
                value: root.featured.progress ?? 0
            }

            RowLayout {
                Layout.topMargin: 6
                spacing: 8

                Button {
                    id: playButton
                    highlighted: true
                    text: root.primaryActionText
                    icon.source: Theme.source(Theme.icon.play)
                    onClicked: root.act(root.featured.slug)
                    Keys.onRightPressed: root.next()
                    Accessible.name: text + ", " + (root.featured.title ?? "")
                }

                Button {
                    id: detailsButton
                    visible: root.featured.action !== "open" // what the main one does then
                    text: "Ver ficha"
                    onClicked: root.open(root.featured.slug)
                    Keys.onRightPressed: root.next()
                    Accessible.name: "Ver ficha de " + (root.featured.title ?? "")
                }
            }
        }
    }

    // Card-level keyboard focus frame matching PosterCard, never boxing only the headline text.
    FocusRing { target: heroTitleBtn; radiusInside: Theme.radiusLg }
}
