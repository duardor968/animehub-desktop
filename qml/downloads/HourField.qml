pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// An hour and its minutes, in minutes of the day: any of them written, by fives in the list.
Bar {
    id: root
    divided: false

    property string name
    // What goes before it.
    property string word
    property int value: 0
    readonly property int minute: value % 60
    readonly property list<int> fives: {
        const list = Array.from({ length: 12 }, (_, i) => i * 5)
        if (!list.includes(minute))
            list.push(minute)
        return list.sort((a, b) => a - b)
    }
    // What is being written, not taken yet.
    property Digits written: null

    signal chosen(int value)

    // Before what it is for is applied.
    function take() { written?.take() }

    component Word: Label {
        height: parent.height
        verticalAlignment: Text.AlignVCenter
        leftPadding: 7
        rightPadding: 7
        color: Tokens.secondary
    }
    // Two figures to write, or to take from a list; ↑ and ↓ go along it.
    component Digits: ComboBox {
        id: digits

        required property int number
        required property list<int> numbers
        required property var pattern
        signal chosen(int number)

        function pad(number) { return String(number).padStart(2, "0") }
        // What is written, once it is done; half a number is left as it was.
        function take() {
            const next = field.acceptableInput ? Number(field.text) : number
            field.text = Qt.binding(() => digits.pad(number))
            if (next !== number)
                chosen(next)
        }

        width: 74
        leftPadding: 0
        model: numbers.map(pad)
        onActivated: index => chosen(numbers[index])
        Binding on currentIndex { value: digits.numbers.indexOf(digits.number) }

        contentItem: TextInput {
            id: field
            focus: true
            clip: true
            leftPadding: 14
            text: digits.pad(digits.number)
            font: digits.font
            color: Tokens.ink
            selectionColor: Tokens.accentFill
            selectedTextColor: Tokens.accentInk
            verticalAlignment: Text.AlignVCenter
            selectByMouse: true
            maximumLength: 2
            inputMethodHints: Qt.ImhDigitsOnly
            validator: RegularExpressionValidator { regularExpression: digits.pattern }
            Accessible.name: digits.Accessible.name

            onActiveFocusChanged: {
                if (activeFocus) {
                    root.written = digits
                    Qt.callLater(selectAll)
                } else {
                    if (root.written === digits)
                        root.written = null
                    digits.take()
                }
            }
            onAccepted: {
                digits.take()
                selectAll()
            }
            Keys.onSpacePressed: {
                digits.take()
                digits.popup.open()
            }
            Keys.onUpPressed: event => step(event)
            Keys.onDownPressed: event => step(event)
            function step(event) {
                digits.take()
                Qt.callLater(selectAll)
                event.accepted = false
            }
        }
    }

    Word {
        wanted: root.word !== ""
        leftPadding: 16
        rightPadding: 14
        text: root.word
    }
    Digits {
        number: Math.floor(root.value / 60)
        numbers: Array.from({ length: 24 }, (_, i) => i)
        pattern: /[01]?[0-9]|2[0-3]/
        Accessible.name: root.name + ", hora"
        onChosen: hour => root.chosen(hour * 60 + root.minute)
    }
    Word { text: ":" }
    Digits {
        number: root.minute
        numbers: root.fives
        pattern: /[0-5]?[0-9]/
        Accessible.name: root.name + ", minutos"
        onChosen: minute => root.chosen(root.value - root.minute + minute)
    }
}
