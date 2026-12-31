import QtQuick
import AnimeHub
import AnimeHub.Controls

// What leads the home: the work it goes on with, over the foot of its art, which the page draws
// behind (Backdrop). Without art of its own, its poster stands beside the words.
Item {
    id: root

    // LibraryModel.featured
    required property var featured

    signal opened(string slug)
    signal acted()
    // → from its controls: on to the cards below it.
    signal next()
    signal menuRequested(Item anchor)

    readonly property bool pictured: String(featured.backdropUrl ?? "") === ""
                                     && String(featured.posterUrl ?? "") !== "" && width >= 520
    // Computed from child implicit heights so hiding the home page never collapses the hero slot.
    readonly property real wordsHeight: title.implicitHeight + detail.implicitHeight
                                        + (progress.value > 0 ? progress.implicitHeight + words.spacing : 0)
                                        + 2 + actions.implicitHeight + 3 * words.spacing

    // The keyboard arrives here from the shelf below: ← from its first card.
    function forceFocus(reason) { title.forceActiveFocus(reason) }

    implicitHeight: Math.max(wordsHeight, pictured ? poster.height : 0)

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menuRequested(null)
    }

    Picture {
        id: poster
        visible: root.pictured
        anchors.bottom: parent.bottom
        width: 132
        height: Math.round(width * 1.42)
        radius: Tokens.pictureRadius
        source: root.pictured ? root.featured.posterUrl : ""
    }

    Column {
        id: words
        x: root.pictured ? poster.width + 24 : 0
        anchors.bottom: parent.bottom
        width: Math.min(root.width - x, 600)
        spacing: 8

        AbstractButton {
            id: title
            width: Math.min(parent.width, Math.ceil(name.implicitWidth))
            focusPolicy: Qt.StrongFocus
            text: root.featured.title ?? ""
            Accessible.name: text + ", " + detail.text
            Accessible.onPressAction: click()
            onClicked: root.opened(root.featured.slug)
            Keys.onReturnPressed: click()
            Keys.onEnterPressed: click()
            Keys.onRightPressed: root.next()
            Keys.onMenuPressed: root.menuRequested(title)
            HoverHandler { cursorShape: Qt.PointingHandCursor }
            ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && name.truncated
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text

            contentItem: Label {
                id: name
                text: title.text
                textFormat: Text.PlainText
                font.family: Tokens.display
                font.pixelSize: words.width >= 560 ? Tokens.heroSize : Tokens.displaySize
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                lineHeight: 0.92
                style: Tokens.dark && !Tokens.contrast ? Text.Raised : Text.Normal
                styleColor: Qt.rgba(0, 0, 0, 0.25)
                Accessible.ignored: true
            }
            background: Item {
                FocusRing { target: title; radiusInside: 4 }
            }
        }
        Label {
            id: detail
            width: parent.width
            text: root.featured.detail ?? ""
            textFormat: Text.PlainText
            color: Tokens.contrast ? Tokens.ink : Qt.alpha(Tokens.ink, 0.86)
            elide: Text.ElideRight
            Accessible.ignored: true
        }
        ProgressBar {
            id: progress
            width: Math.min(parent.width, 280)
            visible: value > 0
            value: Math.max(0, root.featured.progress ?? 0)
            Accessible.name: "Progreso del episodio"
        }
        Item { width: 1; height: 2 }
        Bar {
            id: actions
            Button {
                highlighted: true
                text: root.featured.actionText ?? ""
                icon.source: root.featured.action === "play" ? Theme.source(Theme.icon.play) : ""
                Accessible.name: text + ", " + title.text
                onClicked: root.acted()
                Keys.onRightPressed: root.next()
            }
            Button {
                wanted: root.featured.action === "play" // else the main one opens it
                text: "Ver ficha"
                Accessible.name: "Ver ficha de " + title.text
                onClicked: root.opened(root.featured.slug)
                Keys.onRightPressed: root.next()
            }
        }
    }
}
