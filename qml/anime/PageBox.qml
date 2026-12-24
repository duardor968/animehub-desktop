import QtQuick
import AnimeHub
import AnimeHub.Controls

// The span of episodes on view, fifty at a time.
ComboBox {
    id: root

    required property EpisodeModel episodes

    // The person moved to another span.
    signal moved()

    implicitWidth: 124
    model: episodes.pageLabels
    Accessible.name: "Episodios " + displayText
    onActivated: index => {
        episodes.page = index
        moved()
    }

    // Choosing takes the place of the binding, and other things move the page too.
    currentIndex: episodes.page
    Connections {
        target: root.episodes
        function onPageChanged() { root.currentIndex = root.episodes.page }
    }
}
