import QtQuick
import QtQuick.Templates as T

// At the right edge, each button as wide as its text, in the platform's order. The box decides
// which button is `highlighted`: its `defaultButton`.
T.DialogButtonBox {
    id: control

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    contentWidth: (contentItem as ListView)?.contentWidth ?? 0
    contentHeight: Tokens.primaryHeight
    spacing: 8
    padding: 24
    topPadding: 4
    alignment: Qt.AlignRight

    delegate: Button {}

    contentItem: ListView {
        implicitWidth: contentWidth
        implicitHeight: control.contentHeight
        model: control.contentModel
        spacing: control.spacing
        orientation: ListView.Horizontal
        boundsBehavior: Flickable.StopAtBounds
        interactive: false
    }
}
