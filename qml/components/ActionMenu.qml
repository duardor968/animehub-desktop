import QtQuick
import AnimeHub.Controls

// A menu that lists, each time it opens, only the `entries` that apply: those whose `wanted` is not
// false, with a separator (`separator: true`) only between kept ones.
Menu {
    id: menu

    // Over a notice (Toast), which would keep the pointer from its lines.
    z: 210

    // Every entry, in order.
    property list<QtObject> entries

    // Under `anchor`, left edges aligned, or right edges with `alignRight`; over it where it does
    // not fit under.
    function show(anchor, alignRight) {
        if (entries.length > 0)
            rebuild()
        const top = anchor.mapToItem(null, 0, 0).y
        const above = top + anchor.height + 4 + implicitHeight + bottomMargin > anchor.Window.height
                      && top - 4 - implicitHeight >= topMargin
        popup(anchor, alignRight ? anchor.width - width : 0, above ? -implicitHeight - 4 : anchor.height + 4)
    }

    // At the pointer, for a right click.
    function showAtPointer() {
        if (entries.length > 0)
            rebuild()
        popup()
    }

    // Only what changes moves: taking an entry out and adding it back while the menu shows
    // leaves the menu's list a stale view of it, and hovering the entry then hides it.
    function rebuild() {
        const wanted = []
        for (const entry of entries) {
            if (entry.wanted === false)
                continue
            const last = wanted.length > 0 ? wanted[wanted.length - 1] : null
            if (entry.separator === true && (last === null || last.separator === true))
                continue
            wanted.push(entry)
        }
        if (wanted.length > 0 && wanted[wanted.length - 1].separator === true)
            wanted.pop()
        for (let i = count - 1; i >= 0; --i) {
            if (!wanted.includes(itemAt(i)))
                takeItem(i)
        }
        wanted.forEach((entry, index) => {
            if (itemAt(index) !== entry)
                insertItem(index, entry)
        })
    }
}
