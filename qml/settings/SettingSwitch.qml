import QtQuick
import AnimeHub
import AnimeHub.Controls

// A setting that is on or off: the row's name says what it does, the knob ends where the row does.
SettingRow {
    id: row

    property bool on: false

    signal switched(bool on)

    Switch {
        // As the setting has it, also after a click it did not take.
        property bool synced: row.on

        function sync() { checked = synced }

        Accessible.name: row.label
        Component.onCompleted: sync()
        onSyncedChanged: sync()
        onToggled: {
            row.switched(checked)
            sync()
        }
    }
}
