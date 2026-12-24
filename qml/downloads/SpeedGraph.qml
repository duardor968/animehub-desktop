import QtQuick
import AnimeHub
import AnimeHub.Controls

// The speed of the last minutes, AnimeHub's own under JDownloader's, with the limit as a dashed line.
SpeedGraphItem {
    implicitWidth: 240
    implicitHeight: 70
    accentColor: Tokens.accent
    jdColor: Tokens.muted
    limitColor: Tokens.danger
    axisColor: Tokens.hairline
    Accessible.role: Accessible.Graphic
    Accessible.name: "Gráfica de velocidad de descarga"
}
