import QtQuick
import AnimeHub.Controls

// A line of an ActionMenu, there only while it is `wanted`. One that stays on (`ticks`) shows its
// check at the end while it is `on`; the model says when, never the click.
MenuItem {
    id: entry

    property bool wanted: true
    property bool ticks: false
    property bool on: false

    rightPadding: ticks ? 38 : 12
    Accessible.checkable: ticks
    Accessible.checked: on

    Icon {
        visible: entry.ticks && entry.on
        x: entry.width - width - 14
        y: (entry.height - height) / 2
        size: 13
        source: "image://glyph/e73e"
    }
}
