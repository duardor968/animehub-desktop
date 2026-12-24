import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The header of a franchise's page: its art, the breadcrumb on the top edge, the selectable title
// with a copy button on hover, and one line of facts.
Item {
    id: root

    property string title
    property string facts
    property url posterUrl
    property url backdropUrl
    // The places above the page, for the breadcrumb over the title: [{text, go}].
    property var steps: []
    // Where Tab goes after the header's interactive controls: the page's ActionBar.
    property Item bar: null
    readonly property Item titleItem: headerEnd
    // The art spans the page; the poster and titles keep to the page's column.
    property real contentWidth: width - 2 * Theme.section

    property bool copiedJustNow: false

    readonly property bool compact: width < 680
    // Compact hero proportions (~262 px on desktop, ~236 px on compact panes) so episodes start
    // cleanly above the fold with zero empty top void.
    readonly property int titleSize: compact ? 22 : Tokens.titleSize
    readonly property int smallerTitle: compact ? Tokens.sectionSize : 24
    readonly property int posterWidth: compact ? 112 : 138
    readonly property int posterHeight: compact ? 160 : 196
    readonly property int topBand: steps.length > 0 ? 48 : 24
    // Width left for the title beside the poster, reserving room for the inline copy ToolButton.
    readonly property real titleWidth: Math.max(0, contentWidth - posterWidth - block.spacing - 40)

    // A page that opens takes the keyboard on its title, as a screen reader expects. The frame
    // shows only while the keyboard is in use.
    function focusTitle(reason) {
        titleControl.forceActiveFocus(reason !== undefined ? reason : InputModality.reason)
    }

    function copyTitle() {
        if (title === "")
            return
        const win = root.ApplicationWindow.window
        if (win && win.app) {
            win.app.copyToClipboard(title)
            win.app.message("Título copiado", false)
        }
        copiedJustNow = true
        copiedTimer.restart()
    }

    // Never shorter than the compact hero band, and grows smoothly if a very long title
    // wraps past the poster height so nothing collides with the breadcrumb.
    implicitHeight: Math.max(compact ? 236 : 262, block.implicitHeight + topBand + 20)

    Timer {
        id: copiedTimer
        interval: 1600
        onTriggered: root.copiedJustNow = false
    }

    // The title's lines as Text would break them at `metrics`' size.
    function lines(words, metrics, width) {
        const result = []
        let line = ""
        for (const word of words) {
            const candidate = line === "" ? word : line + " " + word
            if (line !== "" && metrics.advanceWidth(candidate) > width) {
                result.push(line)
                line = word
            } else {
                line = candidate
            }
        }
        if (line !== "")
            result.push(line)
        return result
    }

    // Picks the large title size when it fits cleanly in 1–2 lines, else steps down one size
    // without inserting artificial newlines so selecting & copying yields the exact title string.
    function fitTitleSize(title, width, largeSize, smallSize) {
        const words = title.split(/\s+/).filter(word => word !== "")
        if (width <= 0 || words.length < 2)
            return largeSize
        const broken = lines(words, largeTitle, width)
        if (broken.length === 1 || (broken.length === 2 && broken[1].indexOf(" ") >= 0))
            return largeSize
        return smallSize
    }

    // System font probe so selectable TextEdits match the controls' font.
    Label {
        id: fontProbe
        visible: false
    }

    FontMetrics {
        id: largeTitle
        font.family: fontProbe.font.family
        font.pixelSize: root.titleSize
        font.weight: Font.DemiBold
    }

    // Reactive exact-engine width measurement matching titleEdit's active font (pixelSize/weight/family)
    // so single-line titles never stay stuck at compact (22 px) width when expanding to 28 px.
    Text {
        id: titleMeasure
        visible: false
        text: root.title
        font: titleEdit.font
    }

    Backdrop {
        anchors.fill: parent
        source: root.backdropUrl
        fallback: root.posterUrl
    }

    Breadcrumb {
        x: Theme.section
        y: 14
        width: root.contentWidth
        visible: root.steps.length > 0
        steps: root.steps
        current: root.title
    }

    RowLayout {
        id: block
        x: Theme.section
        width: root.contentWidth
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 20
        spacing: root.compact ? 18 : 24

        Picture {
            Layout.preferredWidth: root.posterWidth
            Layout.preferredHeight: root.posterHeight
            Layout.alignment: Qt.AlignBottom
            source: root.posterUrl
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.alignment: Qt.AlignBottom
            spacing: 6

            RowLayout {
                id: titleRow
                Layout.fillWidth: true
                spacing: 6

                HoverHandler { id: titleHover }

                // A Control, not a bare TextEdit, so a screen reader reads it as the page's heading
                // and keyboard focus lands cleanly on `pageTitle`. Its content is genuinely
                // mouse-selectable without injecting newlines.
                Control {
                    id: titleControl
                    objectName: "pageTitle"
                    Layout.preferredWidth: Math.min(Math.ceil(titleMeasure.implicitWidth) + 8,
                                                    Math.max(0, root.titleWidth))
                    Layout.maximumWidth: Math.max(0, root.titleWidth)
                    Layout.minimumWidth: 0
                    padding: 0
                    focusPolicy: Qt.TabFocus
                    Accessible.role: Accessible.Heading
                    Accessible.name: root.title

                    contentItem: TextEdit {
                        id: titleEdit
                        readOnly: true
                        selectByMouse: true
                        activeFocusOnTab: false
                        selectionColor: Tokens.accent
                        selectedTextColor: Tokens.accentInk
                        text: root.title
                        color: Tokens.ink
                        font.family: fontProbe.font.family
                        font.pixelSize: root.fitTitleSize(root.title, root.titleWidth,
                                                          root.titleSize, root.smallerTitle)
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                        padding: 0
                        leftPadding: 0
                        rightPadding: 0
                        topPadding: 0
                        bottomPadding: 0
                        Accessible.ignored: true

                        HoverHandler { cursorShape: Qt.IBeamCursor }
                    }

                    // Around the words, not the column they sit in.
                    FocusRing {
                        target: titleControl
                        anchors.fill: undefined
                        x: -3
                        y: -3
                        width: Math.min(titleControl.width, Math.ceil(titleEdit.contentWidth)) + 6
                        height: Math.ceil(titleEdit.contentHeight) + 6
                        radiusInside: 2
                    }
                }

                // Subtle hover-only copy button tucked directly beside the title.
                ToolButton {
                    id: copyButton
                    visible: root.title !== ""
                    Layout.alignment: Qt.AlignVCenter
                    opacity: titleHover.hovered || copyButton.hovered
                             || (copyButton.activeFocus && InputModality.keyboard)
                             || root.copiedJustNow ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: 120 } }
                    icon.source: Theme.source(root.copiedJustNow ? Theme.icon.check : Theme.icon.copy)
                    icon.color: root.copiedJustNow ? Tokens.success
                                : (copyButton.hovered ? Tokens.ink : Tokens.muted)
                    display: AbstractButton.IconOnly
                    text: "Copiar título"
                    Accessible.name: "Copiar título"
                    ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                    ToolTip.delay: Tokens.tooltipDelay
                    ToolTip.timeout: Tokens.tooltipTimeout
                    ToolTip.text: root.copiedJustNow ? "Título copiado" : "Copiar título"
                    onClicked: root.copyTitle()
                }

                Item { Layout.fillWidth: true }
            }

            Label {
                Layout.fillWidth: true
                Layout.topMargin: 2
                visible: text !== ""
                text: root.facts
                textFormat: Text.PlainText
                color: Tokens.muted
                wrapMode: Text.Wrap
            }
        }
    }

    // Marks the end of the header in the Tab order so ActionBar (which floats after the page
    // content in the item tree) slots cleanly right after title and copyButton
    // in both forward Tab and Shift+Tab directions.
    Control {
        id: headerEnd
        width: 0
        height: 0
        padding: 0
        background: null
        contentItem: null
        focusPolicy: Qt.TabFocus
        activeFocusOnTab: root.bar !== null
        Accessible.ignored: true
        onActiveFocusChanged: {
            if (!activeFocus)
                return
            if (focusReason === Qt.BacktabFocusReason) {
                if (!root.bar || !root.bar.enter(true)) {
                    const prev = headerEnd.nextItemInFocusChain(false)
                    if (prev && prev !== headerEnd)
                        prev.forceActiveFocus(Qt.BacktabFocusReason)
                }
            } else {
                if (!root.bar || !root.bar.enter(false)) {
                    const next = headerEnd.nextItemInFocusChain(true)
                    if (next && next !== headerEnd)
                        next.forceActiveFocus(Qt.TabFocusReason)
                }
            }
        }
    }
}
