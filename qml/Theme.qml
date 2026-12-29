pragma Singleton
import QtQuick
import AnimeHub.Controls

// The app's icons and the measures of its posters; colours, sizes and times are the style's (Tokens,
// in AnimeHub.Controls).
QtObject {
    readonly property int pad: 16
    readonly property int section: 32

    // Posters keep near one width in every row and grid: the columns change, not the size.
    readonly property int posterWidth: 150
    readonly property int posterGap: 20
    function posterColumns(width) {
        return Math.max(1, Math.round((width + posterGap) / (posterWidth + posterGap)))
    }
    // A poster card: the cover, up to two lines of title and the caption under them, in whichever
    // font the system has.
    readonly property int posterTextHeight: 12 + Math.ceil(2 * bodyMetrics.height + metaMetrics.height)
    readonly property FontMetrics bodyMetrics: FontMetrics { font.family: Tokens.text; font.pixelSize: Tokens.bodySize }
    readonly property FontMetrics metaMetrics: FontMetrics { font.family: Tokens.text; font.pixelSize: Tokens.metaSize }
    function posterCardHeight(cardWidth) { return Math.round(cardWidth * 1.42) + posterTextHeight }

    readonly property int micro: 11

    readonly property int tooltipDelay: Tokens.tooltipDelay
    readonly property int tooltipTimeout: Tokens.tooltipTimeout

    // What the button that adds a download says, as Ajustes › Descargas has it: «Descargar ep. 5» or
    // «Añadir ep. 5 a descargas». Main.qml says which.
    property bool addsForLater: false
    function downloadLabel(what, later) {
        const object = what ? " " + what : ""
        return later ?? addsForLater ? "Añadir" + object + " a descargas" : "Descargar" + object
    }

    // Of what was downloaded and is not on disk any more.
    readonly property string againLabel: addsForLater ? downloadLabel() : "Volver a descargar"
    // How many there are of something, as `display::count` writes it: "2.214".
    function count(n: real): string { return String(n).replace(/\B(?=(\d{3})+$)/g, ".") }

    // An icon of the app's font (Segoe Fluent Icons, or the one with the same codes on Linux) or of
    // its own drawing, for a control's `icon.source`.
    function source(code) { return code ? "image://glyph/" + code : "" }

    // Codes of the glyphs AnimeHub uses. Transport glyphs (play/pause) and the vertical
    // bookmark ribbon are crisp anti-aliased QPainterPath vectors served by GlyphProvider so
    // Windows and Linux match identically at every DPI.
    component IconCodes: QtObject {
        readonly property string library: "e8f1"
        readonly property string home: "e80f"
        readonly property string grid: "f0e2"
        readonly property string list: "e8fd"
        readonly property string download: "e896"
        readonly property string settings: "e713"
        readonly property string play: "pot-play"
        readonly property string pause: "pot-pause"
        readonly property string bookmarkRibbon: "bookmark-ribbon"
        readonly property string cancel: "e711"
        readonly property string more: "e712"
        readonly property string grip: "e76f"
        readonly property string star: "e734"
        readonly property string starFilled: "e735"
        readonly property string folder: "e8b7"
        readonly property string check: "e73e"
        readonly property string retry: "e72c"
        readonly property string add: "e710"
        readonly property string remove: "e738"
        readonly property string bell: "ea8f"
        readonly property string bellOff: "e7ed"
        readonly property string warning: "e7ba"
        readonly property string clock: "e823"
        readonly property string video: "e714"
        readonly property string info: "e946"
        readonly property string copy: "e8c8"
        readonly property string openExternal: "e8a7"
        readonly property string schedule: "e787"
        readonly property string trash: "e74d"
        readonly property string multiSelect: "e762"
        readonly property string chevronLeft: "e76b"
        readonly property string chevronRight: "e76c"
        readonly property string chevronDown: "e70d"
        readonly property string chevronUp: "e70e"
        readonly property string collapseAll: "e70e"
        readonly property string expandAll: "e70d"
        readonly property string update: "e777"
        readonly property string force: "e945"
        readonly property string offline: "f384"
        readonly property string speed: "speed-dial"
        readonly property string search: "e721"
        readonly property string share: "e72d"
        readonly property string history: "e81c"
    }
    readonly property IconCodes icon: IconCodes {}
}
