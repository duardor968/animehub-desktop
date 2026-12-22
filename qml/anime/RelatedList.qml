import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import AnimeHub

// The works related to this one, beside its episodes: a small cover, the title and what it is of
// this one ("Precuela · 2020"). Long families show the first few until asked for the rest.
ColumnLayout {
    id: root

    required property CardModel works
    // Rows on view before "Ver los N relacionados".
    property int preview: 4
    property bool expanded: false

    signal activated(string slug)
    // A row or the toggle reached with the keyboard, to bring it into view.
    signal keyboardFocused(Item target)

    spacing: 2

    Repeater {
        model: root.works

        delegate: AbstractButton {
            id: row

            required property int index
            required property string slug
            required property string title
            required property url posterUrl
            required property string caption

            // The hover pill overhangs the column so covers stay flush with the text above.
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.leftMargin: -8
            Layout.rightMargin: -8
            implicitHeight: 64
            visible: root.expanded || index < root.preview
            hoverEnabled: true
            focusPolicy: Qt.StrongFocus
            leftPadding: 8
            rightPadding: 8
            topPadding: 4
            bottomPadding: 4
            text: title
            Accessible.name: title + ", " + caption
            Accessible.onPressAction: click()
            Keys.onReturnPressed: event => { event.accepted = true; click() }
            Keys.onEnterPressed: event => { event.accepted = true; click() }
            ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && name.truncated
            ToolTip.delay: Theme.tooltipDelay
            ToolTip.timeout: Theme.tooltipTimeout
            ToolTip.text: title
            onActiveFocusChanged: if (activeFocus && InputModality.keyboard)
                                      root.keyboardFocused(row)
            onClicked: root.activated(slug)

            HoverHandler { cursorShape: Qt.PointingHandCursor }

            background: Rectangle {
                radius: Theme.radius
                color: row.down ? Theme.pressSubtle : row.hovered ? Theme.hoverSubtle : "transparent"

                FocusFrame {
                    radiusInside: Theme.radius
                    visible: row.activeFocus && InputModality.keyboard
                }
            }

            contentItem: RowLayout {
                spacing: 12

                Poster {
                    Layout.preferredWidth: 40
                    Layout.preferredHeight: 56
                    Layout.alignment: Qt.AlignVCenter
                    source: row.posterUrl
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 2

                    Label {
                        id: name
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: row.title
                        color: Theme.ink
                        font.pixelSize: Theme.small
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        Accessible.ignored: true
                    }

                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: row.caption
                        color: Theme.muted
                        font.pixelSize: Theme.caption
                        elide: Text.ElideRight
                        Accessible.ignored: true
                    }
                }
            }
        }
    }

    Button {
        id: toggle
        visible: root.works.count > root.preview
        flat: true
        Layout.leftMargin: -leftPadding
        leftPadding: 10
        rightPadding: 10
        // Hugs its label, as "Mostrar más" does.
        implicitWidth: Math.ceil(implicitContentWidth) + leftPadding + rightPadding
        text: root.expanded ? "Mostrar menos" : "Ver los " + root.works.count + " relacionados"
        Accessible.onPressAction: click()
        Keys.onReturnPressed: event => { event.accepted = true; click() }
        Keys.onEnterPressed: event => { event.accepted = true; click() }
        onActiveFocusChanged: if (activeFocus && InputModality.keyboard)
                                  root.keyboardFocused(toggle)
        onClicked: root.expanded = !root.expanded
    }
}
