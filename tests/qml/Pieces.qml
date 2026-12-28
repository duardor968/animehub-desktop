pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Every shared piece with its states on one sheet, over the art of the library's featured anime:
//   python scripts/smoke.py --theme light capture --only pieces
// or, its beginning on a profile of one's own:
//   AnimeHub --data-dir <profile> --smoke-hidden-native --smoke-screenshot pieces.png \
//     --smoke-size 1500x1000 --smoke-theme light --smoke-sheet tests/qml/Pieces.qml
// The app never loads it by itself.
Rectangle {
    id: sheet

    required property AppController app
    readonly property var featured: app.library.featured
    // A franchise of its library, the first on the poster.
    readonly property var franchise: app.library.sampleWorks()
    // The menu, the dialog and the notice, over the end of the sheet.
    property bool popups: true

    color: Tokens.canvas
    onPopupsChanged: showPopups()
    Component.onCompleted: showPopups()

    function showPopups() {
        if (!popups)
            return
        menu.rebuild()
        menu.popup(sheet, 60, sheet.height - 260)
        confirm.ask("¿Quitar de la biblioteca?", "Se conservan los episodios descargados.", "Quitar", "Cancelar", null)
        toast.show("Añadido a la biblioteca", false, "Deshacer", null)
    }

    component Heading: Label {
        font.pixelSize: Tokens.metaSize
        color: Tokens.muted
        topPadding: 12
    }
    component Line: Flow {
        width: column.width
        spacing: 14
    }

    Flickable {
        objectName: "pieces"
        anchors.fill: parent
        contentHeight: column.y + column.height + 320 // room for what goes over the end

        Backdrop {
            width: parent.width
            height: 420
            leftZone: 288
            rightZone: 300
            source: sheet.featured.backdropUrl ?? ""
            fallback: sheet.featured.posterUrl ?? ""
        }

        Column {
            id: column
            x: 32
            y: 24
            width: parent.width - 64
            spacing: 10

            PageHeading {
                width: parent.width
                title: "Animes"
                count: "185"
                detail: "Actualizado a las 10:41"
                ViewSwitch {
                    options: [{ text: "Portadas", value: 0 }, { text: "Detalles", value: 1 }]
                    value: 0
                }
            }

            Heading { text: "Botones" }
            Line {
                Button { text: "Continuar ep. 5"; highlighted: true; icon.source: Theme.source(Theme.icon.play) }
                Button { text: "Ver ficha" }
                Button { text: "Programar"; checked: true; icon.source: Theme.source(Theme.icon.clock) }
                Button { text: "Ver horario"; flat: true }
                Button { text: "Reanudar"; enabled: false }
                Button { text: "Principal"; enabled: false; highlighted: true }
                SplitButton { text: "Descargar ep. 12"; highlighted: true; iconSource: Theme.source(Theme.icon.download); menu: menu }
                SplitButton { text: "Descargar todo (12)"; menu: menu }
                ToolButton { icon.source: Theme.source(Theme.icon.settings); display: AbstractButton.IconOnly; text: "Ajustes" }
                BackLink { text: "Horario" }
                LinkText { text: "Fantasía" }
                ViewSwitch {
                    options: [{ text: "Todos", value: 0 }, { text: "Solo los que sigo", value: 1 }]
                    value: 1
                }
                ViewSwitch {
                    enabled: false
                    options: [{ text: "Portadas", value: 0 }, { text: "Detalles", value: 1 }]
                    value: 0
                }
            }

            Heading { text: "Barras" }
            Line {
                Bar {
                    Button { text: "Continuar ep. 5"; highlighted: true; icon.source: Theme.source(Theme.icon.play) }
                    SplitButton { text: "Descargar restantes (19)"; iconSource: Theme.source(Theme.icon.download); menu: menu }
                    Button { text: "Abrir la carpeta"; icon.source: Theme.source("e838") }
                    ToolButton { icon.source: Theme.source(Theme.icon.starFilled); display: AbstractButton.IconOnly; text: "Quitar de favoritos"; checked: true }
                    ToolButton { icon.source: Theme.source("ea8f"); display: AbstractButton.IconOnly; text: "Sin avisos"; checked: true }
                    ToolButton { icon.source: Theme.source(Theme.icon.more); display: AbstractButton.IconOnly; text: "Más opciones" }
                }
                Bar {
                    Button { text: "Mostrar los 4 vistos"; flat: true }
                    SearchField { placeholderText: "Buscar un episodio" }
                    ComboBox { model: ["Título", "Última actividad"] }
                    ViewSwitch {
                        options: [{ text: "Lista", value: 0 }, { text: "Portadas", value: 1 }]
                        value: 1
                    }
                    ToolButton { icon.source: Theme.source(Theme.icon.multiSelect); display: AbstractButton.IconOnly; text: "Seleccionar episodios" }
                }
                Bar {
                    Button { text: "Pausar cola"; icon.source: Theme.source(Theme.icon.pause) }
                    Bar {
                        Label { height: parent.height; leftPadding: 18; text: "Paralelas"; verticalAlignment: Text.AlignVCenter; font.weight: Font.DemiBold }
                        SpinBox { width: 120; value: 2; from: 1; to: 6 }
                    }
                    Switch { text: "Avisos"; checked: true }
                    Button { text: "Principal"; highlighted: true; enabled: false }
                }
                // Where it does not fit: «Abrir la carpeta» has left, and downloading is its icon.
                Bar {
                    available: 330
                    yields: [leaving, narrowed]
                    overflow: others
                    Button { text: "Continuar ep. 5"; highlighted: true; icon.source: Theme.source(Theme.icon.play) }
                    SplitButton { id: narrowed; keepsIcon: true; text: "Descargar restantes (19)"; iconSource: Theme.source(Theme.icon.download); menu: menu }
                    Button { id: leaving; text: "Abrir la carpeta" }
                    ToolButton { id: others; wanted: false; icon.source: Theme.source(Theme.icon.more); display: AbstractButton.IconOnly; text: "Más opciones" }
                }
            }

            Heading { text: "Campos" }
            Line {
                SearchField { placeholderText: "Buscar en la biblioteca" }
                SearchField { text: "Kimetsu" }
                TextField { placeholderText: "Nombre" }
                ComboBox { model: ["Cualquier estado", "En emisión"] }
                SpinBox { value: 3 }
                CheckBox { text: "Solo en disco"; checked: true }
                RadioButton { text: "JDownloader"; checked: true }
                RadioButton { text: "Directa" }
                Switch { text: "Avisos"; checked: true }
                ProgressBar { width: 160; value: 0.4 }
                ProgressBar { width: 160; indeterminate: true }
                BusyIndicator {}
            }

            Heading { text: "Estados y avisos" }
            Line {
                StateChip { text: "Emitido" }
                StateChip { text: "Retrasado" }
                StateChip { text: "Falló"; mood: "bad" }
                StateChip { text: "Próximamente" }
                StateChip { text: "Emitido"; onArt: true }
                NewBadge {}
            }
            RowLayout {
                width: parent.width
                spacing: 14
                Notice { Layout.fillWidth: true; Layout.preferredWidth: 1; text: "La cola está en pausa"; glyph: Theme.icon.pause; action: "Reanudar cola" }
                OfflineNotice { Layout.fillWidth: true; Layout.preferredWidth: 1; since: "las 10:41" }
                Notice { Layout.fillWidth: true; Layout.preferredWidth: 1; text: "No se pudo descargar el episodio 3"; tone: Tokens.danger }
            }

            Shelf {
                width: parent.width
                title: "Para ver"
                count: 6
                model: sheet.app.library.readyShelf
                Button { text: "Descargar 26 episodios"; icon.source: Theme.source(Theme.icon.download) }
            }
            // On its own: it paints all there is above it in what holds it.
            Item {
                width: parent.width
                height: bar.height
                PinnedBar {
                    id: bar
                    shown: true
                    title: sheet.featured.title ?? "Un anime"
                    posterUrl: sheet.featured.posterUrl ?? ""
                    actions: Bar {
                        SplitButton { text: "Descargar todo (12)"; highlighted: true; iconSource: Theme.source(Theme.icon.download); menu: menu }
                        ToolButton { icon.source: Theme.source(Theme.icon.more); display: AbstractButton.IconOnly; text: "Más opciones" }
                    }
                }
            }

            Heading { text: "Tarjetas" }
            Line {
                spacing: Theme.posterGap
                Repeater {
                    model: [
                        { caption: "En emisión · 12 ep.", owned: true, quickAtRest: true, action: "play", progress: 0.4 },
                        { caption: "De lado", franchise: "side" },
                        { caption: "Tomos", franchise: "books" },
                        { caption: "Finalizado", fresh: true, action: "download", quickAtRest: true },
                        { caption: "Elegido", selected: true, progress: 0.4 },
                        { caption: "Con otros elegidos", selecting: true },
                        { caption: "Franquicia, en parte", selecting: true, partly: true, franchise: "side" }
                    ]
                    PosterCard {
                        required property var modelData
                        width: 150
                        text: sheet.featured.title ?? "Un anime de nombre largo para ver dos líneas"
                        posterUrl: (modelData.franchise ? sheet.franchise[0]?.posterUrl : sheet.featured.posterUrl) ?? ""
                        caption: modelData.caption
                        owned: modelData.owned ?? false
                        inside: modelData.franchise ? sheet.franchise.slice(1) : []
                        stacking: modelData.franchise ?? "side"
                        selectable: !owned // never both on that corner
                        selected: modelData.selected ?? false
                        selecting: modelData.selecting ?? false
                        partly: modelData.partly ?? false
                        fresh: modelData.fresh ?? false
                        progress: modelData.progress ?? -1
                        quickAction: modelData.action ?? ""
                        quickAtRest: modelData.quickAtRest ?? false
                    }
                }
                Repeater {
                    model: [
                        { caption: "Quedan 12 min", action: "play", progress: 0.5, fresh: true },
                        { caption: "No se pudo descargar", action: "retry", progress: 0.3, mood: "bad" },
                        { caption: "Buscando servidor", action: "pause", busy: true, selected: true, labelled: true }
                    ]
                    EpisodeCard {
                        required property var modelData
                        required property int index
                        width: 236
                        text: "Episodio " + (index + 1)
                        stillUrl: sheet.featured.backdropUrl || sheet.featured.posterUrl || ""
                        caption: modelData.caption
                        quickAction: modelData.action
                        progress: modelData.progress ?? -1
                        fresh: modelData.fresh ?? false
                        mood: modelData.mood ?? ""
                        busy: modelData.busy ?? false
                        labelled: modelData.labelled ?? false
                        selectable: true
                        selected: modelData.selected ?? false
                    }
                }
            }
            RowLayout {
                width: parent.width
                spacing: 24
                WideTile {
                    Layout.fillWidth: true
                    text: sheet.featured.title ?? "Un anime"
                    caption: "Ep. 5 · quedan 12 min"
                    pictureUrl: sheet.featured.backdropUrl || sheet.featured.posterUrl || ""
                    quickAction: "play"
                    progress: 0.4
                }
                WideTile {
                    Layout.fillWidth: true
                    poster: true
                    text: sheet.featured.title ?? "Un anime"
                    caption: "3 episodios por descargar"
                    pictureUrl: sheet.featured.posterUrl ?? ""
                    quickAction: "download"
                }
            }
            RowLayout {
                width: parent.width
                spacing: 24
                CardBones { lines: 1; perRow: 4; cardWidth: 130 }
                EmptyState {
                    Layout.fillWidth: true
                    glyph: Theme.icon.library
                    title: "Tu biblioteca está vacía"
                    detail: "Añade un anime desde el catálogo."
                    action: "Ver el catálogo"
                }
            }
        }
    }

    ActionMenu {
        id: menu
        closePolicy: Popup.NoAutoClose
        entries: [play, onDisk, line, remove]
        MenuEntry { id: play; text: "Reproducir" }
        MenuEntry { id: onDisk; text: "Solo en disco"; ticks: true; on: true }
        MenuSeparator { id: line; property bool separator: true }
        MenuEntry { id: remove; text: "Quitar de la biblioteca…"; enabled: false }
    }
    ConfirmDialog {
        id: confirm
        modal: false
        closePolicy: Popup.NoAutoClose
        x: 420
        y: sheet.height - 300
    }
    Toast { id: toast }
}
