pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// How fast it goes: the speed of all the downloads with its last minutes, how many run at once and
// the session's figures. The graph opens the speed limit.
Column {
    id: root

    required property DownloadsView downloads
    required property AppSettings settings
    property int graphHeight: 70

    signal limitRequested()

    spacing: 8

    component Figure: Label {
        color: Tokens.inkAt(0.80)
        font.pixelSize: Tokens.metaSize
        font.features: ({ "tnum": 1 })
        textFormat: Text.PlainText
    }

    Item {
        width: parent.width
        height: speed.implicitHeight

        Label {
            id: speed
            anchors.left: parent.left
            anchors.right: slots.left
            anchors.rightMargin: 12
            text: root.downloads.totalSpeedText
            elide: Text.ElideRight
            font.family: Tokens.display
            font.pixelSize: Tokens.titleSize
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
            Accessible.name: "Velocidad actual: " + text
        }
        Label {
            id: slots
            anchors.right: parent.right
            anchors.baseline: speed.baseline
            text: root.downloads.activeSlotsText
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
        }
    }
    SpeedGraph {
        width: parent.width
        height: root.graphHeight
        samples: root.downloads.speedSamples
        nativeSamples: root.downloads.nativeSpeedSamples
        limit: root.settings.nativeLimitEnabled ? root.settings.nativeLimitKBps * 1000 : 0
        Accessible.name: "Gráfica de velocidad: " + root.downloads.totalSpeedText
                         + (root.settings.nativeLimitEnabled ? ", límite " + root.settings.speedLimitText : "")
        ToolTip.visible: over.hovered
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: root.settings.nativeLimitEnabled ? "Límite de velocidad: " + root.settings.speedLimitText
                                                       : "Limitar velocidad"

        HoverHandler {
            id: over
            cursorShape: Qt.PointingHandCursor
        }
        TapHandler { onTapped: root.limitRequested() }
    }
    Item {
        width: parent.width
        height: session.implicitHeight

        Figure {
            id: session
            width: parent.width - (engines.visible ? engines.width + 12 : 0)
            text: "Máx. " + root.downloads.peakText + " · Sesión " + root.downloads.totalText
            elide: Text.ElideRight
            Accessible.name: "Velocidad máxima: " + root.downloads.peakText + ", descargado en esta sesión: "
                             + root.downloads.totalText
        }
        // Whose speed is whose, while JDownloader adds to it.
        Row {
            id: engines
            anchors.right: parent.right
            visible: root.downloads.jdActive
            spacing: 12

            Repeater {
                model: [
                    { tone: Tokens.accent, name: "AnimeHub", speed: root.downloads.nativeSpeedText },
                    { tone: Tokens.muted, name: "JD", speed: root.downloads.jdSpeedText }
                ]

                Row {
                    id: engine
                    required property var modelData
                    spacing: 5

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 7
                        height: 7
                        radius: 2
                        color: engine.modelData.tone
                    }
                    Figure {
                        text: engine.modelData.name + " " + engine.modelData.speed
                        Accessible.name: (engine.modelData.name === "JD" ? "JDownloader" : engine.modelData.name)
                                         + ": " + engine.modelData.speed
                    }
                }
            }
        }
    }
}
