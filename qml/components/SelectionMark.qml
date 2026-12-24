import QtQuick
import QtQuick.Shapes
import AnimeHub
import AnimeHub.Controls

// The selection corner of AnimeHub Web's episode cards: completely invisible at rest, a soft
// translucent corner triangle with a faint diagonal edge and check silhouette on hover (no square
// checkbox), and a solid accent corner triangle with a crisp white checkmark once selected.
Item {
    id: root
    objectName: "selectionMark"

    property bool checked: false
    // Set by the parent row while hovering or keyboard-focused so the hover corner previews cleanly.
    property bool rowHovered: false
    // Set by the parent row while batch selection mode is active.
    property bool selecting: false
    // The triangle's sides; sits flush in the top-right corner of the thumbnail.
    property real size: 42
    // The picture's rounded corner, which the triangle follows.
    property real radius: 0
    readonly property bool hovered: area.containsMouse
    readonly property bool activeHover: hovered || rowHovered

    // Shift was held: the click extends the selection over a span.
    signal chosen(bool extend)

    implicitWidth: size
    implicitHeight: size
    Accessible.role: Accessible.CheckBox
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.onPressAction: chosen(false)
    Accessible.onToggleAction: chosen(false)

    // The upper-right triangle, with the picture's round corner. The layer smooths its edges;
    // Shape.CurveRenderer, which would do it alone, paints nothing on Direct3D 11. A layer already
    // drawn does not follow its shape's colour: each state is a corner of its own.
    component Corner: Shape {
        id: corner

        property color tone

        anchors.fill: parent
        layer.enabled: true
        layer.samples: 4

        ShapePath {
            fillColor: corner.tone
            strokeWidth: -1
            PathLine { x: root.size - root.radius; y: 0 }
            PathArc {
                x: root.size
                y: root.radius
                radiusX: root.radius
                radiusY: root.radius
            }
            PathLine { x: root.size; y: root.size }
            PathLine { x: 0; y: 0 }
        }
    }

    // Visual corner kept inside a child container so `MouseArea` stays hittable while opacity is 0.
    Item {
        id: visual
        anchors.fill: parent
        opacity: root.checked ? 1.0
                 : root.activeHover ? 0.95
                 : root.selecting ? 0.38 : 0.0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Tokens.fast } }

        Corner {
            visible: root.checked
            tone: Tokens.accent
        }
        Corner {
            visible: !root.checked
            opacity: root.hovered ? 0.86 : root.rowHovered ? 0.76 : 0.45
            tone: Tokens.artScrim
        }
        Shape {
            anchors.fill: parent
            visible: !root.checked
            opacity: root.hovered ? 0.34 : root.rowHovered ? 0.26 : 0.16
            layer.enabled: true
            layer.samples: 4

            ShapePath {
                fillColor: "transparent"
                strokeWidth: 1
                strokeColor: Tokens.artInk
                PathLine { x: root.size; y: root.size }
            }
        }

        // Crisp white check when selected, subtle check silhouette on hover (no square box).
        Glyph {
            readonly property real inset: Math.max(5, Math.round(root.size * 0.14))
            visible: root.checked || root.activeHover
            x: root.size - 12 - inset
            y: inset
            glyph: Theme.icon.check
            size: 12
            color: root.checked
                   ? Tokens.accentInk
                   : (root.hovered ? Qt.alpha(Tokens.artInk, 0.84) : Qt.alpha(Tokens.artInk, 0.60))
        }
    }

    // Only the upper-right triangle answers the pointer; the rest falls through to the picture.
    // Must be a QtObject with typed `contains(point: point): bool` (Qt 6.11 ignores an untyped JS
    // method and binds an Item mask to QQuickItem::contains on a 0x0 item).
    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        containmentMask: QtObject {
            function contains(point: point): bool {
                return point.x >= 0 && point.y >= 0
                       && point.x <= root.size && point.y <= root.size
                       && point.x >= point.y
            }
        }
        onClicked: mouse => root.chosen(mouse.modifiers & Qt.ShiftModifier)
    }
}
