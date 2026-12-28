import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// One setting as in Windows' and Steam's settings: its name on the left, with an ⓘ when the
// control alone cannot show a consequence; its value and its controls against the right edge,
// the same edge on every row; a hairline under it.
Item {
    id: row

    property string label
    property string info
    // The current value as text, before the controls that change it.
    property string value
    // Under the name, muted, with the row's width: a folder, or what the choice does.
    property string detail
    property color detailColor: Tokens.muted
    // A sentence goes on to a second line; a path keeps to one, with its middle cut.
    property bool sentence: false
    // Why its controls cannot be used now, told over them on hover; empty while they can.
    property string unavailable
    // The controls take the line under the name: they need the whole width.
    property bool below: false
    property alias divided: divider.visible
    default property alias content: slot.data

    // What a name keeps beside a long value or a long bar.
    readonly property int nameWidth: 180
    // The widest its controls may be: what a Bar of them has `available`.
    readonly property real room: below ? width : width - 24 - Math.min(nameWidth, title.implicitWidth
                                                                       + (mark.visible ? mark.width + 4 : 0))
    readonly property string shownDetail: detail !== "" ? detail : unavailable
    // Rows taller than one control line keep the name level with their first line.
    readonly property bool tall: end.implicitHeight > Tokens.controlHeight && shownDetail === ""
    readonly property real nameLine: title.height / Math.max(1, title.lineCount)

    Layout.fillWidth: true
    implicitHeight: below ? name.height + (end.implicitHeight > 0 ? end.implicitHeight + 34 : 28)
                          : Math.max(56, end.implicitHeight + (tall ? 20 : 12), name.height + 22)
    Accessible.description: unavailable !== "" ? unavailable : info

    Item {
        id: name

        width: row.below ? row.width : row.width - (end.width > 0 ? end.width + 24 : 0)
        height: title.height + (detailLabel.visible ? detailLabel.height + 3 : 0)
        y: row.below ? 14 : row.tall ? 10 + (Tokens.controlHeight - row.nameLine) / 2 : (row.height - height) / 2

        Label {
            id: title
            width: Math.min(implicitWidth, name.width - (mark.visible ? mark.width + 4 : 0))
            text: row.label
            color: row.unavailable === "" ? Tokens.ink : Tokens.muted
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
        ToolButton {
            id: mark
            property bool toggledOpen: false

            x: title.contentWidth + 4
            y: (row.nameLine - height) / 2
            width: 22
            height: 22
            padding: 0
            icon.source: Theme.source(Theme.icon.info)
            icon.width: 14
            icon.height: 14
            icon.color: hovered || activeFocus ? Tokens.ink : Tokens.muted
            visible: row.info !== ""
            onActiveFocusChanged: if (!activeFocus) toggledOpen = false
            onClicked: toggledOpen = !toggledOpen
            Keys.onEscapePressed: event => {
                // Closed, the key goes on to the dialog.
                event.accepted = mark.toggledOpen
                mark.toggledOpen = false
            }
            Accessible.name: "Más información sobre " + row.label
            Accessible.description: row.info
            ToolTip.visible: row.info !== ""
                             && (hovered || toggledOpen || (activeFocus && InputModality.keyboard))
            ToolTip.delay: toggledOpen || (activeFocus && InputModality.keyboard)
                           ? 0 : Tokens.tooltipDelay
            ToolTip.timeout: toggledOpen ? 0 : Tokens.tooltipTimeout
            ToolTip.text: row.info
        }
        Label {
            id: detailLabel
            y: title.height + 3
            width: name.width
            visible: row.shownDetail !== ""
            text: row.shownDetail
            color: row.detail !== "" ? row.detailColor : Tokens.muted
            font.pixelSize: Tokens.metaSize
            wrapMode: row.sentence ? Text.Wrap : Text.NoWrap
            maximumLineCount: row.sentence ? 3 : 1
            elide: row.sentence ? Text.ElideRight : Text.ElideMiddle
            ToolTip.visible: detailHover.hovered && truncated
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text
            HoverHandler { id: detailHover }
        }
    }

    RowLayout {
        id: end

        // A long value gives way down to the room its name keeps.
        width: row.below ? row.width : Math.min(implicitWidth, row.room)
        x: row.width - width
        y: row.below ? name.y + name.height + 8 : row.tall ? 10 : (row.height - height) / 2
        spacing: 0

        Label {
            id: shown
            Layout.fillWidth: true
            // Whole pixels: the layout rounds, and a fraction short would elide it.
            Layout.preferredWidth: Math.ceil(implicitWidth)
            Layout.maximumWidth: Math.ceil(implicitWidth)
            // A value alone ends at the edge too.
            Layout.rightMargin: slot.implicitWidth > 0 ? 12 : 0
            visible: row.value !== ""
            text: row.value
            color: Tokens.secondary
            elide: Text.ElideMiddle
            ToolTip.visible: valueHover.hovered && truncated
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text
            HoverHandler { id: valueHover }
        }
        RowLayout {
            id: slot
            Layout.fillWidth: true
            Layout.preferredWidth: Math.ceil(implicitWidth)
            Layout.maximumWidth: row.below ? row.width : Math.ceil(implicitWidth)
            enabled: row.unavailable === ""
            spacing: 8
        }
        // Under the name, the value and the controls start at the left.
        Item {
            visible: !row.below
            Layout.fillWidth: true
        }
    }

    // A disabled control gets no hover or focus of its own: expose the reason to hover,
    // keyboard navigation, and screen readers.
    Item {
        id: reasonTarget
        x: end.x + slot.x
        y: end.y + slot.y
        width: slot.width
        height: slot.height
        visible: row.unavailable !== ""
        activeFocusOnTab: visible
        Accessible.role: Accessible.StaticText
        Accessible.name: row.label + ", no disponible"
        Accessible.description: row.unavailable
        HoverHandler { id: reasonHover }
        ToolTip.visible: row.unavailable !== ""
                         && (reasonHover.hovered || (activeFocus && InputModality.keyboard))
        ToolTip.delay: activeFocus && InputModality.keyboard ? 0 : Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: row.unavailable

        FocusRing { target: reasonTarget; radiusInside: Tokens.controlRadius }
    }

    Rectangle {
        id: divider
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Tokens.hairline
    }
}
