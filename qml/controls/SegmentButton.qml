import QtQuick

// One choice of a SegmentedControl. The page says which is `selected`: a click only asks for it.
Button {
    property bool selected: false

    flat: true
    margin: 18
    checked: selected
    Accessible.role: Accessible.RadioButton
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: selected
}
