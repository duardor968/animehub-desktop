import QtQuick
import AnimeHub
import AnimeHub.Controls

// How fast the downloads may go, all together; it applies as it is set.
Popup {
    id: root
    objectName: "nativeLimitPopup"

    required property AppSettings settings

    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    onAboutToShow: control.resetFromSettings()
    onOpened: control.focusToggle(InputModality.reason)

    contentItem: Column {
        spacing: 14

        Label {
            text: "Límite de velocidad"
            font.family: Tokens.display
            font.pixelSize: Tokens.subSize
            font.weight: Font.DemiBold
            Accessible.role: Accessible.Heading
        }
        NativeSpeedLimit {
            id: control
            settings: root.settings
        }
    }
}
