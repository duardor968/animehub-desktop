import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The list of a setting: one width in every row, so that their edges and chevrons line up. The
// setting says which one is chosen (`syncedIndex`), whatever changes it.
ComboBox {
    id: root

    property int syncedIndex: 0
    property int room: 240

    function syncCurrent() {
        const target = count > 0 ? syncedIndex : -1
        if (currentIndex !== target)
            currentIndex = target
    }

    implicitContentWidthPolicy: ComboBox.WidestText
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    Layout.preferredWidth: root.room
    Layout.maximumWidth: root.room
    Component.onCompleted: syncCurrent()
    onSyncedIndexChanged: syncCurrent()
    onModelChanged: syncCurrent()
    onCountChanged: syncCurrent()
    ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && !popup.visible
                     && displayText !== "" && implicitWidth > width
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: displayText
}
