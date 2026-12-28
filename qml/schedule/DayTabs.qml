pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// Monday to Sunday, always in that order, with their dates, and the whole week last, each with how
// many it airs. One Tab stop: ← and → go from one to the next.
TabBar {
    id: root

    // 0 = Monday … 6 = Sunday, 7 the whole week.
    property int day: 0
    property int today: 0
    // The day of the month of each.
    property list<int> dates
    // How many each has, the week's last; nothing until they are known.
    property var counts: []
    property bool compact: false
    // At each side of a tab's text, and before its count.
    readonly property int inset: compact ? 8 : 12
    readonly property int gap: compact ? 4 : 6

    readonly property var names: ["Lunes", "Martes", "Miércoles", "Jueves", "Viernes", "Sábado", "Domingo",
                                  "Toda la semana"]

    // "Jueves 19".
    function dated(day) { return names[day] + (day < 7 ? " " + dates[day] : "") }

    signal chosen(int day)

    function walk(event, day) {
        event.accepted = day >= 0 && day < 8 && day !== root.day
        if (!event.accepted)
            return
        chosen(day)
        itemAt(day).forceActiveFocus(Qt.TabFocusReason)
    }

    Accessible.name: "Días"
    Keys.onLeftPressed: event => walk(event, day - 1)
    Keys.onRightPressed: event => walk(event, day + 1)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Home)
            walk(event, 0)
        else if (event.key === Qt.Key_End)
            walk(event, 7)
    }
    Binding on currentIndex { value: root.day }

    Repeater {
        model: 8

        TabButton {
            id: tab

            required property int index
            readonly property bool isToday: index === root.today
            readonly property bool cut: index < 7 && (isToday || root.compact)
            readonly property string count: root.counts[index] ?? ""

            text: isToday ? "Hoy " + root.dates[index]
                  : cut ? root.names[index].slice(0, 3) + " " + root.dates[index] : root.dated(index)
            // The count goes after the tab's own text, a step quieter.
            horizontalPadding: root.inset
            rightPadding: root.inset + (count !== "" ? counted.implicitWidth + root.gap : 0)
            focusPolicy: index === root.day ? Qt.StrongFocus : Qt.ClickFocus
            Accessible.name: root.dated(index) + (isToday ? ", hoy" : "")
                             + (count === "" ? "" : ", " + count + (count === "1" ? " emisión" : " emisiones"))
            ToolTip.visible: cut && (hovered || (activeFocus && InputModality.keyboard))
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: root.dated(index)
            onClicked: root.chosen(index)

            Label {
                id: counted
                x: tab.width - tab.rightPadding + root.gap
                y: Math.round((tab.height - height) / 2) + 1
                text: tab.count === "" ? "" : "· " + tab.count
                color: tab.checked ? Tokens.secondary : Tokens.muted
                font.pixelSize: Tokens.metaSize
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
                Accessible.ignored: true
            }
        }
    }
}
