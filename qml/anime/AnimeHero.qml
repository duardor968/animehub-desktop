pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// Whose page it is, sitting on the bottom of its art: the way back, the poster, the title and one
// line of facts, its genres, and where there is room what to do with it (`toolbar`). The keyboard
// goes through what to do before the genres.
Item {
    id: root

    required property AnimeView view
    // {text, go}: the place this page was opened from.
    property var origin: null
    // {text, go}: direct return to the catalog grid when opened in Catálogo from elsewhere.
    property var catalogHome: null
    // The room the window's tabs take above.
    property real clear: 0
    property bool overArt: false
    // What to do with it, kept here only while `roomy`.
    property Component toolbar: null

    readonly property bool dualBack: root.origin !== null && (root.origin.text ?? "") !== ""
                                     && root.catalogHome !== null

    readonly property bool roomy: width >= 700
    readonly property real posterWidth: roomy ? 196 : 120
    readonly property real posterHeight: Math.round(posterWidth * 1.42)
    // The buttons of the toolbar, or null while it is not here, and where they start.
    readonly property AnimeActions tools: doing.item as AnimeActions
    readonly property real toolsY: words.y + doing.y
    // The least height all of it fits in, but for the figures that do not go in one line: those go
    // on under it. One line has its room with none yet, for nothing to move when the first comes.
    readonly property real needed: clear + 8 + Tokens.controlHeight + 20 + Math.max(posterHeight, words.height - extra)
    readonly property real extra: Math.max(0, (tools?.height ?? 0) - (tools?.lineHeight ?? 0))

    readonly property real copyButtonSize: 32
    readonly property real copyGap: 6
    readonly property real maxTitleWidth: Math.max(0, words.width - copyButtonSize - copyGap)
    property bool copiedJustNow: false

    signal genreSelected(string slug)
    signal copied(string text, string outcome)

    function focusTitle(reason) { title.forceActiveFocus(reason) }
    function copyTitle() {
        const value = root.view.title
        if (value === "")
            return
        root.copiedJustNow = true
        copiedTimer.restart()
        root.copied(value, "Título copiado")
    }

    Timer {
        id: copiedTimer
        interval: 1600
        onTriggered: root.copiedJustNow = false
    }
    Connections {
        target: root.view
        function onSlugChanged() {
            copiedTimer.stop()
            root.copiedJustNow = false
        }
    }

    BackLink {
        flat: !root.overArt
        visible: root.origin !== null && !root.dualBack
        x: flat ? -leftPadding : 0
        y: root.clear + 8
        width: Math.min(implicitWidth, root.width, 340)
        text: !root.dualBack ? (root.origin?.text ?? "") : ""
        onClicked: root.origin?.go()
    }
    Bar {
        id: backBar
        objectName: "catalogBackBar"
        wanted: root.dualBack
        x: 0
        y: root.clear + 8
        available: root.width

        Button {
            id: backOrigin
            width: Math.max(Tokens.controlHeight,
                            Math.min(implicitWidth, 340, implicitWidth - backBar.lacking))
            icon.source: Theme.source(Theme.icon.chevronLeft)
            icon.width: 12
            icon.height: 12
            text: root.dualBack ? (root.origin?.text ?? "") : ""
            hint: text !== "" ? "Volver a " + text + " (Alt+←)" : ""
            Accessible.name: text !== "" ? "Volver a " + text : ""
            onClicked: root.origin?.go()
        }
        Button {
            id: catalogReturn
            icon.source: Theme.source(Theme.icon.grid)
            icon.width: 14
            icon.height: 14
            text: "Ir al catálogo"
            hint: "Ver todo el catálogo"
            onClicked: root.catalogHome?.go()
        }
    }

    RectangularShadow {
        anchors.fill: poster
        visible: !Tokens.contrast
        radius: poster.radius
        offset.y: 10
        blur: 30
        color: Tokens.dark ? Qt.rgba(0, 0, 0, 0.6) : Qt.rgba(0.1, 0.1, 0.16, 0.30)
    }
    Picture {
        id: poster
        anchors.bottom: parent.bottom
        anchors.bottomMargin: root.extra
        width: root.posterWidth
        height: root.posterHeight
        radius: 10
        source: root.view.posterUrl

        // A film has no row to take its file from.
        FileDrag {
            ready: root.view.single && root.view.onDiskCount > 0
            files: () => root.view.episodes.files(root.view.firstNumber)
        }
    }

    Item {
        id: words
        anchors.left: poster.right
        anchors.leftMargin: 24
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: doing.active ? doing.y + Math.max(doing.height, root.tools?.lineHeight ?? 0) : genres.visible ? genres.y + genres.height : facts.y + facts.height

        Item {
            id: titleRow
            width: parent.width
            height: title.height

            readonly property real titlePaintedWidth: Math.min(root.maxTitleWidth, Math.ceil(name.contentWidth))
            readonly property real lastLineWidth: name.lastLineWidth > 0
                                                  ? Math.min(root.maxTitleWidth, Math.ceil(name.lastLineWidth))
                                                  : titlePaintedWidth
            readonly property real firstLineHeight: name.lineCount > 0 ? name.height / name.lineCount : name.height
            readonly property real copyX: Math.min(Math.max(0, width - root.copyButtonSize),
                                                   lastLineWidth + root.copyGap)
            readonly property real copyY: name.lineCount > 1 && name.lastLineHeight > 0
                                          ? Math.round(name.lastLineY + (name.lastLineHeight - root.copyButtonSize) / 2)
                                          : Math.round((firstLineHeight - root.copyButtonSize) / 2)

            Control {
                id: title
                objectName: "pageTitle"
                width: root.maxTitleWidth
                focusPolicy: Qt.TabFocus
                Accessible.role: Accessible.Heading
                Accessible.name: root.view.title

                contentItem: Label {
                    id: name
                    property real lastLineWidth: 0
                    property real lastLineY: 0
                    property real lastLineHeight: 0
                    property int lastLineNum: -1

                    function resetLineMetrics() {
                        name.lastLineNum = -1
                        if (name.text === "") {
                            name.lastLineWidth = 0
                            name.lastLineY = 0
                            name.lastLineHeight = 0
                        }
                    }

                    text: root.view.title
                    textFormat: Text.PlainText
                    font.family: Tokens.display
                    font.pixelSize: root.roomy ? Tokens.displaySize : Tokens.titleSize
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    lineHeight: 0.92
                    Accessible.ignored: true
                    onTextChanged: name.resetLineMetrics()
                    onWidthChanged: name.resetLineMetrics()
                    onFontChanged: name.resetLineMetrics()
                    onLineLaidOut: line => {
                        if (line.number === 0 || line.number >= name.lastLineNum) {
                            name.lastLineNum = line.number
                            name.lastLineWidth = line.implicitWidth > 0 ? Math.min(line.width, line.implicitWidth) : line.width
                            name.lastLineY = line.y
                            name.lastLineHeight = line.height
                        }
                    }
                }
                HoverHandler { id: titleHover }
                ToolTip.visible: name.truncated && ((titleHover.hovered && !copyTitleButton.hovered)
                                                    || (activeFocus && InputModality.keyboard))
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: root.view.title

                // Around the words, not the column they sit in.
                FocusRing {
                    target: title
                    anchors.fill: undefined
                    x: -4
                    y: -4
                    width: Math.min(title.width, Math.ceil(name.contentWidth)) + 8
                    height: title.height + 8
                    radiusInside: 2
                }
            }

            ToolButton {
                id: copyTitleButton
                objectName: "copyTitleButton"
                wanted: root.view.title !== ""
                enabled: wanted
                hoverEnabled: true
                x: titleRow.copyX
                y: titleRow.copyY
                width: root.copyButtonSize
                height: root.copyButtonSize
                display: AbstractButton.IconOnly
                focusPolicy: Qt.TabFocus
                icon.source: Theme.source(root.copiedJustNow ? Theme.icon.check : Theme.icon.copy)
                icon.width: 16
                icon.height: 16
                icon.color: root.copiedJustNow ? Tokens.success : Tokens.ink
                text: root.copiedJustNow ? "Título copiado" : "Copiar título"
                hint: text
                Accessible.name: text
                opacity: Tokens.contrast || root.copiedJustNow || hovered || down
                         || (activeFocus && Tokens.keyboardInUse) ? 1.0 : 0.68
                Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
                onClicked: root.copyTitle()
            }
        }
        Bone {
            visible: root.view.title === "" && root.view.problem === ""
            width: Math.min(360, parent.width)
            height: 36
        }

        Label {
            id: alternative
            anchors.top: titleRow.bottom
            anchors.topMargin: 6
            width: parent.width
            visible: text !== ""
            text: root.view.alternativeTitle
            textFormat: Text.PlainText
            color: Tokens.contrast ? Tokens.ink : Qt.alpha(Tokens.ink, 0.86)
            elide: Text.ElideRight
        }

        Flow {
            id: facts
            anchors.top: alternative.visible ? alternative.bottom : titleRow.bottom
            anchors.topMargin: 10
            width: parent.width
            spacing: 10

            StateChip {
                text: root.view.statusText
                onArt: root.overArt && Tokens.dark
            }
            StateChip {
                text: root.view.archived ? "Archivado" : ""
                onArt: root.overArt && Tokens.dark
            }
            // Kept for some other time: said while it is so, for it is not followed.
            StateChip {
                text: root.view.watchLater ? "Ver más tarde" : ""
                onArt: root.overArt && Tokens.dark
            }
            Label {
                readonly property string score: root.view.scoreText
                visible: text !== ""
                width: Math.min(implicitWidth, parent.width)
                height: 20
                verticalAlignment: Text.AlignVCenter
                text: [score !== "" ? "★ " + score : "", root.view.metaLine].filter(part => part !== "").join(" · ")
                color: Tokens.contrast ? Tokens.ink : Qt.alpha(Tokens.ink, 0.90)
                elide: Text.ElideRight
                Accessible.name: (score !== "" ? "Puntuación " + score + " en AnimeAV1, " : "") + root.view.metaLine
            }
        }

        Loader {
            id: doing
            active: root.roomy
            visible: active
            y: (genres.visible ? genres.y + genres.height : facts.y + facts.height) + 14
            width: parent.width
            sourceComponent: root.toolbar
        }

        // Each opens the catalog with it.
        Flow {
            id: genres
            anchors.top: facts.bottom
            anchors.topMargin: 6
            width: parent.width
            visible: root.view.genreChips.length > 0

            Repeater {
                id: genreList
                model: root.view.genreChips

                Row {
                    id: genre
                    required property var modelData
                    required property int index

                    LinkText {
                        text: genre.modelData.name
                        color: Tokens.contrast ? Tokens.ink : Qt.alpha(Tokens.ink, 0.90)
                        Accessible.description: tip
                        readonly property string tip: "Ver los animes de " + text + " en el catálogo"
                        ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                        ToolTip.delay: Tokens.tooltipDelay
                        ToolTip.timeout: Tokens.tooltipTimeout
                        ToolTip.text: tip
                        onClicked: root.genreSelected(genre.modelData.slug)
                    }
                    Label {
                        visible: genre.index < genreList.count - 1
                        height: 24
                        verticalAlignment: Text.AlignVCenter
                        text: " · "
                        color: Tokens.contrast ? Tokens.ink : Qt.alpha(Tokens.ink, 0.90)
                        Accessible.ignored: true
                    }
                }
            }
        }
    }
}
