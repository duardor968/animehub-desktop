import QtQuick
import QtQuick.Controls as Qt6
import QtTest
import AnimeHub.Controls

// AnimeHub's own controls, and what Qt draws itself in the application's style.
Item {
    id: root
    readonly property Menu choices: menu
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
        SplitButton { id: download; keepsIcon: true; text: "Descargar restantes (19)"; iconSource: "image://glyph/e896"; menu: root.choices }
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
                SplitButton { id: second; keepsIcon: true; text: "Descargar"; iconSource: "image://glyph/e896"; menu: root.choices }
                Button { id: aside; text: "Abrir la carpeta"; icon.source: "image://glyph/e896" }
                ToolButton { id: rest; text: "Más opciones"; display: ToolButton.IconOnly; icon.source: "image://glyph/e712" }
            }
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
            // None beside the blue one nor the one that is on.
            compare(divisions(), [folder.x, star.x])
            mousePress(folder)
            compare(divisions(), [])
            mouseRelease(folder)
            compare(divisions(), [folder.x, star.x])

            main.wanted = false
            compare(row()[0], download)
            verify(download.button.background.roundStart && !download.arrow.background.roundStart)
            main.wanted = true
            compare(row()[0], main)
        }

        function test_aBarMakesRoomInOrder() {
            const whole = bar.width
            compare(bar.fullWidth, whole)
            let before = 0
            const seen = []
            for (bar.available = Math.ceil(whole); bar.lacking === 0; bar.available -= 1) {
                const room = bar.available
                verify(bar.width <= room, `${bar.width} in ${room}`)
                const gone = [folder.folded, star.folded, download.given]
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
            compare(download.button.display, Button.IconOnly)
            verify(download.visible)
            // With no more to give, the page's main one gives up as much of its text.
            compare(bar.width - bar.lacking, bar.available)
            compare(bar.fullWidth, whole)
            bar.available = Infinity
            compare(bar.width, whole)
            compare(download.button.display, Button.TextBesideIcon)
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
            compare(accept.height, Tokens.primaryHeight)
            compare(cancel.height, Tokens.primaryHeight)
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
