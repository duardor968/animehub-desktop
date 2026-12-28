import QtQuick
import AnimeHub.Controls

// What a notice offers, as the last piece of its body: as tall as it, after a fine division.
BarLine {
    id: root

    property alias button: act
    property alias text: act.text

    signal clicked()

    visible: text !== ""
    roundStart: false
    last: act

    Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        width: root.joint
        height: Tokens.contrast ? parent.height : 24
        // Under the pointer, or with the keyboard, the button's own fill divides them.
        opacity: act.background.tone === Face.Lit ? 0 : 1 // qmllint disable missing-property
        color: Tokens.contrast ? Tokens.contrastInk : Tokens.division
    }
    Button {
        id: act
        height: parent.height
        onClicked: root.clicked()
    }
}
