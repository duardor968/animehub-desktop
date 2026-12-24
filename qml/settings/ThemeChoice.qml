pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The theme, as small pictures of the app in each; the chosen one applies at once. As in any
// group of radio buttons, the arrows choose the one beside.
FocusScope {
    id: root

    required property AppSettings settings

    readonly property int gap: 14

    implicitHeight: choices.height
    Accessible.role: Accessible.Grouping
    Accessible.name: "Tema"

    function choose(index) {
        settings.theme = index
        choicesRepeater.itemAt(index).forceActiveFocus(InputModality.reason)
    }

    // The app in a few strokes: its tabs, the art that dissolves, a title with its button, posters.
    component Preview: Item {
        id: preview

        property bool dark: true
        // The width it is drawn at, wider than itself when it shows only a half.
        property real whole: width
        readonly property color canvas: dark ? "#0a0a0b" : "#f6f6f8"
        readonly property color ink: dark ? "#f4f4f5" : "#18181b"

        clip: true

        Item {
            width: preview.whole
            height: preview.height

            Rectangle {
                anchors.fill: parent
                color: preview.canvas
            }
            Rectangle {
                width: parent.width
                height: parent.height * 0.62
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: preview.dark ? "#14303c" : "#d6ecf3" }
                    GradientStop { position: 0.6; color: preview.dark ? "#1d6f86" : "#8fcfe2" }
                    GradientStop { position: 1; color: preview.dark ? "#2a4a3c" : "#a9d9c4" }
                }
                Rectangle {
                    anchors.fill: parent
                    gradient: Gradient {
                        GradientStop { position: 0.1; color: Qt.alpha(preview.canvas, 0) }
                        GradientStop { position: 1; color: preview.canvas }
                    }
                }
            }
            Row {
                x: 10
                y: 9
                spacing: 6
                Repeater {
                    model: 4
                    Rectangle {
                        required property int index
                        width: 16
                        height: 3
                        radius: 1.5
                        color: preview.ink
                        opacity: index === 0 ? 0.95 : 0.45
                    }
                }
            }
            Rectangle {
                x: 10
                y: parent.height * 0.36
                width: parent.width * 0.42
                height: 7
                radius: 3.5
                color: preview.ink
                opacity: 0.92
            }
            Rectangle {
                x: 10
                y: parent.height * 0.36 + 13
                width: 34
                height: 9
                radius: 4.5
                color: "#1f6feb"
            }
            Row {
                x: 10
                y: parent.height * 0.70
                spacing: 6
                Repeater {
                    model: ["#7a4a5e", "#4f6d8a", "#8a7a4a", "#5e7a55", "#6a5a86"]
                    Rectangle {
                        required property string modelData
                        width: (preview.whole - 44) / 5
                        height: preview.height
                        radius: 3
                        color: preview.dark ? modelData : Qt.lighter(modelData, 1.45)
                    }
                }
            }
        }
    }

    Row {
        id: choices
        width: parent.width
        spacing: root.gap

        Repeater {
            id: choicesRepeater
            // By AppSettings.Theme.
            model: ["Oscuro", "Claro", "Usar configuración del sistema"]

            delegate: AbstractButton {
                id: choice

                required property int index
                required property string modelData
                readonly property bool on: root.settings.theme === index

                width: Math.floor((root.width - 2 * root.gap) / 3)
                height: frame.height + name.height + 10
                focusPolicy: Qt.StrongFocus
                // Where the keyboard comes in.
                focus: on
                text: modelData
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checkable: true
                Accessible.checked: on
                Accessible.onPressAction: click()
                onClicked: root.settings.theme = index
                Keys.onReturnPressed: click()
                Keys.onEnterPressed: click()
                Keys.onLeftPressed: if (index > 0) root.choose(index - 1)
                Keys.onRightPressed: if (index < 2) root.choose(index + 1)

                contentItem: Item {
                    Rectangle {
                        id: frame
                        width: parent.width
                        height: Math.round(width * 0.62)
                        radius: Tokens.pictureRadius
                        color: "transparent"
                        border.width: 2
                        border.color: choice.on ? Tokens.accent : Tokens.edge(choice.hovered ? 0.35 : 0.12)

                        // Held inside the frame: a square cut under its round corners would show.
                        Item {
                            anchors.fill: parent
                            anchors.margins: 5

                            Preview {
                                anchors.fill: parent
                                dark: choice.index !== AppSettings.Light
                            }
                            // The system's: whichever it has.
                            Preview {
                                visible: choice.index === AppSettings.System
                                x: parent.width / 2
                                width: parent.width / 2
                                height: parent.height
                                whole: parent.width
                                dark: false
                            }
                        }
                        Rectangle {
                            visible: choice.on
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 11
                            width: 20
                            height: 20
                            radius: 10
                            color: Tokens.accentFill

                            Glyph {
                                anchors.centerIn: parent
                                glyph: Theme.icon.check
                                size: 11
                                color: Tokens.accentInk
                            }
                        }
                        FocusRing { target: choice; radiusInside: Tokens.pictureRadius }
                    }
                    Label {
                        id: name
                        anchors.top: frame.bottom
                        anchors.topMargin: 10
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        text: choice.text
                        color: choice.on ? Tokens.ink : Tokens.secondary
                        font.weight: choice.on ? Font.DemiBold : Font.Normal
                        Accessible.ignored: true
                    }
                }
            }
        }
    }
}
