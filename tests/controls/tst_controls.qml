import QtQuick
import QtQuick.Controls as Qt6
import QtTest
import AnimeHub.Controls

// AnimeHub's own controls, and what Qt draws itself in the application's style.
Item {
    id: root
    // An action and what goes with it, as a bar that is a piece of another.
    component Pair: Bar {
        property alias text: action.text
        readonly property alias button: action
        readonly property alias arrow: others
        Button { id: action; icon.source: "image://glyph/e896" }
        Button { id: others; display: Button.IconOnly; text: "Más opciones"; icon.source: "image://glyph/e70d"; icon.width: 12; icon.height: 12 }
    }
    width: 640
    height: 480

    Column {
        spacing: 12
        Button { id: button; text: "Guardar" }
        ToolButton { id: tool; text: "Cerrar"; display: ToolButton.IconOnly; icon.source: "image://glyph/e711" }
        Switch { id: bare; Accessible.name: "Avisos" }
        CheckBox { id: box; text: "Solo en disco" }
        ComboBox { id: combo; model: ["Uno", "Aplicación predeterminada de Windows"]; implicitContentWidthPolicy: ComboBox.WidestText }
        TextField { id: field; placeholderText: "Correo" }
        SpinBox { id: spin; from: 1; to: 6; value: 2 }
    }
    // As a row does with its action: only the icon when it is narrow.
    Button { id: narrowing; x: 400; text: "Descargar"; display: Button.IconOnly; icon.source: "image://glyph/e896" }
    Button { id: widening; x: 400; y: 60; text: "Descargar"; display: Button.TextBesideIcon; icon.source: "image://glyph/e896" }
    ComboBox { id: written; y: 400; editable: true; model: ["Uno", "Dos"] }
    ComboBox { id: low; y: 440; model: ["Uno", "Dos", "Tres", "Cuatro"] }
    ProgressBar { id: endless; y: 400; x: 420; indeterminate: true }
    Qt6.Button { id: foreign; y: 400; x: 300; text: "Qt" }

    ScrollView {
        id: scroll
        x: 440
        y: 200
        width: 120
        height: 100
        Column { Repeater { model: 10; Label { text: "Línea" } } }
    }
    Bar {
        id: bar
        y: 340
        yields: [folder, star, download]
        overflow: more
        Button { id: main; highlighted: true; text: "Continuar ep. 5" }
        Pair { id: download; keepsIcon: true; text: "Descargar restantes (19)" }
        Button { id: folder; text: "Abrir la carpeta" }
        ToolButton { id: star; text: "Favorito"; display: ToolButton.IconOnly; icon.source: "image://glyph/e734" }
        SegmentedControl {
            id: views
            SegmentButton { id: list; text: "Lista"; selected: true }
            SegmentButton { id: covers; text: "Portadas" }
        }
        ToolButton { id: more; wanted: false; text: "Más opciones"; display: ToolButton.IconOnly; icon.source: "image://glyph/e712" }
    }

    Component {
        id: measured
        Flow {
            id: page
            property alias actions: actions
            property alias text: first.text
            property real room: 2000
            readonly property real wide: actions.fullWidth

            width: Math.min(wide, room)
            Bar {
                id: actions
                available: page.width
                yields: [aside, second]
                overflow: rest
                Button { id: first; width: implicitWidth - actions.lacking; highlighted: true; text: "Continuar" }
                Pair { id: second; keepsIcon: true; text: "Descargar" }
                Button { id: aside; text: "Abrir la carpeta"; icon.source: "image://glyph/e896" }
                ToolButton { id: rest; text: "Más opciones"; display: ToolButton.IconOnly; icon.source: "image://glyph/e712" }
            }
        }
    }

    // A bar without pieces, and one of each that a page may write in it.
    Component { id: frame; Bar {} }
    Component { id: aButton; Button { text: "Descargar"; icon.source: "image://glyph/e896" } }
    Component { id: aText; Button { text: "Cancelar" } }
    Component { id: aBlue; Button { text: "Guardar"; highlighted: true } }
    Component { id: aTool; ToolButton { text: "Favorito"; display: ToolButton.IconOnly; icon.source: "image://glyph/e734" } }
    Component { id: aPair; Pair { text: "Descargar" } }
    Component { id: aChoice; SegmentedControl { SegmentButton { text: "Lista"; selected: true } SegmentButton { text: "Portadas" } } }
    Component {
        id: anIconChoice
        SegmentedControl {
            SegmentButton { text: "Lista"; icon.source: "image://glyph/e8fd"; selected: true }
            SegmentButton { text: "Portadas"; icon.source: "image://glyph/f0e2" }
        }
    }
    Component {
        id: aGroup
        Bar {
            Label { height: parent.height; leftPadding: 18; text: "Paralelas"; verticalAlignment: Text.AlignVCenter }
            SpinBox { width: 120; from: 1; to: 6; value: 2 }
        }
    }
    Component { id: aMixedGroup; Bar { Button { text: "Programar"; icon.source: "image://glyph/e823" } Button { text: "Tema" } } }
    Component { id: aCombo; ComboBox { model: ["Título", "Última actividad"] } }
    Component { id: aSwitch; Switch { text: "Avisos" } }
    Component { id: aSearch; SearchField { placeholderText: "Buscar" } }
    Component { id: aSpin; SpinBox { from: 1; to: 6; value: 2 } }
    Component { id: aField; TextField { placeholderText: "Nombre" } }
    Component { id: aLabel; Label { height: 44; leftPadding: 16; rightPadding: 16; text: "2 seleccionados" } }
    Component { id: aCheck; CheckBox { height: 44; text: "Solo en disco" } }
    Component { id: aRadio; RadioButton { height: 44; text: "Directa" } }
    Component { id: aBusy; BusyIndicator { height: 44 } }
    Component { id: aProgress; ProgressBar { width: 120; height: 44 } }
    Component { id: anItem; Item { width: 60; height: 44 } }
    Component { id: anOverflow; ToolButton { wanted: false; text: "Más opciones"; display: ToolButton.IconOnly; icon.source: "image://glyph/e712" } }
    ListModel { id: chips; ListElement { name: "Uno" } ListElement { name: "Dos" } ListElement { name: "Tres, más largo" } }
    Bar {
        id: chipped
        y: 400
        x: 440
        Repeater { id: chipRows; model: chips; Button { required property string name; text: name } }
    }
    Component {
        id: threeChoices
        SegmentedControl { SegmentButton { text: "Uno" } SegmentButton { text: "Dos" } SegmentButton { text: "Tres" } }
    }
    Component {
        id: elastic
        Bar {
            id: tools
            SearchField { readonly property real fullWidth: 240; width: fullWidth - tools.lacking; placeholderText: "Buscar" }
            ComboBox { model: ["Título"] }
        }
    }

    // Made where there is no room for it, as a page is in a narrow window.
    Component {
        id: bornNarrow
        Bar {
            id: tight
            available: 200
            yields: [seen, order]
            overflow: others
            Button { width: implicitWidth - tight.lacking; highlighted: true; text: "Continuar episodio 5" }
            ComboBox { id: order; model: ["Título", "Última actividad"] }
            SegmentedControl { id: seen; Repeater { model: ["Lista", "Portadas"]; SegmentButton { required property string modelData; text: modelData } } }
            ToolButton { id: others; wanted: false; text: "Más opciones"; display: ToolButton.IconOnly; icon.source: "image://glyph/e712" }
        }
    }

    // Built while hidden, as the pages of a dialog are.
    Item {
        id: later
        visible: false
        Switch { id: named; text: "MEGA" }
    }

    Dialog {
        id: dialog
        title: "¿Quitar?"
        width: 400
        footer: DialogButtonBox {
            defaultButton: accept
            Button { id: accept; text: "Quitar"; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { id: cancel; text: "Cancelar"; DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        Label { text: "Sale de la biblioteca." }
    }
    Menu {
        id: menu
        MenuItem { id: shortEntry; text: "Abrir" }
        MenuItem { id: longEntry; text: "Quitar de la biblioteca y mandar a la papelera" }
    }

    TestCase {
        name: "Controls"
        when: windowShown

        SignalSpy { id: clicks; signalName: "clicked" }

        function ring(control) {
            const pending = [control.background]
            while (pending.length > 0) {
                const item = pending.shift()
                if (item.radiusInside !== undefined)
                    return item
                for (let i = 0; i < item.children.length; ++i)
                    pending.push(item.children[i])
            }
            return null
        }

        function cleanup() {
            Tokens.scheme = Qt.ColorScheme.Dark
            Tokens.keyboardInUse = false
        }

        function test_enterWorksAButtonAsSpaceDoes_data() {
            return [{ tag: "Space", key: Qt.Key_Space }, { tag: "Return", key: Qt.Key_Return },
                    { tag: "Enter", key: Qt.Key_Enter }]
        }
        function test_enterWorksAButtonAsSpaceDoes(data) {
            for (const item of [button, tool]) {
                clicks.target = item
                clicks.clear()
                item.forceActiveFocus(Qt.TabFocusReason)
                keyClick(data.key)
                compare(clicks.count, 1)
            }
        }

        function test_onlyTheKeyboardShowsTheRing() {
            button.forceActiveFocus(Qt.TabFocusReason)
            verify(ring(button).visible)
            field.forceActiveFocus(Qt.MouseFocusReason)
            mouseClick(button)
            verify(button.activeFocus)
            verify(!ring(button).visible)
            // A focus moved by the app while the keyboard is in use.
            Tokens.keyboardInUse = true
            verify(ring(button).visible)
        }

        function test_themeChangesWhileOpen() {
            Tokens.scheme = Qt.ColorScheme.Dark
            verify(Tokens.dark)
            const before = String(field.color)
            const height = button.height
            Tokens.scheme = Qt.ColorScheme.Light
            verify(!Tokens.dark)
            verify(String(field.color) !== before)
            verify(field.color.hslLightness < 0.3)
            compare(button.height, height)
        }

        // Qt builds the shared tooltip, and the controls of its own dialogs, from the application's
        // style: they must be ours.
        function test_qtWearsTheStyle() {
            compare(foreign.height, button.height)
            verify(ring(foreign))
            const ours = button.ToolTip.toolTip
            verify(ours)
            compare(foreign.Qt6.ToolTip.toolTip, ours)
            compare(ours.background.radius, 6)
            verify(Qt.colorEqual(ours.contentItem.color, Tokens.ink))
        }

        function test_widths() {
            compare(bare.width, 40)
            later.visible = true
            compare(named.contentItem.truncated, false)
            verify(named.contentItem.contentWidth > 20)
            verify(combo.implicitWidth > low.implicitWidth)
            verify(longEntry.implicitWidth > 232)
            compare(menu.width, longEntry.implicitWidth + menu.leftPadding + menu.rightPadding)
        }

        // What is on view of the bar's own pieces, from start to end.
        function row() {
            const line = main.parent
            if (isPolishScheduled(line))
                waitForPolish(line)
            const items = bar.shown
            for (let i = 1; i < items.length; ++i)
                compare(items[i].x, items[i - 1].x + items[i - 1].width)
            compare(bar.width, items[items.length - 1].x + items[items.length - 1].width)
            return items
        }
        // Where the bar draws a line between two of them.
        function divisions() {
            const lines = []
            for (const item of bar.children) {
                if (item.before !== undefined && item.visible)
                    lines.push(item.x)
            }
            return lines.sort((a, b) => a - b)
        }

        function test_aBarJoinsItsPieces() {
            compare(row(), [main, download, folder, star, views])
            verify(main.background.roundStart && !main.background.roundEnd)
            verify(!download.button.background.roundStart && !download.arrow.background.roundEnd)
            verify(!folder.background.roundStart && !folder.background.roundEnd)
            // Of a piece made of others, only the outermost.
            verify(!list.background.roundStart && !list.background.roundEnd)
            verify(!covers.background.roundStart && covers.background.roundEnd)
            // None beside the blue one nor what is under the pointer; what is on keeps both of its.
            compare(divisions(), [folder.x, star.x, views.x])
            star.checked = true
            compare(divisions(), [folder.x, star.x, views.x])
            star.checked = false
            mousePress(folder)
            compare(divisions(), [views.x])
            mouseRelease(folder)
            compare(divisions(), [folder.x, star.x, views.x])
            Tokens.keyboardInUse = true
            star.forceActiveFocus(Qt.TabFocusReason)
            compare(divisions(), [folder.x])
            star.focus = false
            compare(divisions(), [folder.x, star.x, views.x])

            main.wanted = false
            compare(row()[0], download)
            verify(download.button.background.roundStart && !download.arrow.background.roundStart)
            main.wanted = true
            compare(row()[0], main)
        }

        // Two that are on are two lines, with the joint between them; the options of one choice, none.
        function test_whatIsOnIsUnderlinedByItself() {
            const underline = item => {
                const line = Array.from(item.background.children).find(child => child instanceof Loader && child.active)
                return line ? [line.x, line.x + line.width] : null
            }
            const joints = it => Array.from(it.bar.children).filter(item => item.before !== undefined && item.visible).map(item => item.x)
            const days = barOf([aText, aText, aText])
            const [first, second, third] = days.items
            const joint = days.line.joint
            verify(joint >= 1)
            for (const day of days.items)
                compare(underline(day), null)
            first.checked = second.checked = true
            verifyJoined(days, days.items)
            compare(underline(first), [0, first.width])
            compare(underline(second), [joint, second.width])
            compare(underline(third), null)
            compare(joints(days), [second.x, third.x])

            const choice = createTemporaryObject(threeChoices, root, { y: 280 })
            compare(choice.shown.length, 3)
            compare(joints({ bar: choice }), [])
            choice.shown[1].selected = true
            compare(joints({ bar: choice }), [])
        }

        function test_aBarMakesRoomInOrder() {
            const whole = bar.width
            compare(bar.fullWidth, whole)
            let before = 0
            const seen = []
            for (bar.available = Math.ceil(whole); bar.lacking === 0; bar.available -= 1) {
                const room = bar.available
                verify(bar.width <= room, `${bar.width} in ${room}`)
                const gone = [folder.folded, star.folded, download.button.narrowed]
                const count = gone.filter(Boolean).length
                // Each only after the one before it, and none comes back in a narrower one.
                verify(count >= before)
                if (count > before)
                    seen.push(gone.map(Number).join(""))
                before = count
                compare(more.visible, count > 0)
                compare(folder.visible, !folder.folded)
                compare(star.visible, !star.folded)
                compare(row()[row().length - 1], more.visible ? more : views)
            }
            compare(seen, ["100", "110", "111"])
            compare(words(download.button), "")
            compare(download.width, 88)
            verify(download.visible)
            // With no more to give, the page's main one gives up as much of its text.
            compare(bar.width - bar.lacking, bar.available)
            compare(bar.fullWidth, whole)
            bar.available = Infinity
            compare(bar.width, whole)
            compare(words(download.button), "Descargar restantes (19)")
        }

        // What does not apply takes no place, and nothing of it is under «⋯».
        function test_whatIsNotWantedIsNowhere() {
            folder.wanted = false
            verify(!folder.visible && !folder.folded)
            bar.available = bar.width - 1
            verify(star.folded && !folder.folded && more.visible)
            folder.wanted = true
            bar.available = Infinity
            verify(folder.visible && !more.visible)
            // Nor of one that never makes room: the others do not leave for what is not there.
            const whole = bar.fullWidth
            main.wanted = false
            verify(bar.fullWidth < whole)
            compare(bar.width, bar.fullWidth)
            bar.available = bar.fullWidth
            verify(folder.visible && !more.visible)
            bar.available = Infinity
            main.wanted = true
        }

        // The page may give it what it takes, up to what there is, from the moment it is made.
        function test_aBarIsMeasuredByWhatItTakes() {
            failOnWarning(/Binding loop/)
            const page = createTemporaryObject(measured, root)
            compare(page.actions.lacking, 0)
            compare(page.actions.width, page.width)
            page.text = "Continuar por donde ibas"
            compare(page.actions.width, page.width)
            page.room = page.width - 1
            verify(page.actions.width <= page.room)
        }

        // Made before it is a piece: Qt says that a ComboBox measured while it is made is a loop.
        function add(kinds, bar) {
            const line = Array.from(bar.children).find(item => item instanceof Row)
            return kinds.map(kind => {
                const item = createTemporaryObject(kind, root)
                item.parent = line
                return item
            })
        }
        function barOf(kinds) {
            const made = createTemporaryObject(frame, root, { y: 280 })
            return { bar: made, line: Array.from(made.children).find(item => item instanceof Row), items: add(kinds, made) }
        }
        // Each piece in its place, with the corners of the bar at its ends and nowhere else.
        function verifyJoined(it, expected) {
            if (isPolishScheduled(it.line))
                waitForPolish(it.line)
            const shown = it.bar.shown
            compare(shown.length, expected.length)
            let x = 0
            for (const [index, item] of shown.entries()) {
                compare(item, expected[index])
                verify(item.visible && item.width > 0)
                compare(item.x, x)
                x += item.width
                for (const [side, last] of [["roundStart", index === 0], ["roundEnd", index === shown.length - 1]]) {
                    const end = it.bar.end(item, side === "roundStart" ? "startPiece" : "endPiece")
                    const face = end.background?.[side] !== undefined ? end.background : end.background?.children[0]
                    if (face?.[side] !== undefined)
                        compare(face[side], last, side)
                }
            }
            compare(it.bar.width, x)
        }

        // Every piece a page may write, in every place.
        function test_everyPieceEverywhere_data() {
            const kinds = [["Button", aButton, 44], ["Button without icon", aText], ["ToolButton", aTool], ["Bar of two", aPair, 88],
                           ["SegmentedControl", aChoice], ["SegmentedControl of icons", anIconChoice, 88], ["Bar", aGroup],
                           ["Bar with an icon", aMixedGroup, 44], ["ComboBox", aCombo], ["Switch", aSwitch], ["SearchField", aSearch],
                           ["SpinBox", aSpin], ["TextField", aField], ["Label", aLabel], ["CheckBox", aCheck],
                           ["RadioButton", aRadio], ["BusyIndicator", aBusy], ["ProgressBar", aProgress]]
            const places = [["alone", []], ["first", [1]], ["middle", [0, 1]], ["last", [0]]]
            const rows = []
            for (const [name, kind, icon] of kinds) {
                for (const [place, others] of places) {
                    for (const nested of [false, true])
                        rows.push({ tag: `${name}, ${place}${nested ? ", nested" : ""}`, kind: kind, icon: icon ?? 0, others: others, nested: nested })
                }
            }
            return rows
        }
        function test_everyPieceEverywhere(data) {
            failOnWarning(/.*/)
            const before = data.others.includes(0) ? [aText] : []
            const after = data.others.includes(1) ? [aBlue] : []
            const it = barOf(before.concat(data.nested ? frame : data.kind, after, anOverflow))
            const { bar, items } = it
            const others = items.pop()
            const piece = items[before.length]
            const inner = data.nested ? add([data.kind], piece)[0] : piece
            bar.overflow = others
            bar.yields = [piece]
            const whole = bar.fullWidth

            // All of it fits.
            bar.available = whole
            verifyJoined(it, items)
            compare(bar.width, whole)
            verify(!piece.folded && bar.lacking === 0)

            // It leaves for «⋯», and comes back to its place.
            const wide = piece.width
            bar.available = whole - 1
            verify(piece.folded && !piece.visible && !inner.visible)
            verifyJoined(it, items.filter(item => item !== piece).concat(others))
            compare(bar.width, whole - wide + 44)
            compare(bar.lacking, Math.max(0, bar.width - bar.available))
            compare(bar.fullWidth, whole)
            piece.wanted = false
            verify(!piece.folded && !piece.visible && !others.visible)
            piece.wanted = true
            bar.available = Infinity
            verifyJoined(it, items)

            // Or its icon stays, if it has one; what has none is whole and is counted as missing.
            if (piece.keepsIcon !== undefined) {
                piece.keepsIcon = true
                bar.available = whole - 1
                verifyJoined(it, items)
                verify(!piece.folded)
                compare(piece.width, piece.iconWidth)
                if (data.icon > 0)
                    verify(piece.width < wide)
                else
                    compare(piece.width, wide)
                if (data.icon > 44 || data.kind === aButton)
                    compare(piece.width, data.icon)
                compare(bar.width - bar.lacking, data.icon > 0 ? bar.width : whole - 1)
                compare(bar.fullWidth, whole)
                bar.available = Infinity
                compare(piece.width, wide)
            }
            wait(0)
        }

        // Where there is no «⋯» nothing leaves: its icon stays, or the log says that it cannot.
        function test_nothingLeavesWithoutAnOverflow() {
            failOnWarning(/.*/)
            const it = barOf([aText, aButton])
            it.bar.yields = [it.items[1]]
            it.bar.available = it.bar.fullWidth - 1
            verifyJoined(it, it.items)
            compare(it.items[1].width, 44)
            compare(words(it.items[1]), "")
            wait(0)
        }
        function test_whatCannotYieldIsSaid_data() {
            return [{ tag: "no icon nor overflow", kinds: [aText, aText], says: /neither an icon to stay as/ },
                    { tag: "a field without overflow", kinds: [aText, aCombo], says: /neither an icon to stay as/ },
                    { tag: "no piece", kinds: [aText, anItem], says: /no piece of it that can/ },
                    { tag: "hidden by the page", kinds: [aText, aText], says: /say «wanted»/, hidden: true },
                    { tag: "wider than its text", kinds: [aText, aText], says: /leave it its own width/, wide: true }]
        }
        function test_whatCannotYieldIsSaid(data) {
            failOnWarning(/TypeError|ReferenceError|loop/)
            ignoreWarning(data.says)
            const it = barOf(data.kinds)
            const whole = it.bar.fullWidth
            if (data.wide) {
                it.items[1].width = 300
                it.items[0].wanted = false
            } else if (data.hidden) {
                it.items[1].visible = false
            } else {
                it.bar.yields = [it.items[1]]
                it.bar.available = whole - 1
                verifyJoined(it, it.items)
                compare(it.bar.width, whole)
                compare(it.bar.lacking, 1)
            }
            wait(0)
        }

        // The body goes under all but the corners of a blue one, whatever bars are inside.
        function test_theBodyIsUnderEveryPlainPiece_data() {
            return [{ tag: "plain", kinds: [aText, aText], from: false, to: false },
                    { tag: "blue first", kinds: [aBlue, aText], from: true, to: false },
                    { tag: "blue last", kinds: [aText, aBlue], from: false, to: true },
                    { tag: "blue, off", kinds: [aBlue, aText], off: true, from: false, to: false },
                    { tag: "nested, blue first", nested: [aBlue, aText], kinds: [frame, aText], from: true, to: false },
                    { tag: "nested, blue last", nested: [aText, aBlue], kinds: [frame], from: false, to: true },
                    { tag: "nested, blue first and off", nested: [aBlue, aText], kinds: [frame, aText], off: true, from: false, to: false }]
        }
        function test_theBodyIsUnderEveryPlainPiece(data) {
            const it = barOf(data.kinds)
            const inner = add(data.nested ?? [], it.items[0])
            const leaves = inner.concat(it.items.slice(data.nested ? 1 : 0))
            if (data.off)
                leaves[0].enabled = false
            const body = it.bar.children[0]
            compare(body.x, data.from ? 12 : 0)
            compare(body.x + body.width, it.bar.width - (data.to ? 12 : 0))
            compare(body.topLeftRadius, data.from ? 0 : 12)
            compare(body.topRightRadius, data.to ? 0 : 12)
        }

        // At 125 % and 150 % a bar begins where the page has room for it, which may be between two pixels.
        function test_twoBlueOnesMeetWithoutASeam_data() {
            return [0, 0.25, 0.5, 0.75].map(at => ({ tag: at + " of a pixel", at: at }))
        }
        function test_twoBlueOnesMeetWithoutASeam(data) {
            const it = barOf([aBlue, aBlue, aBlue, aText])
            verifyJoined(it, it.items)
            it.bar.x = 20 + data.at
            it.bar.y = 280 + data.at
            const shot = grabImage(root)
            const blue = it.items[0].background.color
            for (const item of it.items.slice(1, 3)) {
                const joint = 20 + Math.floor(item.x)
                // Above the line that divides them, where nothing but the blue is.
                for (let x = joint - 3; x <= joint + 4; ++x)
                    verify(Math.abs(shot.pixel(x, 286).b - blue.b) < 0.02, `${shot.pixel(x, 286)} at ${x - joint} of the joint`)
            }
        }

        function test_aBarIsBornWithoutRoom() {
            failOnWarning(/.*/)
            const bar = createTemporaryObject(bornNarrow, root, { y: 280 })
            compare(bar.shown.length, 2)
            verify(bar.width <= 200)
            wait(0)
        }
        // What a page puts in a bar of its own takes the same once it has left.
        function test_aPagesOwnItemLeavesAndComesBack() {
            failOnWarning(/.*/)
            const it = barOf([aText, frame, anOverflow])
            const [text, own, others] = it.items
            const item = add([anItem], own)[0]
            it.bar.overflow = others
            it.bar.yields = [own]
            const whole = it.bar.fullWidth
            compare(whole, text.width + 60)
            it.bar.available = whole - 1
            verify(own.folded && !item.visible)
            compare(it.bar.fullWidth, whole)
            verifyJoined(it, [text, others])
            it.bar.available = whole
            verifyJoined(it, [text, own])
            wait(0)
        }
        // Those of a list that is put in another order.
        function test_theCornersFollowTheOrder() {
            const order = () => {
                if (isPolishScheduled(chipRows.parent))
                    waitForPolish(chipRows.parent)
                const shown = chipped.shown
                compare(shown.map(item => item.background.roundStart), [true, false, false])
                compare(shown.map(item => item.background.roundEnd), [false, false, true])
                for (let i = 1; i < shown.length; ++i)
                    compare(shown[i].x, shown[i - 1].x + shown[i - 1].width)
                compare(Array.from(chipped.children).filter(item => item.before !== undefined && item.visible)
                        .map(item => item.x).sort((a, b) => a - b), [shown[1].x, shown[2].x])
                return shown.map(item => item.name)
            }
            compare(order(), ["Uno", "Dos", "Tres, más largo"])
            chips.move(0, 2, 1)
            compare(order(), ["Dos", "Tres, más largo", "Uno"])
            chips.move(1, 0, 1)
            compare(order(), ["Tres, más largo", "Dos", "Uno"])
            chips.move(0, 2, 1)
            chips.move(0, 1, 1)
            compare(order(), ["Uno", "Dos", "Tres, más largo"])
        }

        function test_theKeyboardGoesOnFromWhatLeaves_data() {
            return [{ tag: "a button folds", kind: aButton }, { tag: "a field folds", kind: aSearch },
                    { tag: "a bar of two folds", kind: aPair }, { tag: "no longer applies", kind: aButton, gone: true },
                    { tag: "the last no longer applies", kind: aButton, gone: true, last: true },
                    { tag: "is made no more", kind: aButton, destroyed: true }]
        }
        function test_theKeyboardGoesOnFromWhatLeaves(data) {
            const it = barOf(data.last ? [aText, data.kind, anOverflow] : [aText, data.kind, aBlue, anOverflow])
            const piece = it.items[1]
            const others = it.items[it.items.length - 1]
            it.bar.overflow = others
            it.bar.yields = [piece]
            const inner = piece.arrow ?? (piece.contentItem.cursorPosition !== undefined ? piece.contentItem : piece)
            // Nothing left to do when it arrives: the bar learns of it by itself.
            wait(0)
            inner.forceActiveFocus(Qt.TabFocusReason)
            verify(inner.activeFocus)
            wait(0)
            if (data.destroyed)
                piece.destroy()
            else if (data.gone)
                piece.wanted = false
            else
                it.bar.available = it.bar.fullWidth - 1
            const heir = data.destroyed || data.last ? it.items[0] : data.gone ? it.items[2] : others
            tryCompare(heir, "activeFocus", true)
            if (data.destroyed || data.gone)
                return
            // With room again «⋯» is what leaves.
            it.bar.available = Infinity
            tryCompare(it.items[2], "activeFocus", true)
            // Given back to one that is not there, as a menu does when it closes.
            it.bar.available = it.bar.fullWidth - 1
            wait(0)
            inner.forceActiveFocus(Qt.PopupFocusReason)
            tryCompare(others, "activeFocus", true)
        }
        // One that stays keeps it, and what is out of the bar is never taken from.
        function test_theKeyboardStaysWhereItIs() {
            const it = barOf([aText, aButton, anOverflow])
            it.bar.overflow = it.items[2]
            it.bar.yields = [it.items[1]]
            for (const item of [it.items[0], button]) {
                item.forceActiveFocus(Qt.TabFocusReason)
                it.bar.available = it.bar.fullWidth - 1
                wait(0)
                verify(item.activeFocus)
                it.bar.available = Infinity
                it.items[1].wanted = false
                wait(0)
                verify(item.activeFocus)
                it.items[1].wanted = true
            }
            // Taken elsewhere as its piece goes, by a dialog for one.
            chipRows.itemAt(0).forceActiveFocus(Qt.TabFocusReason)
            wait(0)
            chips.remove(0)
            button.forceActiveFocus(Qt.OtherFocusReason)
            wait(0)
            verify(button.activeFocus)
            chips.insert(0, { name: "Uno" })
        }

        // The one a page lets shrink, in a bar that no main action leads.
        function test_aFieldGivesWhatIsMissing() {
            failOnWarning(/.*/)
            const bar = createTemporaryObject(elastic, root, { y: 280 })
            const whole = bar.fullWidth
            compare(bar.width, whole)
            bar.available = whole - 60
            compare(bar.shown[0].width, 180)
            compare(bar.width, bar.available)
            compare(bar.fullWidth, whole)
        }

        function test_theArrowsSkipAnOptionThatIsOff() {
            const choice = createTemporaryObject(threeChoices, root)
            const [one, two, three] = choice.shown
            one.forceActiveFocus(Qt.TabFocusReason)
            two.enabled = false
            keyClick(Qt.Key_Right)
            verify(three.activeFocus)
            keyClick(Qt.Key_Left)
            verify(one.activeFocus)
            three.enabled = false
            keyClick(Qt.Key_Right)
            verify(one.activeFocus)
        }

        function test_theArrowsGoThroughAChoice() {
            list.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Right)
            verify(covers.activeFocus)
            keyClick(Qt.Key_Right)
            verify(covers.activeFocus)
            keyClick(Qt.Key_Left)
            verify(list.activeFocus)
            clicks.target = covers
            clicks.clear()
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Space)
            compare(clicks.count, 1)
        }

        // The words on view in a button's label, and nothing while there are none.
        function words(control) {
            for (const item of control.contentItem.children) {
                if (item instanceof Text)
                    return item.visible && item.width > 0 && !item.truncated ? item.text : ""
            }
            return "missing"
        }

        function test_displayMayChangeLater_data() {
            return [{ control: narrowing, tag: "from the icon" }, { control: widening, tag: "from both" }]
        }
        function test_displayMayChangeLater(data) {
            const control = data.control
            const only = control.display === Button.IconOnly
            const before = control.width
            compare(words(control), only ? "" : "Descargar")
            control.display = only ? Button.TextBesideIcon : Button.IconOnly
            tryVerify(() => only ? control.width > before : control.width < before)
            compare(words(control), only ? "Descargar" : "")
            control.display = only ? Button.IconOnly : Button.TextBesideIcon
            tryCompare(control, "width", before)
            compare(words(control), only ? "" : "Descargar")
            control.display = Button.TextOnly
            tryVerify(() => words(control) === "Descargar")
            verify(!control.contentItem.children[0].active)
            control.display = only ? Button.IconOnly : Button.TextBesideIcon
        }

        function test_comboChoosesAndFits() {
            for (const item of [combo, low]) {
                mouseClick(item)
                tryVerify(() => item.popup.opened)
                compare(item.popup.contentItem.height, item.count * 40)
                const top = item.popup.contentItem.mapToItem(root, 0, 0).y
                verify(top >= 0 && top + item.popup.contentItem.height <= root.height)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Return)
                tryVerify(() => !item.popup.visible)
                compare(item.currentIndex, 1)
            }
        }

        // The arrows point at an option; the mark stays on the chosen one until Return.
        function test_comboMarksTheChosen() {
            combo.currentIndex = 0
            mouseClick(combo)
            tryVerify(() => combo.popup.opened)
            keyClick(Qt.Key_Down)
            const options = combo.popup.contentItem
            verify(options.itemAtIndex(0).ticked && !options.itemAtIndex(0).highlighted)
            verify(!options.itemAtIndex(1).ticked && options.itemAtIndex(1).highlighted)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !combo.popup.visible)
        }

        // The window's notice (Toast) is over a dialog, and under what is being chosen from.
        function test_whatIsOpenIsOverANotice() {
            const notice = 200
            menu.popup(root, 300, 100)
            tryVerify(() => menu.opened)
            verify(menu.contentItem.parent.z > notice)
            menu.close()
            mouseClick(low)
            tryVerify(() => low.popup.opened)
            verify(low.popup.contentItem.parent.z > notice)
            low.popup.close()
            tryVerify(() => !low.popup.visible && !menu.visible)
        }

        function test_whatIsWrittenHasTheEditMenu_data() {
            return [{ tag: "TextField", editor: field }, { tag: "SpinBox", editor: spin.contentItem },
                    { tag: "ComboBox", editor: written.contentItem }]
        }
        function test_whatIsWrittenHasTheEditMenu(data) {
            const edit = data.editor.ContextMenu.menu
            verify(edit)
            compare(edit.editor, data.editor)
            mouseClick(data.editor, 20, data.editor.height / 2, Qt.RightButton)
            tryVerify(() => edit.opened)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !edit.visible)
            // Where nothing is written there is none.
            verify(!combo.contentItem.ContextMenu.menu)
        }

        // A name comes from outside: its signs are letters, never a format.
        function test_textsArePlain() {
            for (const item of [bare, box, named, shortEntry, button.ToolTip.toolTip])
                compare(item.contentItem.textFormat, Text.PlainText, String(item))
        }

        function test_quietTextsReadOnEverySurface_data() {
            return [{ tag: "dark", scheme: Qt.ColorScheme.Dark }, { tag: "light", scheme: Qt.ColorScheme.Light }]
        }
        function test_quietTextsReadOnEverySurface(data) {
            Tokens.scheme = data.scheme
            const linear = part => part <= 0.04045 ? part / 12.92 : Math.pow((part + 0.055) / 1.055, 2.4)
            const light = color => 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b)
            for (const text of ["muted", "secondary", "accentText", "success", "warning", "danger"]) {
                for (const surface of ["canvas", "base", "overlay"]) {
                    // Alone, and under the fill of a row with the pointer.
                    for (const fill of [0, 0.12]) {
                        const tones = [light(Tokens[text]), light(Qt.tint(Tokens[surface], Tokens.layer(fill)))]
                        const ratio = (Math.max(...tones) + 0.05) / (Math.min(...tones) + 0.05)
                        verify(ratio >= 4.5, `${text} on ${surface} + ${fill}: ${ratio.toFixed(2)}`)
                    }
                }
            }
        }

        // An endless animation wakes the computer at every refresh of the screen, seen or not.
        function test_nothingMovesUnseen() {
            const line = endless.contentItem.children[0]
            let from = line.sweep
            tryVerify(() => line.sweep !== from)
            Tokens.unseen = true
            compare(Tokens.medium, 0)
            from = line.sweep
            wait(100)
            compare(line.sweep, from)
            Tokens.unseen = false
            tryVerify(() => line.sweep !== from)
        }

        function test_spinBoxLessIsOnTheLeft() {
            mouseClick(spin, 10, 18)
            compare(spin.value, 1)
            mouseClick(spin, spin.width - 10, 18)
            mouseClick(spin, spin.width - 10, 18)
            compare(spin.value, 3)
        }

        function test_scrollStopsAtItsEnds() {
            const page = scroll.contentItem
            verify(page.contentHeight > page.height)
            // Its bar says how much of the page is seen, and where, and moves it.
            const bar = scroll.ScrollBar.vertical
            fuzzyCompare(bar.size, page.height / page.contentHeight, 0.001)
            bar.position = 0.5 * (1 - bar.size)
            fuzzyCompare(page.contentY, 0.5 * (page.contentHeight - page.height), 1)
            page.contentY = 0
            fuzzyCompare(bar.position, 0, 0.001)
            page.flick(0, 4000)
            for (let turn = 0; turn < 10; ++turn) {
                verify(page.contentY >= 0)
                wait(16)
            }
            page.cancelFlick()
            page.flick(0, -40000)
            for (let turn = 0; turn < 40; ++turn) {
                verify(page.contentY <= page.contentHeight - page.height)
                wait(16)
            }
            tryCompare(page, "contentY", page.contentHeight - page.height)
        }

        function test_dialogButtons() {
            dialog.open()
            tryVerify(() => dialog.opened)
            compare(accept.height, Tokens.controlHeight)
            compare(cancel.height, Tokens.controlHeight)
            // The action, then Cancelar, against the right edge.
            const first = accept.mapToItem(root, 0, 0).x
            const second = cancel.mapToItem(root, 0, 0).x
            verify(first < second)
            verify(accept.highlighted && !cancel.highlighted)
            compare(Math.round(second + cancel.width), dialog.x + dialog.width - 24)
            mouseClick(accept)
            tryVerify(() => !dialog.visible)
            compare(dialog.result, Dialog.Accepted)
        }
    }
}
