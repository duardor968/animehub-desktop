import QtQuick
// By its name alone qmllint takes the template that the module brings along.
import "." as Own

// One choice of a SegmentedControl. The page says which is `selected`: a click only asks for it.
Own.Button {
    property bool selected: false

    flat: true
    margin: 18
    checked: selected
    Accessible.role: Accessible.RadioButton
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: selected
}
