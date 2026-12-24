import QtQuick
import QtQuick.Controls as Qt6
import QtTest
import AnimeHub.Controls

// AnimeHub's own controls, and what Qt draws itself in the application's style.
Item {
    id: root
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
            compare(menu.width, longEntry.implicitWidth + 12)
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
