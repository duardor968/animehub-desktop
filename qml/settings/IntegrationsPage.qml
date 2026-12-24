pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Integraciones: the services AnimeHub tells what is watched, each one off until the
// person turns it on. One that this copy was built without does not exist here.
SettingsPage {
    id: page
    objectName: "integrationsPage"

    readonly property DiscordView discord: app.discord
    readonly property AniListView anilist: app.anilist
    readonly property int step: anilist.state
    readonly property bool connected: anilist.account !== ""
    readonly property bool signingIn: step === AniListView.SigningIn
    readonly property bool expired: step === AniListView.Expired
    readonly property bool running: connected && !signingIn && !expired && step !== AniListView.Off
    // How long the browser is given to come back alone before offering to paste its address.
    property int patience: 20000
    property bool lost: false
    // The answer to «Comprobar» opens what it found.
    property bool asked: false
    property string brought

    onSigningInChanged: lost = false
    onRunningChanged: if (!running) asked = false

    Timer {
        interval: page.patience
        running: page.signingIn && !page.lost
        onTriggered: page.lost = true
    }

    Connections {
        target: page.anilist
        function onIncomingChanged() {
            if (!page.asked || page.anilist.checkingIncoming)
                return
            page.asked = false
            // With a text there is nothing new: it could not be read, or all of it is here.
            if (page.shown && page.anilist.incomingText === "" && page.anilist.incoming.length > 0)
                incomingDialog.open()
        }
        function onIncomingDone(message) { page.brought = message }
    }

    component Service: Label {
        Layout.fillWidth: true
        Layout.bottomMargin: 4
        font.family: Tokens.display
        font.pixelSize: Tokens.subSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
    }

    Service {
        visible: page.discord.available
        text: "Discord"
    }
    SettingSwitch {
        visible: page.discord.available
        label: "Mostrar lo que ves en tu perfil"
        detail: on && page.discord.problem !== "" ? page.discord.problem
                : "Título, episodio, tiempo restante, póster y enlace a su página. Los animes para adultos no se muestran."
        detailColor: on && page.discord.problem !== "" ? Tokens.warning : Tokens.muted
        sentence: true
        on: page.discord.enabled
        onSwitched: on => page.discord.enabled = on
    }

    Service {
        visible: page.anilist.available
        Layout.topMargin: page.discord.available ? 28 : 0
        text: "AniList"
    }

    SettingRow {
        id: account

        readonly property bool failed: page.anilist.signInProblem !== ""

        visible: page.anilist.available
        label: page.connected && !page.signingIn ? page.anilist.account : "Cuenta"
        detail: page.signingIn && !failed ? page.anilist.statusText
                : failed ? page.anilist.signInProblem
                : page.expired ? page.anilist.statusText
                : page.connected ? "Cuenta conectada"
                : "Añade a tu lista los episodios que ves, los animes que completas y tus puntuaciones."
        detailColor: failed ? Tokens.danger : page.expired ? Tokens.warning : Tokens.muted
        sentence: true

        BusyIndicator {
            Layout.preferredWidth: 20
            Layout.preferredHeight: 20
            Layout.rightMargin: 4
            visible: page.signingIn
            running: visible
        }
        // One button for the three: what it does changes, and the keyboard stays in it.
        Button {
            id: session
            highlighted: !page.signingIn && (!page.connected || page.expired)
            text: page.signingIn ? "Cancelar" : highlighted ? "Iniciar sesión" : "Cerrar sesión"
            onClicked: {
                if (page.signingIn)
                    page.anilist.cancelSignIn()
                else if (highlighted)
                    page.anilist.signIn()
                else
                    page.leave()
            }
        }
        Button {
            visible: page.expired
            text: "Cerrar sesión"
            onClicked: page.leave()
        }
    }

    SettingRow {
        visible: page.signingIn && page.lost
        label: "¿El navegador no ha vuelto a AnimeHub?"
        detail: "Pega aquí la dirección en la que se quedó."
        below: true

        SettingField {
            id: address
            room: 420
            placeholderText: "animehub://anilist#access_token=…"
            Accessible.name: "Dirección en la que se quedó el navegador"
            onAccepted: if (paste.enabled) paste.click()
        }
        Button {
            id: paste
            text: "Iniciar sesión"
            enabled: address.text.trim() !== ""
            onClicked: {
                page.anilist.finishSignIn(address.text)
                address.clear()
            }
        }
        Item { Layout.fillWidth: true }
        Button {
            flat: true
            visible: page.anilist.signInPage.toString() !== ""
            text: "Abrir otra vez"
            Accessible.name: "Abrir otra vez la página de AniList en el navegador"
            onClicked: page.app.openUrl(page.anilist.signInPage)
        }
    }

    SettingSwitch {
        visible: page.connected && !page.signingIn && !page.expired
        label: "Sincronizar lo que ves"
        detail: "Episodios vistos, animes completados y puntuaciones. No quita ni reduce nada de tu lista."
        sentence: true
        on: page.anilist.enabled
        onSwitched: on => page.anilist.enabled = on
    }

    SettingRow {
        readonly property int refused: page.anilist.refused.length

        visible: page.running
        label: "Estado"
        value: page.step === AniListView.Synced && !page.anilist.attention ? page.anilist.statusText : ""
        detail: value !== "" ? "" : page.anilist.statusText
                + (page.step === AniListView.Synced && refused > 0
                   ? ": " + page.anilist.refused.slice(0, 3).join(", ") + (refused > 3 ? " y " + (refused - 3) + " más" : "") : "")
        detailColor: page.anilist.attention ? Tokens.warning : Tokens.muted
        sentence: true

        BusyIndicator {
            Layout.preferredWidth: 20
            Layout.preferredHeight: 20
            visible: page.step === AniListView.Working
            running: visible
        }
        Button {
            id: review
            visible: page.step === AniListView.Review
            highlighted: true
            text: "Ver los cambios…"
            onClicked: changesDialog.open()
        }
        Button {
            visible: page.step === AniListView.Waiting
                     || page.step === AniListView.Synced && page.anilist.refused.length > 0
            text: "Reintentar"
            onClicked: page.anilist.retry()
        }
    }

    SettingRow {
        visible: page.running
        label: "Animes en AniList"
        detail: page.anilist.doubtfulCount === 0 ? ""
                : page.anilist.doubtfulCount === 1 ? "1 por confirmar" : page.anilist.doubtfulCount + " por confirmar"
        detailColor: Tokens.warning

        Button {
            id: matching
            text: page.anilist.doubtfulCount > 0 ? "Confirmar…" : "Ver…"
            Accessible.name: text.replace("…", "") + ", animes en AniList"
            onClicked: matchesDialog.open()
        }
    }

    SettingRow {
        visible: page.running
        label: "Traer tu progreso de AniList"
        detail: page.anilist.canUndoIncoming ? page.brought : page.anilist.incomingText
        sentence: true

        BusyIndicator {
            Layout.preferredWidth: 20
            Layout.preferredHeight: 20
            visible: page.anilist.checkingIncoming
            running: visible
        }
        Button {
            visible: page.anilist.canUndoIncoming
            text: "Deshacer"
            onClicked: {
                bring.forceActiveFocus(InputModality.reason)
                page.anilist.undoIncoming()
                page.brought = ""
            }
        }
        Button {
            id: bring
            text: "Comprobar"
            enabled: !page.anilist.checkingIncoming
            Accessible.name: "Comprobar si hay progreso que traer de AniList"
            onClicked: {
                page.asked = true
                page.anilist.checkIncoming()
            }
        }
    }

    function leave() {
        const pending = anilist.pendingCount
        if (pending === 0) {
            anilist.signOut()
            return
        }
        question.ask("¿Cerrar la sesión de AniList?",
                     pending === 1 ? "Hay 1 cambio que no ha llegado a AniList y no se enviará."
                                   : "Hay " + pending + " cambios que no han llegado a AniList y no se enviarán.",
                     "Cerrar sesión", "Cancelar", () => anilist.signOut())
    }

    ConfirmDialog {
        id: question
        onClosed: session.forceActiveFocus(InputModality.reason)
    }
    WorksDialog {
        id: changesDialog
        title: rows.length === 1 ? "1 cambio en tu lista de AniList"
                                 : rows.length + " cambios en tu lista de AniList"
        detail: "Después, lo que veas de estos animes se enviará solo."
        acceptText: "Aplicar"
        source: page.anilist.changes.map(change => ({
            poster: change.poster,
            title: change.title,
            detail: [change.anilistTitle !== change.title ? change.anilistTitle : "", change.detail]
                    .filter(part => part !== "").join(" · ")
        }))
        onAccepted: page.anilist.applyChanges()
        onClosed: (review.visible ? review : matching).forceActiveFocus(InputModality.reason)
    }
    WorksDialog {
        id: incomingDialog
        title: "Traer tu progreso de AniList"
        detail: "Se marcarán como vistos en AnimeHub los episodios que ya viste allí."
        acceptText: "Traer"
        source: page.anilist.incoming
        onAccepted: page.anilist.bringIncoming()
        onClosed: bring.forceActiveFocus(InputModality.reason)
    }
    MatchesDialog {
        id: matchesDialog
        anilist: page.anilist
        onOpenPageRequested: target => page.app.openUrl(target)
        onClosed: matching.forceActiveFocus(InputModality.reason)
    }
}
