import QtQuick
import AnimeHub

// An anime of the catalog, in the row of recent episodes or in the grid; both walk their cards with
// the arrows, so the card is no Tab stop of its own.
PosterCard {
    id: root

    required property var model
    required property int index
    // For WorkMenu: no anchor from the pointer.
    signal menuRequested(var work, Item anchor)

    readonly property var work: ({ slug: model.slug, title: model.title, posterUrl: model.posterUrl,
                                   episode: model.episode })

    focusPolicy: Qt.ClickFocus
    text: model.title
    posterUrl: model.posterUrl
    caption: model.caption
    owned: model.owned

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: root.menuRequested(root.work, null)
    }
    Keys.onMenuPressed: root.menuRequested(root.work, root)
}
