import QtQuick
import QtQuick.Templates as T

// An action with others like it behind an arrow, one pill in two halves. Without `menu` to open
// there is no arrow. The menu lines up with the pill's end.
T.Control {
    id: control

    property string text
    property string iconSource
    property bool highlighted: false
    property bool onArt: false
    property T.Menu menu: null
    property string menuText: "Más opciones"
    // What the action's half says of itself, and its name where its text is cut short.
    property string hint
    property string actionName: text
    readonly property alias button: main
    readonly property alias arrow: arrowButton

    signal clicked()
    // Before the menu opens, for whoever prepares it.
    signal menuRequested()

    function click() { main.click() }
    function openMenu() {
        menuRequested()
        menu.popup(arrowButton, arrowButton.width - menu.width, arrowButton.height + 4)
    }

    implicitWidth: main.implicitWidth + (menu ? 2 + arrowButton.implicitWidth : 0)
    implicitHeight: main.implicitHeight
    Accessible.role: Accessible.Grouping
    Accessible.name: actionName

    contentItem: Item {
        Button {
            id: main
            width: Math.min(implicitWidth, control.width - (control.menu ? 2 + arrowButton.width : 0))
            height: parent.height
            highlighted: control.highlighted
            onArt: control.onArt
            half: control.menu ? Qt.LeftEdge : 0
            text: control.text
            icon.source: control.iconSource
            Accessible.name: control.actionName
            Accessible.description: control.hint
            T.ToolTip.visible: (hovered || visualFocus) && control.hint !== ""
            T.ToolTip.delay: Tokens.tooltipDelay
            T.ToolTip.timeout: Tokens.tooltipTimeout
            T.ToolTip.text: control.hint
            onClicked: control.clicked()
        }
        Button {
            id: arrowButton
            visible: control.menu !== null
            x: main.width + 2
            height: parent.height
            highlighted: control.highlighted
            onArt: control.onArt
            half: Qt.RightEdge
            display: T.AbstractButton.IconOnly
            icon.source: "image://glyph/e70d"
            icon.width: 12
            text: control.menuText
            Accessible.role: Accessible.ButtonMenu
            T.ToolTip.visible: hovered && !(control.menu?.visible ?? false)
            T.ToolTip.delay: Tokens.tooltipDelay
            T.ToolTip.timeout: Tokens.tooltipTimeout
            T.ToolTip.text: text
            Keys.onDownPressed: control.openMenu()
            onClicked: control.openMenu()
        }
    }
}
