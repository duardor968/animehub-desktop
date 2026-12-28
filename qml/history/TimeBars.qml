pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// How much was watched, bar by bar, as StatsView and YearView give them. The highest says its time;
// any other says its own under the pointer, or with the arrows, which walk the bars.
Item {
    id: root

    property var bars: []
    property string name
    // The first month of each year says which year it is.
    property bool years: false

    property int walked: -1
    readonly property int pointed: hover.hovered && slot > 0 ? Math.floor(hover.point.position.x / slot) : -1
    readonly property int shown: pointed >= 0 && pointed < bars.length ? pointed
                                 : activeFocus && Tokens.keyboardInUse ? walked : -1
    readonly property real slot: bars.length > 0 ? width / bars.length : 0
    readonly property int labelStep: Math.max(1, Math.ceil(30 / Math.max(1, slot)))
    readonly property int highest: bars.findIndex(bar => bar.timeShare === 1)
    readonly property real base: height - (years ? 40 : 24)
    // Over the highest bar there is room for what it says.
    readonly property real most: base - 58

    function barHeight(share) { return share > 0 ? Math.max(3, Math.round(most * share)) : 0 }
    function told(bar) { return bar.name + ", " + bar.timeText + ", " + bar.episodesText }
    function walk(to) {
        // What is to come has nothing to say.
        let last = bars.length - 1
        while (last > 0 && bars[last].future)
            --last
        walked = Math.max(0, Math.min(to, last))
        if (bars.length > 0)
            Accessible.announce(told(bars[walked]))
    }

    implicitHeight: 232
    activeFocusOnTab: true
    Accessible.role: Accessible.Chart
    Accessible.name: name
    onActiveFocusChanged: if (activeFocus) walk(walked >= 0 ? walked : bars.findIndex(bar => bar.current) >= 0
                                                ? bars.findIndex(bar => bar.current) : highest)
    onBarsChanged: if (walked >= bars.length) walked = -1
    Keys.onPressed: event => {
        const to = ({ [Qt.Key_Left]: walked - 1, [Qt.Key_Right]: walked + 1, [Qt.Key_Home]: 0,
                      [Qt.Key_End]: bars.length - 1 })[event.key]
        if (to === undefined || event.modifiers & Qt.AltModifier)
            return
        event.accepted = true
        walk(to)
    }

    HoverHandler { id: hover }

    Rectangle {
        y: root.base
        width: parent.width
        height: 1
        color: Tokens.hairline
    }

    Repeater {
        model: root.bars.length

        Item {
            id: place

            required property int index
            readonly property var bar: root.bars[index] ?? ({ watchedMs: 0, timeShare: 0, label: "", name: "", timeText: "", episodesText: "" })
            readonly property bool labelled: index % root.labelStep === 0
            readonly property string year: (/\d{4}$/.exec(bar.name) ?? [""])[0]

            x: index * root.slot
            width: root.slot
            height: root.height
            Accessible.role: Accessible.StaticText
            Accessible.name: root.told(bar)

            Rectangle {
                // What moves is the share: the room it is a part of is given at once.
                property real share: place.bar.timeShare
                anchors.horizontalCenter: parent.horizontalCenter
                y: root.base - height
                width: Math.max(2, Math.min(28, root.slot - Math.max(2, root.slot * 0.3)))
                height: root.barHeight(share)
                topLeftRadius: Math.min(4, width / 2, height)
                topRightRadius: topLeftRadius
                color: Tokens.accent
                opacity: root.shown < 0 || root.shown === place.index ? 1 : 0.45
                Behavior on share { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
                Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
            }
            Label {
                visible: place.labelled
                anchors.horizontalCenter: parent.horizontalCenter
                y: root.base + 7
                text: place.bar.label
                color: place.bar.current || root.shown === place.index ? Tokens.ink
                       : place.bar.future ? Tokens.inkAt(0.40) : Tokens.muted
                font.pixelSize: Tokens.metaSize
                font.weight: place.bar.current ? Font.DemiBold : Font.Normal
                Accessible.ignored: true
            }
            Label {
                visible: root.years && place.year !== ""
                         && (place.index === 0 || place.year !== (/\d{4}$/.exec(root.bars[place.index - 1].name) ?? [""])[0])
                x: Math.max(0, (parent.width - width) / 2)
                y: root.base + 23
                text: place.year
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
        }
    }

    Label {
        visible: root.shown < 0 && root.highest >= 0
        x: Math.max(0, Math.min(root.width - width, (root.highest + 0.5) * root.slot - width / 2))
        y: root.base - root.most - height - 5
        text: root.highest >= 0 ? root.bars[root.highest].timeText : ""
        color: Tokens.secondary
        font.pixelSize: Tokens.metaSize
        font.weight: Font.DemiBold
        Accessible.ignored: true
    }

    // What the bar in hand says, over it.
    Item {
        readonly property var bar: root.shown >= 0 && root.shown < root.bars.length ? root.bars[root.shown] : null

        visible: bar !== null && !bar.future
        x: Math.round(Math.max(0, Math.min(root.width - width, (root.shown + 0.5) * root.slot - width / 2)))
        y: Math.round(Math.max(0, root.base - (bar ? root.barHeight(bar.timeShare) : 0) - height - 8))
        width: words.width + 24
        height: words.height + 14
        Accessible.ignored: true

        Surface {
            anchors.fill: parent
            radius: 8
            blur: 14
            drop: 4
            strength: Tokens.dark ? 0.45 : 0.18
        }
        Column {
            id: words
            x: 12
            y: 6
            spacing: 1

            Label {
                text: parent.parent.bar?.timeText ?? ""
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
            Label {
                readonly property var bar: parent.parent.bar
                text: bar ? bar.name + " · " + bar.episodesText : ""
                color: Tokens.secondary
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
        }
    }

    FocusRing { target: root; radiusInside: 8; anchors.margins: -8 }
}
