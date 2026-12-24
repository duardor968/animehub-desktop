pragma Singleton
import QtQuick

// AnimeHub's look as values: the controls of this module and the pages that wear them read every
// colour, size and duration here. The theme is the one the app asks for or the system's, and high
// contrast and reduced motion follow the system: all of them change at once, without a restart.
QtObject {
    id: tokens

    // The theme asked for: Unknown follows the system. The app also asks Qt for it
    // (QStyleHints::setColorScheme, for the title bar and the system's dialogs), but not every
    // Linux desktop grants that one, so it is not read back from there.
    property int scheme: Qt.ColorScheme.Unknown
    readonly property bool contrast: Application.styleHints.accessibility.contrastPreference
                                     === Qt.ContrastPreference.HighContrast
    readonly property bool dark: contrast && systemColors ? system.window.hslLightness < 0.5
                                 : (scheme === Qt.ColorScheme.Unknown ? Application.styleHints.colorScheme
                                                                     : scheme) !== Qt.ColorScheme.Light
    // Windows' contrast themes are palettes the user picks; elsewhere the setting is only a wish
    // for contrast, met with black and white.
    readonly property bool systemColors: Qt.platform.os === "windows"
    readonly property SystemPalette system: SystemPalette {}
    readonly property SystemPalette systemDisabled: SystemPalette { colorGroup: SystemPalette.Disabled }

    readonly property color contrastBase: systemColors ? system.window : dark ? "#000000" : "#ffffff"
    readonly property color contrastInk: systemColors ? system.windowText : dark ? "#ffffff" : "#000000"
    readonly property color contrastFaint: systemColors ? systemDisabled.windowText : dark ? "#a6a6a6" : "#595959"
    readonly property color contrastPick: systemColors ? system.highlight : dark ? "#8fc0ff" : "#00398f"
    readonly property color contrastPickInk: systemColors ? system.highlightedText : dark ? "#000000" : "#ffffff"

    // The window, what lies in it, and what floats over it: menus, dialogs, tooltips.
    readonly property color canvas: contrast ? contrastBase : dark ? "#0a0a0b" : "#f6f6f8"
    readonly property color base: contrast ? contrastBase : dark ? "#111113" : "#ebebef"
    readonly property color overlay: contrast ? contrastBase : dark ? "#1e1e22" : "#ffffff"
    readonly property color overlayEdge: contrast ? contrastInk : dark ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0, 0, 0, 0.12)
    readonly property color hairline: contrast ? contrastInk : dark ? Qt.rgba(1, 1, 1, 0.09) : Qt.rgba(0, 0, 0, 0.10)
    // The rest of a whole, beside what is AnimeHub's.
    readonly property color neutral: contrast ? contrastFaint : dark ? "#73737c" : "#8c8c98"
    // The edge of what is under a pile's first picture.
    readonly property color pile: contrast ? contrastBase : dark ? "#34343a" : "#c4c4cd"
    // Where a picture will be.
    readonly property color placeholder: contrast ? contrastBase : dark ? "#1b1b1e" : "#e2e2e7"
    readonly property color shadow: dark ? "#000000" : "#1a1a26"
    readonly property color veil: Qt.rgba(0, 0, 0, dark ? 0.6 : 0.36)

    readonly property color ink: contrast ? contrastInk : dark ? "#f4f4f5" : "#18181b"
    readonly property color secondary: contrast ? contrastInk : dark ? "#b4b4b8" : "#46464d"
    readonly property color muted: contrast ? contrastInk : dark ? "#a3a3a9" : "#5c5c65"

    // The accent marks the primary action, selection, keyboard focus and progress, nothing else.
    // The filled tones keep white text at AA (4.6:1 at rest, 5.1:1 hovered).
    readonly property color accent: contrast ? contrastPick : "#2f81f7"
    readonly property color accentFill: contrast ? contrastPick : "#1f6feb"
    readonly property color accentFillHover: contrast ? contrastPick : "#1b68e2"
    readonly property color accentFillPressed: contrast ? contrastPick : "#1859c4"
    readonly property color accentInk: contrast ? contrastPickInk : "#ffffff"
    readonly property color accentText: contrast ? contrastInk : dark ? "#6ea8ff" : "#0b57d0"
    // A selected toggle: tinted, with its own ink.
    readonly property color selected: contrast ? contrastPick : Qt.alpha(accent, 0.22)
    readonly property color selectedHover: contrast ? contrastPick : Qt.alpha(accent, 0.32)
    readonly property color selectedEdge: contrast ? contrastInk : Qt.alpha(accent, 0.70)
    readonly property color selectedInk: contrast ? contrastPickInk : dark ? "#d6e6ff" : "#0b4bab"
    // Under the primary action: a glow on dark, a shadow on light.
    readonly property color glow: dark ? accent : "#0b2a5c"
    readonly property color focusRing: contrast ? contrastInk : dark ? "#5ea2ff" : "#1f6feb"

    readonly property color success: contrast ? contrastInk : dark ? "#4cb782" : "#156c45"
    readonly property color warning: contrast ? contrastInk : dark ? "#d8a23a" : "#835300"
    readonly property color danger: contrast ? contrastInk : dark ? "#f2848a" : "#b32833"

    // A control over a picture has a backing of its own: the art under it can be anything.
    readonly property color onArt: contrast ? contrastBase : dark ? Qt.rgba(0.13, 0.13, 0.15, 0.74) : Qt.rgba(1, 1, 1, 0.80)
    readonly property color onArtHover: contrast ? contrastBase : dark ? Qt.rgba(0.22, 0.22, 0.25, 0.86) : "#ffffff"
    readonly property color onArtPressed: contrast ? contrastBase : dark ? Qt.rgba(0.10, 0.10, 0.12, 0.86) : Qt.rgba(0.90, 0.90, 0.92, 0.95)
    // A switch's track there: grey, so that its white choice stands out on the light theme too.
    readonly property color onArtTrack: contrast ? contrastBase : dark ? onArt : Qt.rgba(0.85, 0.85, 0.88, 0.88)
    // What is drawn on a picture is the same in both themes, for the picture under it is.
    readonly property color artInk: "#ffffff"
    readonly property color artScrim: "#10141c"
    // A picture at rest is held back a little on dark, and has a hairline around it on light.
    readonly property real restShade: dark && !contrast ? 0.12 : 0
    readonly property color pictureEdge: contrast ? contrastInk : dark ? "transparent" : Qt.rgba(0, 0, 0, 0.08)
    readonly property color liftShadow: dark ? Qt.rgba(0, 0, 0, 0.7) : Qt.rgba(0.1, 0.1, 0.16, 0.34)
    readonly property color restShadow: Qt.rgba(0.1, 0.1, 0.16, 0.16)

    // A fill over whatever is behind.
    function layer(strength: real): color {
        return contrast ? Qt.alpha(contrastInk, strength)
               : dark ? Qt.rgba(1, 1, 1, strength) : Qt.rgba(0, 0, 0, strength * 0.62)
    }
    // An outline that must be seen: a box, a switch.
    function edge(strength: real): color {
        if (strength === 0)
            return "transparent"
        return contrast ? (strength < 0.3 ? contrastFaint : contrastInk)
               : dark ? Qt.rgba(1, 1, 1, strength) : Qt.rgba(0, 0, 0, Math.min(1, strength + 0.10))
    }
    // The ink, fainter: pressed and disabled texts.
    function inkAt(strength: real): color {
        return contrast ? (strength < 0.5 ? contrastFaint : contrastInk)
               : dark ? Qt.rgba(1, 1, 1, strength)
                      : Qt.rgba(0.07, 0.07, 0.08, strength > 0.5 ? Math.min(1, strength + 0.06) : strength + 0.04)
    }
    // Under high contrast a fill alone does not say where a control ends: it gets this border.
    readonly property int outline: contrast ? 1 : 0
    function outlineOf(enabled: bool): color { return enabled ? contrastInk : contrastFaint }

    // Empty: the system's own, as everywhere else in the desktop.
    readonly property string display: Qt.platform.os === "windows" ? "Segoe UI Variable Display"
                                                                   : Application.font.family
    readonly property string text: Qt.platform.os === "windows" ? "Segoe UI Variable Text"
                                                                : Application.font.family

    // Segoe Fluent Icons is Windows' own; elsewhere Uno Fluent Icons draws the same codes.
    readonly property string iconFont: Qt.platform.os === "windows" ? "Segoe Fluent Icons" : "Symbols"

    readonly property int heroSize: 48
    readonly property int displaySize: 40
    readonly property int titleSize: 28
    readonly property int sectionSize: 20
    readonly property int subSize: 16
    readonly property int bodySize: 14
    readonly property int metaSize: 12

    // One height for whatever stands in a line; a primary action is a little taller.
    readonly property int controlHeight: 36
    readonly property int primaryHeight: 40
    readonly property int fieldRadius: 8
    readonly property int overlayRadius: 12
    readonly property int pictureRadius: 10

    // The window's frame: the tabs over the page, which its content runs under, and the bar below.
    readonly property int topBarHeight: 44
    readonly property int downloadBarHeight: 48

    // The app says when its window is hidden or minimized: an animation nobody sees would still
    // wake the computer at every refresh of the screen.
    property bool unseen: false
    readonly property bool reducedMotion: unseen || Application.styleHints.accessibility.motionPreference
                                                    === Qt.MotionPreference.ReducedMotion
    readonly property int fast: reducedMotion ? 0 : 120
    readonly property int medium: reducedMotion ? 0 : 220
    readonly property int slow: reducedMotion ? 0 : 360

    readonly property int tooltipDelay: 450
    readonly property int tooltipTimeout: 5000

    // The app says when the keyboard is in use (InputModality): the ring then also follows a focus
    // that something other than Tab moved, as the arrows in a list or a dialog that opens.
    property bool keyboardInUse: false
}
