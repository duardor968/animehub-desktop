pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// When the queue may download: always, within some hours of some days, or from an hour on, once. It
// applies with its button: half a schedule would stop the queue.
Popup {
    id: root
    objectName: "schedulePopup"

    required property AppSettings settings

    // AppSettings::scheduleMode: 0 always, 1 within some hours, 2 from an hour on.
    property int mode: 0
    property int from: 0 // minutes of the day
    property int to: 0
    property int at: 0
    property int days: 0 // bits, Monday first
    // Chosen as "+1 h": counted from when it is applied.
    property int later: 0
    readonly property bool empty: mode === 1 && from === to

    function pad(number) { return String(number).padStart(2, "0") }
    function clock(minutes) { return pad(Math.floor(minutes / 60)) + ":" + pad(minutes % 60) }
    function minutesNow() {
        const now = new Date()
        return now.getHours() * 60 + now.getMinutes()
    }

    function apply() {
        if (mode === 0)
            settings.setScheduleAlways()
        else if (mode === 1)
            settings.setScheduleWindow(from, to, days)
        else if (later > 0)
            settings.setScheduleStartInMinutes(later)
        else
            settings.setScheduleStartAtLocalTime(Math.floor(at / 60), at % 60)
        close()
    }

    width: 424
    padding: 20
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

    onAboutToShow: {
        mode = settings.scheduleMode
        from = settings.scheduleStartMinute
        to = settings.scheduleEndMinute
        days = settings.scheduleDaysMask
        later = 0
        const start = settings.scheduleStartAtMs > 0 ? new Date(settings.scheduleStartAtMs) : null
        at = start ? start.getHours() * 60 + start.getMinutes()
                   : (Math.ceil(minutesNow() / 5) * 5 + 60) % 1440
    }
    onOpened: (kinds.itemAt(mode) as Item)?.forceActiveFocus(InputModality.reason)

    component Word: Label {
        height: Tokens.controlHeight
        verticalAlignment: Text.AlignVCenter
        color: Tokens.secondary
    }
    // An hour and its minutes, by fives and whatever they were before.
    component Clock: Row {
        id: clock

        property string name
        property int value: 0
        readonly property int minute: value % 60
        readonly property var minutes: {
            const list = Array.from({ length: 12 }, (_, i) => i * 5)
            if (!list.includes(minute))
                list.push(minute)
            return list.sort((a, b) => a - b)
        }
        signal chosen(int value)

        spacing: 6

        ComboBox {
            id: hours
            width: 74
            model: Array.from({ length: 24 }, (_, i) => root.pad(i))
            Accessible.name: clock.name + ", hora"
            onActivated: index => clock.chosen(index * 60 + clock.minute)
            Binding on currentIndex { value: Math.floor(clock.value / 60) }
        }
        Word { text: ":" }
        ComboBox {
            width: 74
            model: clock.minutes.map(root.pad)
            Accessible.name: clock.name + ", minutos"
            onActivated: index => clock.chosen(Math.floor(clock.value / 60) * 60 + clock.minutes[index])
            Binding on currentIndex { value: clock.minutes.indexOf(clock.minute) }
        }
    }

    contentItem: Column {
        spacing: 16

        Label {
            text: "Horario de descargas"
            font.family: Tokens.display
            font.pixelSize: Tokens.subSize
            font.weight: Font.DemiBold
            Accessible.role: Accessible.Heading
        }
        SegmentedControl {
            Accessible.name: "Horario de descargas"

            Repeater {
                id: kinds
                model: ["Siempre", "Franja horaria", "Empezar a las"]

                SegmentButton {
                    required property string modelData
                    required property int index

                    text: modelData
                    selected: root.mode === index
                    onClicked: root.mode = index
                    Keys.onRightPressed: (kinds.itemAt(index + 1) as Item)?.forceActiveFocus(Qt.TabFocusReason)
                    Keys.onLeftPressed: (kinds.itemAt(index - 1) as Item)?.forceActiveFocus(Qt.BacktabFocusReason)
                }
            }
        }

        Row {
            visible: root.mode === 1
            spacing: 10

            Word { text: "De" }
            Clock {
                name: "Inicio"
                value: root.from
                onChosen: value => root.from = value
            }
            Word { text: "a" }
            Clock {
                name: "Fin"
                value: root.to
                onChosen: value => root.to = value
            }
        }
        Row {
            visible: root.mode === 1
            spacing: 6

            Repeater {
                model: ["Lunes", "Martes", "Miércoles", "Jueves", "Viernes", "Sábado", "Domingo"]

                Button {
                    id: day
                    required property string modelData
                    required property int index
                    readonly property int bit: 1 << index

                    width: Tokens.controlHeight
                    leftPadding: 0
                    rightPadding: 0
                    text: ["L", "M", "X", "J", "V", "S", "D"][index]
                    checked: (root.days & bit) !== 0
                    Accessible.role: Accessible.CheckBox
                    Accessible.name: modelData
                    Accessible.checkable: true
                    Accessible.checked: checked
                    ToolTip.visible: hovered
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: modelData
                    // One day at least stays: with none it would never download.
                    onClicked: if (root.days !== bit) root.days ^= bit
                }
            }
        }

        Clock {
            visible: root.mode === 2
            name: "Inicio"
            value: root.at
            onChosen: value => {
                root.at = value
                root.later = 0
            }
        }
        Row {
            visible: root.mode === 2
            spacing: 6

            Repeater {
                model: [{ text: "+1 h", later: 60 }, { text: "+2 h", later: 120 },
                        { text: "23:00", at: 23 * 60 }, { text: "02:00", at: 2 * 60 }]

                Button {
                    required property var modelData
                    text: modelData.text
                    leftPadding: 14
                    rightPadding: 14
                    Accessible.name: "Empezar: " + text
                    onClicked: {
                        root.later = modelData.later ?? 0
                        root.at = root.later > 0 ? (root.minutesNow() + root.later) % 1440 : modelData.at
                    }
                }
            }
        }

        Label {
            width: parent.width
            visible: text !== ""
            wrapMode: Text.Wrap
            lineHeight: 1.15
            color: root.empty ? Tokens.danger : Tokens.secondary
            font.pixelSize: Tokens.metaSize
            text: root.empty ? "El inicio y el fin son la misma hora."
                  : root.mode === 1 ? (root.from > root.to ? "Hasta las " + root.clock(root.to) + " del día siguiente. " : "")
                                      + "Al acabar la franja, la cola se pausa; las descargas forzadas siguen."
                  : root.mode === 2 ? (root.at > root.minutesNow() ? "Hoy" : "Mañana") + " a las " + root.clock(root.at)
                                      + ", una sola vez."
                  : ""
        }

        Row {
            anchors.right: parent.right
            spacing: 8

            Button {
                height: Tokens.primaryHeight
                text: "Cancelar"
                onClicked: root.close()
            }
            Button {
                objectName: "scheduleApplyButton"
                highlighted: true
                text: "Aplicar"
                enabled: !root.empty
                Accessible.name: "Aplicar horario de descargas"
                onClicked: root.apply()
            }
        }
    }
}
