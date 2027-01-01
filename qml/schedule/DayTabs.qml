pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// Monday to Sunday, always in that order, with their dates, and the whole week last after a
// vertical divider, each with how many it airs. Today keeps its real weekday name with an accent
// dot. One Tab stop: ← and → go from one to the next.
Flickable {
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
    readonly property int inset: compact ? 7 : 12
    readonly property int gap: compact ? 4 : 6
    readonly property int dotSize: 6
    readonly property int dotGap: compact ? 5 : 6
    // Room holding the 1 px hairline between Domingo (6) and Toda la semana (7); Row spacing
    // adds 2 px each side, giving 14 px (normal) / 8 px (compact) between each tab edge and line.
    readonly property int dividerRoom: compact ? 13 : 25

    readonly property int count: 8
    readonly property int currentIndex: day
    readonly property var names: ["Lunes", "Martes", "Miércoles", "Jueves", "Viernes", "Sábado", "Domingo",
                                  "Toda la semana"]

    // "Jueves 19".
    function dated(day) {
        return names[day] + (day < 7 && day < dates.length ? " " + dates[day] : "")
    }
    function itemAt(index) {
        if (index === 7)
            return weekTab
        return index >= 0 && index < 7 ? dayTabs.itemAt(index) : null
    }

    signal chosen(int day)

    function clampScroll() {
        if (contentWidth <= width) {
            if (contentX !== 0)
                contentX = 0
        } else {
            const clamped = Math.max(0, Math.min(contentX, contentWidth - width))
            if (contentX !== clamped)
                contentX = clamped
        }
    }

    function ensureVisible(item) {
        if (!item || contentWidth <= width)
            return
        const maxX = Math.max(0, contentWidth - width)
        const left = item.x
        const right = item.x + item.width
        if (left < contentX)
            contentX = Math.max(0, Math.min(left, maxX))
        else if (right > contentX + width)
            contentX = Math.max(0, Math.min(right - width, maxX))
    }

    function syncScroll() {
        clampScroll()
        ensureVisible(itemAt(day))
    }

    function walk(event, target) {
        event.accepted = target >= 0 && target < 8 && target !== root.day
        if (!event.accepted)
            return
        const dest = itemAt(target)
        if (dest) {
            ensureVisible(dest)
            dest.forceActiveFocus(Qt.TabFocusReason)
        }
        chosen(target)
    }

    implicitWidth: row.implicitWidth
    implicitHeight: row.implicitHeight
    contentWidth: row.implicitWidth
    contentHeight: row.implicitHeight
    flickableDirection: Flickable.HorizontalFlick
    boundsBehavior: Flickable.StopAtBounds
    interactive: contentWidth > width
    clip: contentWidth > width
    Accessible.role: Accessible.PageTabList
    Accessible.name: "Días"

    Component.onCompleted: Qt.callLater(syncScroll)
    onDayChanged: ensureVisible(itemAt(day))
    onWidthChanged: syncScroll()
    onContentWidthChanged: syncScroll()
    Keys.onLeftPressed: event => walk(event, day - 1)
    Keys.onRightPressed: event => walk(event, day + 1)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Home)
            walk(event, 0)
        else if (event.key === Qt.Key_End)
            walk(event, 7)
    }

    Row {
        id: row
        spacing: 2

        Repeater {
            id: dayTabs
            model: 7

            TabButton {
                id: tab

                required property int index
                readonly property bool isToday: index === root.today
                readonly property bool abbreviated: root.compact
                readonly property string countText: root.counts[index] ?? ""

                checkable: false
                autoExclusive: false
                checked: index === root.day
                text: abbreviated ? root.names[index].slice(0, 3)
                                    + (index < root.dates.length ? " " + root.dates[index] : "")
                                  : root.dated(index)
                // Today's dot leads the label; the count follows it, a step quieter.
                leftPadding: root.inset + (isToday ? root.dotSize + root.dotGap : 0)
                rightPadding: root.inset + (countText !== "" ? Math.ceil(counted.implicitWidth) + root.gap : 0)
                focusPolicy: checked || activeFocus ? Qt.StrongFocus : Qt.ClickFocus
                Accessible.selected: checked
                Accessible.name: root.dated(index) + (isToday ? ", hoy" : "")
                                 + (countText === "" ? ""
                                                     : ", " + countText
                                                       + (countText === "1" ? " emisión" : " emisiones"))
                ToolTip.visible: (isToday || abbreviated)
                                 && (hovered || (activeFocus && InputModality.keyboard))
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: root.dated(index) + (isToday ? " · Hoy" : "")
                onClicked: root.chosen(index)

                contentItem: ButtonLabel {
                    target: tab
                    color: !tab.enabled ? Tokens.inkAt(0.30)
                           : tab.down ? Tokens.inkAt(0.60)
                           : tab.checked || tab.hovered ? Tokens.ink
                           : tab.isToday ? Tokens.inkAt(0.88) : Tokens.inkAt(0.74)
                }

                Rectangle {
                    id: todayDot
                    objectName: tab.isToday ? "scheduleTodayDot" : ""
                    visible: tab.isToday
                    x: root.inset
                    y: Math.round((tab.height - height) / 2)
                    width: root.dotSize
                    height: root.dotSize
                    radius: root.dotSize / 2
                    color: Tokens.accent
                    Accessible.ignored: true
                }

                Label {
                    id: counted
                    x: tab.width - tab.rightPadding + root.gap
                    y: Math.round((tab.height - height) / 2) + 1
                    text: tab.countText === "" ? "" : "· " + tab.countText
                    color: tab.checked ? Tokens.secondary : Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    font.weight: Font.DemiBold
                    font.features: ({ "tnum": 1 })
                    Accessible.ignored: true
                }
            }
        }

        Item {
            id: dividerWrap
            width: root.dividerRoom
            height: weekTab.height
            Accessible.ignored: true

            Rectangle {
                id: weekDivider
                objectName: "scheduleWeekDivider"
                x: Math.round((dividerWrap.width - width) / 2)
                y: Math.round((dividerWrap.height - height) / 2)
                width: 1
                height: 20
                color: Tokens.contrast ? Tokens.contrastInk : Tokens.division
                Accessible.ignored: true
            }
        }

        TabButton {
            id: weekTab

            readonly property string countText: root.counts[7] ?? ""

            checkable: false
            autoExclusive: false
            checked: root.day === 7
            text: root.names[7]
            leftPadding: root.inset
            rightPadding: root.inset + (countText !== "" ? Math.ceil(weekCount.implicitWidth) + root.gap : 0)
            focusPolicy: checked || activeFocus ? Qt.StrongFocus : Qt.ClickFocus
            Accessible.selected: checked
            Accessible.name: root.names[7]
                             + (countText === "" ? ""
                                                 : ", " + countText
                                                   + (countText === "1" ? " emisión" : " emisiones"))
            onClicked: root.chosen(7)

            Label {
                id: weekCount
                x: weekTab.width - weekTab.rightPadding + root.gap
                y: Math.round((weekTab.height - height) / 2) + 1
                text: weekTab.countText === "" ? "" : "· " + weekTab.countText
                color: weekTab.checked ? Tokens.secondary : Tokens.muted
                font.pixelSize: Tokens.metaSize
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
                Accessible.ignored: true
            }
        }
    }
}
