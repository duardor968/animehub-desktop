pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import QtQuick.Effects
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Almacenamiento: the disk, what watched episodes would give back, and what each anime
// takes. For the keyboard the animes are one stop: the arrows go through them, Space chooses one
// and Delete asks to clean it.
Item {
    id: page

    required property AppController app
    property bool shown: false
    property int margin: 36

    readonly property StorageView storage: app.storage
    readonly property bool choosing: storage.selectedCount > 0
    readonly property bool narrow: width - 2 * margin < 560

    // What had the keyboard went with its anime: it goes to what comes next, undoing it.
    function keepKeyboard() {
        if (!page.shown || page.Window.activeFocusItem?.visible && inside(page.Window.activeFocusItem))
            return
        const head = list.headerItem as Head
        if (head?.undoable)
            head.undoButton.forceActiveFocus(InputModality.reason)
        else if (head?.findButton.visible)
            head.findButton.forceActiveFocus(InputModality.reason)
        else
            list.currentItem?.forceActiveFocus(InputModality.reason)
    }
    function inside(item) {
        for (let at = item; at; at = at.parent)
            if (at === page)
                return true
        return false
    }

    // The files of a disk that is back are linked again, and those of one that went are not.
    function look() {
        app.backup.refreshFiles()
        storage.readDisk()
    }

    function follow() {
        storage.active = shown
        if (shown)
            app.backup.refreshFiles()
    }

    onShownChanged: {
        follow()
        // Over the other categories too, it would outlive what it offers. It is still at the start.
        if (!shown && outcome.actionText === "Deshacer")
            outcome.hide()
    }
    Component.onCompleted: follow()
    Component.onDestruction: storage.active = false
    // Out of the selection before out of Ajustes.
    Keys.onEscapePressed: event => {
        event.accepted = page.choosing && !page.storage.busy
        if (event.accepted)
            page.storage.selectAll(false)
    }

    Connections {
        target: page.storage
        // From another category it is the window that says it.
        enabled: page.shown
        function onMessage(text, problem) { outcome.show(text, problem) }
        // At its start the page says the same, with the same button.
        function onUndoable(text) {
            if (list.atHead)
                page.Accessible.announce(text)
            else {
                outcome.ofCleanup = true
                outcome.show(text, false, "Deshacer", () => page.storage.undo())
            }
        }
        function onBusyChanged() {
            if (!page.storage.busy)
                Qt.callLater(page.keepKeyboard)
        }
    }

    // Every figure of the bar: AnimeHub's, the others', what is free and the whole disk.
    component Key: Row {
        id: key
        required property color tone
        required property string name
        required property string figure

        spacing: 8
        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            width: 10
            height: 10
            radius: 3
            color: key.tone
            border.width: Tokens.outline
            border.color: Tokens.contrastInk
        }
        Label {
            text: key.name
            color: Tokens.secondary
            font.pixelSize: Tokens.metaSize
        }
        Label {
            text: key.figure
            font.pixelSize: Tokens.metaSize
            font.weight: Font.DemiBold
        }
    }

    component Head: ColumnLayout {
        id: head

        readonly property bool undoable: page.storage.undoText !== "" && !page.storage.busy
        readonly property alias undoButton: undoAction
        readonly property alias findButton: findAction

        spacing: 0
        // What it says comes a little later than the animes: they give way, not it.
        onHeightChanged: if (!list.scrolled) list.toStart()

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 2
            spacing: 10

            Label {
                Layout.alignment: Qt.AlignBaseline
                text: page.storage.totalText
                font.family: Tokens.display
                font.pixelSize: Tokens.titleSize
                font.weight: Font.DemiBold
            }
            Label {
                Layout.alignment: Qt.AlignBaseline
                Layout.fillWidth: true
                text: page.storage.episodesText
                color: Tokens.secondary
                elide: Text.ElideRight
            }
            Label {
                Layout.alignment: Qt.AlignBaseline
                text: page.storage.diskText
                color: Tokens.secondary
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.topMargin: 2
            visible: text !== ""
            text: page.storage.awayText
            color: Tokens.secondary
            wrapMode: Text.Wrap
        }

        DiskBar {
            Layout.fillWidth: true
            Layout.topMargin: 12
            visible: !page.storage.diskGone
            known: page.storage.diskText !== ""
            own: page.storage.diskShare
            other: page.storage.diskOtherShare
            Accessible.name: "Disco: " + [
                "AnimeHub " + page.storage.diskOwnText,
                "otros archivos " + page.storage.diskOtherText,
                page.storage.diskText
            ].join(", ")
        }
        Flow {
            Layout.fillWidth: true
            Layout.topMargin: 10
            // Its line is there from the start: the rows under it do not jump when it is read.
            Layout.minimumHeight: 17
            visible: !page.storage.diskGone
            spacing: 20

            Key {
                visible: page.storage.diskOwnText !== ""
                tone: Tokens.accent
                name: "AnimeHub"
                figure: page.storage.diskOwnText
            }
            Key {
                visible: page.storage.diskOtherText !== ""
                tone: Tokens.neutral
                name: "Otros archivos"
                figure: page.storage.diskOtherText
            }
            Label {
                visible: text !== ""
                text: page.storage.elsewhereText
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
            }
        }
        Notice {
            Layout.fillWidth: true
            Layout.topMargin: 12
            visible: page.storage.diskGone
            text: page.storage.goneText
            action: page.storage.anotherDisk ? "Usar este disco" : "Reintentar"
            onActed: page.storage.anotherDisk ? page.storage.useDisk() : page.look()
        }

        SettingRow {
            Layout.topMargin: 14
            visible: page.storage.count > 0
            label: "Episodios vistos"
            value: page.storage.recoverableText
            detail: page.storage.recoverableCount === 0 && page.storage.keptText === ""
                    ? "No hay ninguno en disco"
                    : [
                        page.storage.recoverableCount === 1 ? "1 episodio"
                        : page.storage.recoverableCount > 1 ? Theme.count(page.storage.recoverableCount) + " episodios" : "",
                        page.storage.keptText
                    ].filter(part => part !== "").join(". ")
            sentence: true

            Button {
                // With some chosen, the page's action is theirs, in the bar at its foot.
                highlighted: !page.choosing
                margin: 22
                text: "Mover a la Papelera…"
                enabled: page.storage.recoverableCount > 0 && !page.storage.busy && !page.storage.diskGone
                Accessible.name: "Mover a la Papelera todos los episodios vistos"
                onClicked: page.storage.cleanAll()
            }
        }

        SettingRow {
            visible: head.undoable
            label: page.storage.undoText

            Button {
                id: undoAction
                text: "Deshacer"
                onClicked: page.storage.undo()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 20
            Layout.bottomMargin: 6
            visible: page.storage.count > 0
            spacing: 12

            CheckBox {
                id: all
                readonly property bool every: page.storage.selectedCount === page.storage.selectableCount

                Layout.leftMargin: 8
                visible: page.storage.selectableCount > 0
                enabled: !page.storage.busy
                onEveryChanged: checked = every
                Component.onCompleted: checked = every
                onToggled: {
                    page.storage.selectAll(checked)
                    checked = every
                }
                Accessible.name: "Seleccionar todos los animes con episodios vistos"
                ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: every ? "Quitar la selección" : "Seleccionar todos"
            }
            Label {
                text: page.storage.count === 1 ? "1 anime" : Theme.count(page.storage.count) + " animes"
                font.family: Tokens.display
                font.pixelSize: Tokens.subSize
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
            }
            Item { Layout.fillWidth: true }
            Label {
                visible: !page.narrow
                text: "Ordenar por"
                color: Tokens.secondary
                Accessible.ignored: true
            }
            SettingChoice {
                room: 210
                Layout.fillWidth: false
                model: ["Tamaño", "Espacio de los vistos", "Título", "Más tiempo sin ver"]
                syncedIndex: page.storage.sort
                onActivated: index => {
                    page.storage.sort = index
                    list.currentIndex = 0
                    list.toStart()
                    list.scrolled = false
                }
                Accessible.name: "Ordenar por"
            }
        }

        EmptyState {
            id: nothing
            Layout.fillWidth: true
            Layout.topMargin: 72
            Layout.bottomMargin: 40
            visible: page.storage.loaded && page.storage.count === 0
            glyph: Theme.icon.download
            title: "No hay episodios en disco"
            // They were, and their disk may be the reason.
            readonly property bool away: page.storage.awayText !== ""
            readonly property bool lost: (away || page.app.backup.missingEpisodes > 0) && !page.storage.diskGone
            detail: lost ? (away ? "" : page.app.backup.missingText + ". ") + "Comprueba que su disco está conectado."
                    : page.storage.diskGone ? "" : "Los que descargues aparecerán aquí, por anime y con lo que ocupan."
            action: lost ? "Reintentar" : ""
            primary: false
            onActed: page.look()

            Button {
                id: findAction
                anchors.horizontalCenter: parent.horizontalCenter
                visible: nothing.lost
                flat: true
                text: "Buscar tus episodios en este equipo…"
                enabled: page.app.backup.activity === BackupView.None
                onClicked: folderDialog.open()
            }
        }
    }

    ListView {
        id: list
        objectName: "storageList"

        // What the bar over its foot covers.
        readonly property real pinnedBottom: foot.wanted ? foot.height + 20 : 0
        // By the person, from its start.
        property bool scrolled: false
        readonly property bool atHead: contentY <= originY
        onAtHeadChanged: if (atHead && outcome.acting && outcome.ofCleanup) outcome.hide()

        // With its margin, which positionViewAtBeginning() leaves out.
        function toStart() {
            wheelScroll.cancelAnimation()
            positionViewAtBeginning()
            contentY = originY - topMargin
        }
        // In sight, clear of the bar over the foot.
        function show(row) {
            wheelScroll.cancelAnimation()
            positionViewAtIndex(row, ListView.Contain)
            const item = itemAtIndex(row)
            const under = item ? item.y + item.height - (contentY + height - pinnedBottom) : 0
            if (under > 0)
                contentY += under
            scrolled = !atYBeginning
        }

        anchors.fill: parent
        clip: true
        model: page.storage
        reuseItems: true
        leftMargin: page.margin
        rightMargin: page.margin
        onLeftMarginChanged: contentX = -leftMargin
        topMargin: 4
        bottomMargin: 24 + pinnedBottom
        boundsBehavior: Flickable.StopAtBounds
        highlightFollowsCurrentItem: false
        onMovementEnded: scrolled = !atYBeginning
        ScrollBar.vertical: ScrollBar {
            policy: ScrollBar.AlwaysOn
            onPressedChanged: if (!pressed) list.scrolled = !list.atYBeginning
        }
        WheelScroll {
            id: wheelScroll
            onWheeled: list.scrolled = animating || !list.atYBeginning
            onAnimatingChanged: if (!animating) list.scrolled = !list.atYBeginning
        }
        Accessible.role: Accessible.List
        Accessible.name: "Animes por lo que ocupan"

        header: Head { width: list.width - 2 * page.margin }

        delegate: ItemDelegate {
            id: row

            required property int index
            required property string slug
            required property string title
            required property url posterUrl
            required property string sizeText
            required property real share
            required property string episodesText
            required property string recoverableText
            required property int recoverableCount
            required property real recoverableShare
            required property bool selected
            // With nothing watched to move there is nothing to choose it for.
            readonly property bool selectable: recoverableCount > 0

            function go(step) {
                const to = Math.max(0, Math.min(list.count - 1, index + step))
                list.currentIndex = to
                list.show(to)
                list.currentItem?.forceActiveFocus(InputModality.reason)
            }

            width: ListView.view.width - 2 * page.margin
            height: 64
            leftPadding: 8
            rightPadding: 4
            // One of them is the keyboard's stop; the one that has it, until it leaves.
            activeFocusOnTab: ListView.isCurrentItem || activeFocus
            enabled: !page.storage.busy
            Accessible.role: selectable ? Accessible.CheckBox : Accessible.ListItem
            Accessible.checkable: selectable
            Accessible.checked: selected
            Accessible.name: [title, sizeText, episodesText,
                              recoverableText !== "" ? recoverableText + " vistos" : ""]
                             .filter(part => part !== "").join(", ")
            Accessible.onToggleAction: click()
            onClicked: {
                list.currentIndex = index
                page.storage.select(slug, !selected)
                list.show(index)
            }
            Keys.onUpPressed: go(-1)
            Keys.onDownPressed: go(1)
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Delete && selectable) {
                    event.accepted = true
                    page.storage.clean([slug])
                } else if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                    event.accepted = true
                    go(event.key === Qt.Key_Home ? -list.count : list.count)
                } else if (event.key === Qt.Key_PageUp || event.key === Qt.Key_PageDown) {
                    event.accepted = true
                    go((event.key === Qt.Key_PageUp ? -1 : 1) * Math.max(1, Math.floor(list.height / height) - 1))
                }
            }

            contentItem: Item {
                // As the row says it: the row is what is pressed.
                Rectangle {
                    id: box
                    visible: row.selectable
                    anchors.verticalCenter: parent.verticalCenter
                    // Its column is there while any of them has one.
                    width: page.storage.selectableCount > 0 ? 20 : 0
                    height: 20
                    radius: 6
                    color: row.selected ? (row.hovered ? Tokens.accentFillHover : Tokens.accentFill)
                                        : Tokens.layer(row.hovered ? 0.06 : 0)
                    border.width: row.selected ? Tokens.outline : 2
                    border.color: Tokens.edge(row.hovered ? 0.70 : 0.42)

                    Glyph {
                        anchors.centerIn: parent
                        visible: row.selected
                        glyph: Theme.icon.check
                        size: 12
                        color: Tokens.accentInk
                    }
                }
                Picture {
                    id: poster
                    anchors.left: box.right
                    anchors.leftMargin: box.width > 0 ? 14 : 0
                    anchors.verticalCenter: parent.verticalCenter
                    width: 34
                    height: 48
                    source: row.posterUrl
                }
                Column {
                    anchors.left: poster.right
                    anchors.leftMargin: 14
                    anchors.right: figures.left
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2

                    Label {
                        width: parent.width
                        text: row.title
                        elide: Text.ElideRight
                        ToolTip.visible: row.hovered && truncated
                        ToolTip.delay: Tokens.tooltipDelay
                        ToolTip.timeout: Tokens.tooltipTimeout
                        ToolTip.text: text
                    }
                    Label {
                        width: parent.width
                        text: row.episodesText
                        color: Tokens.muted
                        font.pixelSize: Tokens.metaSize
                        elide: Text.ElideRight
                    }
                }
                // Of the largest one: the whole, and what of it is watched and can go.
                Item {
                    id: figures
                    anchors.right: action.left
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    width: page.narrow ? 160 : 190
                    height: 40

                    Label {
                        anchors.right: parent.right
                        text: row.sizeText
                        font.weight: Font.DemiBold
                    }
                    Label {
                        anchors.left: parent.left
                        anchors.baseline: parent.top
                        anchors.baselineOffset: 15
                        visible: text !== ""
                        text: row.recoverableText !== "" ? row.recoverableText + " vistos" : ""
                        color: Tokens.accentText
                        font.pixelSize: Tokens.metaSize
                    }
                    Rectangle {
                        y: 28
                        width: parent.width
                        height: 5
                        radius: 2.5
                        color: Tokens.layer(0.07)
                        border.width: Tokens.outline
                        border.color: Tokens.contrastInk

                        Rectangle {
                            width: Math.max(height, parent.width * row.share)
                            height: parent.height
                            radius: 2.5
                            color: Tokens.contrast ? Tokens.contrastFaint : Tokens.layer(0.30)
                        }
                        Rectangle {
                            visible: row.selectable
                            width: Math.max(height, parent.width * row.recoverableShare)
                            height: parent.height
                            radius: 2.5
                            color: Tokens.accent
                        }
                    }
                }
                ToolButton {
                    id: action
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    focusPolicy: Qt.NoFocus
                    display: AbstractButton.IconOnly
                    icon.source: Theme.source(Theme.icon.trash)
                    icon.width: 16
                    icon.height: 16
                    enabled: row.selectable && !page.storage.busy && !page.storage.diskGone
                    opacity: enabled ? 1 : 0
                    text: row.recoverableCount === 1 ? "Mover a la Papelera el episodio visto…"
                          : "Mover a la Papelera los " + Theme.count(row.recoverableCount) + " episodios vistos…"
                    onClicked: page.storage.clean([row.slug])
                }
            }
        }
    }

    // What is chosen, or how the moving goes, floating over the foot of the list.
    Item {
        id: foot

        readonly property bool wanted: page.choosing || page.storage.busy
        readonly property Bar line: page.storage.busy ? moving : choice

        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16
        width: line.implicitWidth
        height: line.implicitHeight
        enabled: wanted
        visible: opacity > 0
        opacity: wanted ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
        Accessible.role: Accessible.ToolBar
        Accessible.name: page.storage.busy ? page.storage.activityText : chosen.text

        RectangularShadow {
            anchors.fill: parent
            visible: !Tokens.contrast
            radius: Tokens.controlRadius
            blur: 28
            offset: Qt.vector2d(0, 10)
            color: Tokens.shadow
            opacity: Tokens.dark ? 0.55 : 0.22
        }
        // A bar lets a little of what is behind it through, and here rows go by.
        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Tokens.controlRadius - 1
            color: Tokens.overlay
        }
        // The rows under it are not pressed through it.
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            onWheel: wheel => wheel.accepted = false
        }

        Bar {
            id: choice
            wanted: !page.storage.busy
            available: page.width - 2 * page.margin

            ToolButton {
                id: clearing
                display: AbstractButton.IconOnly
                icon.source: Theme.source(Theme.icon.cancel)
                icon.width: 14
                icon.height: 14
                text: "Quitar la selección (Esc)"
                onClicked: {
                    page.storage.selectAll(false)
                    list.currentItem?.forceActiveFocus(InputModality.reason)
                }
            }
            Label {
                id: chosen
                height: parent.height
                readonly property string amount: page.storage.selectedCount === 1 ? "1 seleccionado"
                                                 : Theme.count(page.storage.selectedCount) + " seleccionados"
                readonly property string whole: amount + " · " + page.storage.selectedText + " vistos"
                readonly property real room: choice.available - clearing.fullWidth - moveChosen.fullWidth
                // Without the room, only how many: how much is in their rows and in what is asked next.
                readonly property bool brief: Math.ceil(measure.advanceWidth(whole)) + leftPadding + rightPadding > room
                // A bar a little narrower than the list would look like a mistake: it takes it whole.
                readonly property real fullWidth: room > implicitWidth && room - implicitWidth < 24 ? room : implicitWidth
                width: fullWidth - choice.lacking
                leftPadding: 16
                rightPadding: 16
                verticalAlignment: Text.AlignVCenter
                text: brief ? amount : whole
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
                elide: Text.ElideRight

                FontMetrics { id: measure; font: chosen.font }
            }
            Button {
                id: moveChosen
                highlighted: true
                text: "Mover seleccionados a la Papelera…"
                enabled: page.storage.selectedRecoverable > 0 && !page.storage.diskGone
                Accessible.description: "Los episodios vistos de los animes seleccionados"
                onClicked: page.storage.cleanSelected()
            }
        }
        Bar {
            id: moving
            wanted: page.storage.busy
            available: page.width - 2 * page.margin

            Bar {
                Item {
                    height: parent.height
                    readonly property real fullWidth: 420
                    width: fullWidth - moving.lacking

                    Label {
                        anchors.left: parent.left
                        anchors.right: figure.left
                        anchors.leftMargin: 18
                        anchors.rightMargin: 12
                        y: 8
                        text: page.storage.activityText
                        elide: Text.ElideRight
                    }
                    Label {
                        id: figure
                        anchors.right: parent.right
                        anchors.rightMargin: 18
                        y: 8
                        text: page.storage.busyText
                        color: Tokens.secondary
                    }
                    ProgressBar {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 18
                        anchors.rightMargin: 18
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 8
                        value: page.storage.progress
                        Accessible.name: page.storage.activityText
                    }
                }
            }
            Button {
                text: "Cancelar"
                onClicked: page.storage.stop()
            }
        }
    }

    CleanupDialog {
        id: question
        storage: page.storage
    }

    // The files are in another folder, or on another disk: as in Biblioteca.
    EpisodeSearchDialog {
        id: searchDialog
        backup: page.app.backup
        downloads: page.app.settings.downloadDirectory
        onFolderAsked: folderDialog.open()
        onClosed: Qt.callLater(page.keepKeyboard)
    }
    FolderDialog {
        id: folderDialog
        title: "Buscar episodios en"
        onAccepted: searchDialog.search(selectedFolder)
    }
    Connections {
        target: page.app.backup
        property bool linked: false
        function onLinked() {
            linked = true
            searchDialog.close()
        }
        // What was linked is known a moment later; and that it cannot be undone any more.
        function onMissingChanged() {
            if (page.app.backup.linkedText === "") {
                if (outcome.ofLink)
                    outcome.hide()
                return
            }
            if (!linked)
                return
            linked = false
            if (!page.shown)
                return
            outcome.ofCleanup = false
            outcome.show(page.app.backup.linkedText, false, "Deshacer", () => page.app.backup.undoLink())
            outcome.ofLink = true
        }
    }

    Toast {
        id: outcome
        // The page's start offers to undo a cleanup too, and nothing else.
        property bool ofCleanup: false
        property bool ofLink: false
        onActionChanged: ofLink = false // of what it says now
        bottomInset: 28
    }
}
