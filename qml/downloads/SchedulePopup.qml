pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// When the queue may download: always, within some hours of some days, or from an hour on, once.
// What is set here counts whole, on leaving it: half a window would stop or start downloads on the
// way to the one that is wanted. Hours that begin and end at once are not taken.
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
    // «+1 h» is a moment, whatever the clock does in between.
    property real moment: 0
    // By the person, since it opened.
    property bool edited: false
    // Of the clock, minute by minute while this is open.
    property int now: 0
    readonly property bool empty: mode === 1 && from === to

    function pad(number) { return String(number).padStart(2, "0") }
    function clock(minutes) { return pad(Math.floor(minutes / 60)) + ":" + pad(minutes % 60) }
    function minuteOf(date) { return date.getHours() * 60 + date.getMinutes() }

    function load() {
        mode = settings.scheduleMode
        from = settings.scheduleStartMinute
        to = settings.scheduleEndMinute
        days = settings.scheduleDaysMask
        const start = settings.scheduleStartAtMs > 0 ? new Date(settings.scheduleStartAtMs) : null
        at = start ? minuteOf(start) : (Math.ceil(minuteOf(new Date()) / 5) * 5 + 60) % 1440
        moment = 0
        edited = false
    }
    function startAt(minute) {
        at = minute
        moment = 0
        edited = true
    }
    function apply() {
        if (mode === 0)
            settings.setScheduleAlways()
        else if (mode === 2 && moment > 0)
            settings.setScheduleStartInMinutes(Math.round((moment - Date.now()) / 60000))
        else if (mode === 2)
            settings.setScheduleStartAtLocalTime(Math.floor(at / 60), at % 60)
        else if (!empty)
            settings.setScheduleWindow(from, to, days)
    }

    width: 460
    padding: 20
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

    onAboutToShow: load()
    // What was being written is taken already: its field loses the keyboard before this.
    onAboutToHide: {
        if (edited) {
            edited = false
            apply()
        }
    }
    onOpened: (kinds.itemAt(mode) as Item)?.forceActiveFocus(InputModality.reason)

    // The start of a single time comes with this open, and it goes back to always.
    Connections {
        target: root.settings
        function onScheduleChanged() { if (!root.edited) root.load() }
    }
    // To the tray, or on quitting, with this open.
    Connections {
        target: root.ApplicationWindow.window
        function onVisibleChanged() { if (!root.ApplicationWindow.window.visible) root.close() }
    }
    Timer {
        running: root.visible
        repeat: true
        triggeredOnStart: true
        onTriggered: {
            const date = new Date()
            root.now = root.minuteOf(date)
            interval = 60000 - date.getSeconds() * 1000 - date.getMilliseconds()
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
                    onClicked: {
                        root.edited = root.edited || root.mode !== index
                        root.mode = index
                    }
                }
            }
        }

        Bar {
            wanted: root.mode === 1

            HourField {
                name: "Inicio"
                word: "De"
                value: root.from
                onChosen: value => {
                    root.from = value
                    root.edited = true
                }
            }
            HourField {
                name: "Fin"
                word: "a"
                value: root.to
                onChosen: value => {
                    root.to = value
                    root.edited = true
                }
            }
        }
        Bar {
            wanted: root.mode === 1

            Repeater {
                model: ["Lunes", "Martes", "Miércoles", "Jueves", "Viernes", "Sábado", "Domingo"]

                Button {
                    required property string modelData
                    required property int index
                    readonly property int bit: 1 << index

                    flat: true
                    text: ["L", "M", "X", "J", "V", "S", "D"][index]
                    hint: modelData
                    checked: (root.days & bit) !== 0
                    Accessible.role: Accessible.CheckBox
                    Accessible.name: modelData
                    Accessible.checkable: true
                    Accessible.checked: checked
                    // One day at least stays: with none it would never download.
                    onClicked: {
                        if (root.days === bit)
                            return
                        root.days ^= bit
                        root.edited = true
                    }
                }
            }
        }

        HourField {
            wanted: root.mode === 2
            name: "Inicio"
            value: root.at
            onChosen: value => root.startAt(value)
        }
        Bar {
            wanted: root.mode === 2

            Repeater {
                model: [{ text: "+1 h", later: 60 }, { text: "+2 h", later: 120 },
                        { text: "23:00", at: 23 * 60 }, { text: "02:00", at: 2 * 60 }]

                Button {
                    required property var modelData
                    text: modelData.text
                    Accessible.name: "Empezar: " + text
                    onClicked: {
                        const start = modelData.later ? new Date(Date.now() + modelData.later * 60000) : null
                        root.startAt(start ? root.minuteOf(start) : modelData.at)
                        root.moment = start ? start.getTime() : 0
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
                  : root.mode === 1 && root.from > root.to ? "Hasta las " + root.clock(root.to) + " del día siguiente"
                  : root.mode === 2 ? (root.at > root.now ? "Hoy" : "Mañana") + " a las " + root.clock(root.at)
                                      + ", una sola vez"
                  : ""
        }
    }
}
