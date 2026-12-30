pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The library as posters, a franchise as one with its works behind it, each a press away. Only those
// on view are built, and the grid is one stop for the keyboard, walked with the arrows.
GridView {
    id: root

    required property LibraryModel library
    // Over the posters, scrolling with them.
    property Component heading
    // The chosen works, by slug; none, and a click opens.
    property var picked: ({})
    property bool selecting: false
    // How a franchise shows its works: AppSettings.franchisePosters.
    property string stacking: "side"

    readonly property real span: width - 2 * Theme.section
    readonly property int columns: Theme.posterColumns(span)
    // The franchise whose works are over the next poster, or its own over the one before: the card, which
    // may be in another place, or be gone, by the time it closes.
    property Item fan: null
    readonly property int fanned: fan?.index ?? -1 // qmllint disable missing-property
    property bool leaning: false
    readonly property int cardWidth: Math.floor((span - (columns - 1) * Theme.posterGap) / columns)
    readonly property real veil: Math.max(0, Math.min(1, (contentY - originY) / 60))

    // What the bar of the chosen ones covers.
    readonly property real pinnedBottom: selecting ? 76 : 0

    signal opened(string slug, var group)
    signal acted(string slug, string action)
    signal chosen(string key, var works, bool extend)
    signal menuRequested(var row, Item anchor)

    function toStart() {
        cancelFlick()
        forceLayout()
        contentY = originY
        currentIndex = 0
    }
    // At its start it stays there when the heading grows, as it does for the Archivo.
    property bool started: true
    onContentYChanged: started = contentY < originY + 1
    onOriginYChanged: {
        if (started)
            contentY = originY
    }

    // Where it was the last time it went slowly enough to be read: only there do the works behind a
    // franchise come, not for every one that goes by.
    property real read: 0
    readonly property bool still: read === contentY
    Timer {
        property real last

        interval: 100
        repeat: true
        running: !root.still
        onRunningChanged: last = root.contentY
        onTriggered: {
            if (Math.abs(root.contentY - last) < root.cellHeight / 5)
                root.read = root.contentY
            last = root.contentY
        }
    }

    model: library.posters
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    flickableDirection: Flickable.VerticalFlick
    acceptedButtons: Qt.NoButton
    leftMargin: Theme.section
    bottomMargin: 8 + pinnedBottom
    cellWidth: cardWidth + Theme.posterGap
    cellHeight: Theme.posterCardHeight(cardWidth) + Theme.posterGap
    reuseItems: true
    keyNavigationEnabled: true
    highlightFollowsCurrentItem: false
    Accessible.name: "Animes"
    ScrollBar.vertical: ScrollBar { id: bar; topPadding: Tokens.topBarHeight + 3 }

    readonly property GridPlace place: GridPlace {
        view: root
        columns: root.columns
    }

    header: Loader {
        width: root.span
        sourceComponent: root.heading
    }

    delegate: PosterCard {
        id: card

        required property int index
        required property string slug
        required property string title
        required posterUrl
        required property string key
        required property string line
        required brief
        required property bool bad
        required property bool news
        required property bool isGroup
        required property var groupId
        required property var works
        required inside
        required property string quick
        required property string quickText
        required property real seen

        width: root.cardWidth
        // Tab's stop is the one the arrows are at, not the grid, which would give the keyboard to what
        // had it last: the heading is in it.
        focusPolicy: GridView.isCurrentItem || activeFocus ? Qt.StrongFocus : Qt.ClickFocus
        text: title
        caption: line
        mood: bad ? "bad" : ""
        progress: isGroup ? -1 : seen
        fresh: news
        workCount: works.length
        stacking: root.stacking
        // To the scroll bar, which has the pointer first.
        room: lit || fan?.open ? root.width - bar.width - root.leftMargin - x - width : 0
        still: root.still
        GridView.onPooled: away = true
        GridView.onReused: away = false
        onView: y + height > root.read && y < root.read + root.height
        quickAction: isGroup ? "" : quick
        quickName: quickText
        selectable: true
        selecting: root.selecting
        selected: root.selecting && works.length > 0 && works.every(slug => root.picked[slug] === true)
        partly: root.selecting && !selected && works.some(slug => root.picked[slug] === true)

        onFannedChanged: {
            if (fanned) {
                root.leaning = fan.missing > 0
                root.fan = card
            } else if (root.fan === card) {
                root.fan = null
            }
        }
        covered: root.fanned >= 0 && ((root.fanned === index - 1 && index % root.columns > 0)
                                      || (root.leaning && root.fanned === index + 1))
        picks: selected || partly ? inside.map(work => root.picked[work.slug] === true) : []

        onClicked: {
            root.currentIndex = index
            if (root.selecting)
                root.chosen(key, works, false)
            else
                root.opened(slug, groupId)
        }
        onActed: root.acted(slug, quick)
        onWorkOpened: at => {
            root.currentIndex = index
            root.opened(inside[at].slug, 0)
        }
        onWorkChosen: (at, extend) => take("a:" + inside[at].slug, [inside[at].slug], extend)
        onWorkMenuRequested: (at, anchor) => {
            const work = inside[at]
            root.menuRequested(work ? Object.assign({ key: "a:" + work.slug }, work) : card, anchor)
        }
        // The keyboard comes along, for Esc and the space bar.
        function take(key, works, extend) {
            root.currentIndex = index
            card.forceActiveFocus(Qt.MouseFocusReason)
            root.chosen(key, works, extend)
        }
        onChosen: extend => take(key, works, extend)
        Keys.onSpacePressed: event => root.chosen(key, works, event.modifiers & Qt.ShiftModifier)
        Keys.onMenuPressed: root.menuRequested(card, card)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: root.menuRequested(card, null)
        }
    }
}
