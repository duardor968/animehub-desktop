import QtQuick
import QtQuick.Templates as T

// An action with others like it behind an arrow: two pieces of one bar. Without `menu` to open there
// is no arrow. The menu lines up with its end.
Bar {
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

    readonly property real iconWidth: main.iconWidth + arrowWidth
    readonly property real arrowWidth: menu !== null ? arrowButton.implicitWidth : 0

    signal clicked()
    // Before the menu opens, for whoever prepares it.
    signal menuRequested()

    function click() { main.click() }
    function openMenu() {
        menuRequested()
        menu.popup(arrowButton, arrowButton.width - menu.width, arrowButton.height + 4)
    }

    implicitWidth: main.implicitWidth + arrowWidth
    Accessible.role: Accessible.Grouping
    Accessible.name: actionName

    Button {
        id: main
        width: Math.min(implicitWidth, control.width - control.arrowWidth)
        height: control.height
        highlighted: control.highlighted
        keepsIcon: control.keepsIcon
        display: control.keepsIcon && control.given ? T.AbstractButton.IconOnly : T.AbstractButton.TextBesideIcon
        text: control.text
        icon.source: control.iconSource
        Accessible.name: control.actionName
        Accessible.description: control.hint
        hint: control.hint
        onClicked: control.clicked()
    }
    Button {
        id: arrowButton
        wanted: control.menu !== null
        height: control.height
        highlighted: control.highlighted
        display: T.AbstractButton.IconOnly
        icon.source: "image://glyph/e70d"
        icon.width: 12
        icon.height: 12
        text: control.menuText
        Accessible.role: Accessible.ButtonMenu
        T.ToolTip.visible: hovered && !(control.menu?.visible ?? false)
        Keys.onDownPressed: control.openMenu()
        onClicked: control.openMenu()
    }
}
