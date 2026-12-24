import QtQuick
import AnimeHub.Controls

// A line of an ActionMenu, there only while it is `wanted`. One that stays on (`ticks`) shows its
// check at the end while it is `on`; the model says when, never the click. `detail`, muted at the
// end, is what the line's text amounts to: how many it leaves.
MenuItem {
    id: entry

    property bool wanted: true
    property bool ticks: false
    property bool on: false
    property string detail

    rightPadding: (ticks ? 38 : 12) + (detail !== "" ? amount.implicitWidth + 16 : 0)
    Accessible.name: detail !== "" ? text + ", " + detail : text
    Accessible.checkable: ticks
    Accessible.checked: on

    Label {
        id: amount
        visible: text !== ""
        x: entry.width - width - (entry.ticks ? 38 : 12)
        anchors.verticalCenter: parent.verticalCenter
        text: entry.detail
        color: Tokens.muted
        font.features: ({ "tnum": 1 })
        Accessible.ignored: true
    }
    Icon {
        visible: entry.ticks && entry.on
        x: entry.width - width - 14
        y: (entry.height - height) / 2
        size: 13
        source: Theme.source(Theme.icon.check)
    }
}
