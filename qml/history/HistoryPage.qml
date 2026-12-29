import QtQuick
import AnimeHub
import AnimeHub.Controls

// What the person has watched, in the library's third place: the diary, its figures and the year.
// Each part is made the first time it is on view and kept as it was left; its model works only
// while it is seen.
Item {
    id: root

    required property AppController app
    // "history", "statistics" or "year". The page around says which.
    property string tab: "history"
    // The list beside this page: the art of the year goes on under it.
    property real leftZone: 0
    readonly property bool underTabs: true

    signal tabRequested(string tab)
    // `episode`, below 0 when it is not about one.
    signal opened(string slug, real episode)

    readonly property var keys: ["history", "statistics", "year"]
    readonly property real sidePadding: Theme.section
    readonly property real headHeight: head.y + head.height + 8
    // Where each part begins to say that it has nothing: from one to another it stays in its place,
    // however long it is.
    readonly property real emptyTop: headHeight + Math.max(24, (height - headHeight) * 0.4 - 50.8)
    readonly property bool onDiary: visible && tab === "history"
    readonly property bool onStatistics: visible && tab === "statistics"
    readonly property bool onYear: visible && tab === "year"
    readonly property int offered: app.yearInReview.offered

    // Asked for by its name: at the part on view, which is there before what it reads.
    function enter(reason) { tabs.currentItem.forceActiveFocus(reason) }

    // TabBar moves its own index at a click: it is told, never bound.
    function followTab() { tabs.currentIndex = Math.max(0, keys.indexOf(tab)) }
    onTabChanged: followTab()
    Component.onCompleted: followTab()

    Binding { target: root.app.history; property: "active"; value: root.onDiary }
    Binding { target: root.app.stats; property: "active"; value: root.onStatistics }
    Binding { target: root.app.yearInReview; property: "active"; value: root.onYear }

    component Part: Loader {
        property bool shown: false

        anchors.fill: parent
        active: false
        visible: shown
        onShownChanged: if (shown) active = true
        Component.onCompleted: if (shown) active = true
    }

    Part {
        shown: root.tab === "history"
        sourceComponent: HistoryDiary {
            history: root.app.history
            topInset: root.headHeight
            emptyTop: root.emptyTop
            sidePadding: root.sidePadding
            onOpened: (slug, episode) => root.opened(slug, episode)
        }
    }
    Part {
        id: statistics
        shown: root.tab === "statistics"
        sourceComponent: StatisticsPane {
            stats: root.app.stats
            settings: root.app.settings
            topInset: root.headHeight
            emptyTop: root.emptyTop
            sidePadding: root.sidePadding
            onOpened: slug => root.opened(slug, -1)
        }
    }
    Part {
        id: year
        shown: root.tab === "year"
        sourceComponent: YearPane {
            view: root.app.yearInReview
            topInset: root.headHeight
            emptyTop: root.emptyTop
            sidePadding: root.sidePadding
            leftZone: root.leftZone
            onOpened: slug => root.opened(slug, -1)
        }
    }

    // Solid once something is under it, with a soft edge.
    Rectangle {
        readonly property real scrolledBy: root.tab === "statistics" ? (statistics.item as StatisticsPane)?.scrolledBy ?? 0
                                           : root.tab === "year" ? (year.item as YearPane)?.scrolledBy ?? 0 : 0

        width: parent.width
        height: root.headHeight + 14
        visible: opacity > 0
        opacity: Math.max(0, Math.min(1, scrolledBy / 48))
        gradient: Gradient {
            GradientStop { position: 0.0; color: Tokens.canvas }
            GradientStop { position: 0.86; color: Tokens.canvas }
            GradientStop { position: 1.0; color: Qt.alpha(Tokens.canvas, 0) }
        }
    }

    Item {
        id: head

        x: root.sidePadding
        y: Tokens.topBarHeight + 12
        width: parent.width - 2 * root.sidePadding
        height: tabs.height

        TabBar {
            id: tabs

            // The texts, not their boxes, begin at the page's margin.
            x: -12
            width: Math.min(implicitWidth, parent.width + 24)
            Accessible.name: "Historial"
            onCurrentIndexChanged: if (root.keys[currentIndex] !== root.tab) root.tabRequested(root.keys[currentIndex])

            component Section: TabButton {
                font.family: Tokens.display
                font.pixelSize: root.width >= 620 ? Tokens.sectionSize : Tokens.subSize
            }
            Section { text: "Historial" }
            Section { text: "Estadísticas" }
            Section { text: "Resumen de " + (root.app.yearInReview.year || root.offered) }
        }
        Button {
            objectName: "clearHistory"
            anchors.right: parent.right
            anchors.rightMargin: -10
            anchors.verticalCenter: parent.verticalCenter
            visible: root.tab === "history" && root.app.history.count > 0
            flat: true
            text: "Borrar historial"
            onClicked: confirm.ask(root.app.history.clearQuestion, root.app.history.clearDetail,
                                   "Borrar historial", "Cancelar", () => root.app.history.clear(), true)
        }
    }

    ConfirmDialog { id: confirm }
}
