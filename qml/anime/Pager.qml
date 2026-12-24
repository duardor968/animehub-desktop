import QtQuick
import AnimeHub
import AnimeHub.Controls

// Under the last row of a long series: on to the next span, or back.
Row {
    id: root

    required property EpisodeModel episodes

    signal moved()

    function go(page) {
        episodes.page = page
        moved()
    }

    spacing: 4

    ToolButton {
        enabled: root.episodes.page > 0
        icon.source: Theme.source(Theme.icon.chevronLeft)
        icon.width: 14
        display: AbstractButton.IconOnly
        text: "Episodios anteriores"
        onClicked: root.go(root.episodes.page - 1)
    }
    PageBox {
        episodes: root.episodes
        onMoved: root.moved()
    }
    ToolButton {
        enabled: root.episodes.page < root.episodes.pageCount - 1
        icon.source: Theme.source(Theme.icon.chevronRight)
        icon.width: 14
        display: AbstractButton.IconOnly
        text: "Episodios siguientes"
        onClicked: root.go(root.episodes.page + 1)
    }
}
