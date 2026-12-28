pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import AnimeHub
import AnimeHub.Controls

// Ajustes › Dispositivos vinculados: this PC joins the AnimeHub website, which can then send it
// downloads from any browser linked to it. A browser that links with the code shows at once, and
// the spent code goes: the API's live channel says so, and while it is down the page on view reads
// the list again every few seconds.
SettingsPage {
    id: page

    readonly property RemoteView remote: app.remote
    // A browser linked with the code on view, since it was generated.
    property bool justLinked: false

    // The browsers linked to this PC change elsewhere: read again on each visit.
    onShownChanged: if (shown) remote.refresh()

    Timer {
        interval: 3000
        repeat: true
        running: page.shown && page.app.library.windowShown && page.remote.registered
                 && !page.remote.live
        onTriggered: page.remote.watch()
    }

    Connections {
        target: page.remote
        function onLinked() { page.justLinked = true }
    }

    Label {
        Layout.fillWidth: true
        Layout.bottomMargin: 6
        text: "Un navegador vinculado puede enviar descargas a este equipo desde la web de AnimeHub."
        color: Tokens.secondary
        wrapMode: Text.Wrap
    }

    SettingRow {
        id: naming
        visible: !page.remote.registered
        label: "Nombre de este equipo"
        below: width < 540

        Bar {
            id: joining
            available: naming.room

            TextField {
                id: deviceName
                // Under the name, from edge to edge.
                readonly property real fullWidth: naming.below ? naming.room - activate.width : 240
                width: fullWidth - joining.lacking
                text: page.remote.suggestedName
                maximumLength: 80
                Accessible.name: naming.label
                onAccepted: if (activate.enabled) activate.click()
            }
            Button {
                id: activate
                highlighted: true
                text: "Activar vinculación"
                enabled: !page.remote.busy && deviceName.text.trim().length > 0
                onClicked: page.remote.registerDevice(deviceName.text)
            }
        }
    }

    SettingRow {
        visible: page.remote.registered
        label: "Este equipo"
        value: page.remote.deviceName
    }

    SettingRow {
        id: pairing

        readonly property bool coded: page.remote.code.length > 0

        visible: page.remote.registered
        label: page.remote.links.length > 0 ? "Vincular otro navegador" : "Vincular un navegador"
        // The code was used: it goes, and this says why.
        detail: coded ? "Introduce el código en la web de AnimeHub"
                        + (page.remote.expiresText !== "" ? " antes de las " + page.remote.expiresText : "")
                      : page.justLinked ? "Navegador vinculado" : ""
        detailColor: page.justLinked && !coded ? Tokens.success : Tokens.muted
        sentence: true
        below: coded

        Bar {
            Label {
                wanted: pairing.coded
                height: parent.height
                leftPadding: 18
                rightPadding: 10
                verticalAlignment: Text.AlignVCenter
                text: page.remote.code
                font.family: Tokens.display
                font.pixelSize: Tokens.titleSize
                font.weight: Font.DemiBold
                font.letterSpacing: 2
                Accessible.name: "Código de vinculación: " + text
            }
            ToolButton {
                id: copy
                property bool copied: false
                wanted: pairing.coded
                text: copied ? "Copiado" : "Copiar el código"
                display: T.AbstractButton.IconOnly
                icon.source: Theme.source(copied ? Theme.icon.check : Theme.icon.copy)
                icon.width: 16
                icon.height: 16
                icon.color: copied ? Tokens.success : "transparent"
                ToolTip.visible: hovered || copied || (activeFocus && InputModality.keyboard)
                ToolTip.delay: copied ? 0 : Tokens.tooltipDelay
                Accessible.name: text
                onClicked: {
                    page.remote.copyCode()
                    copied = true
                    copiedTimer.restart()
                }
                Timer {
                    id: copiedTimer
                    interval: 1500
                    onTriggered: copy.copied = false
                }
            }
            Button {
                id: generate
                text: pairing.coded ? "Generar otro código" : "Generar código"
                enabled: !page.remote.busy
                onClicked: {
                    page.justLinked = false
                    page.remote.generatePairingCode()
                }
            }
        }
    }

    Label {
        visible: page.remote.registered
        Layout.topMargin: 24
        Layout.bottomMargin: 4
        text: "Navegadores"
        font.family: Tokens.display
        font.pixelSize: Tokens.subSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
    }

    // While the list is read, it is not yet empty.
    BusyIndicator {
        Layout.topMargin: 10
        Layout.preferredWidth: 20
        Layout.preferredHeight: 20
        visible: page.remote.registered && page.remote.busy && page.remote.links.length === 0
        running: visible
    }
    Label {
        Layout.topMargin: 10
        visible: page.remote.registered && !page.remote.busy && page.remote.links.length === 0
        text: "Ninguno"
        color: Tokens.muted
    }

    // By number: reading the list again keeps the rows, and the keyboard in them.
    Repeater {
        model: page.remote.links.length

        SettingRow {
            id: browser
            required property int index
            readonly property var link: page.remote.links[index] ?? { id: "", name: "", since: "" }

            label: link.name
            detail: "Vinculado el " + link.since

            Button {
                text: "Desvincular…"
                destructive: true
                enabled: !page.remote.busy
                Accessible.name: "Desvincular " + browser.link.name
                onClicked: {
                    const id = browser.link.id
                    question.ask("¿Desvincular " + browser.link.name + "?",
                                 "Las solicitudes pendientes de este navegador se cancelarán. "
                                 + "Las ya recibidas seguirán en Descargas.",
                                 "Desvincular", "Cancelar", () => page.remote.revokeLink(id), true)
                }
            }
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: page.remote.error.length > 0
        text: page.remote.error
        color: Tokens.danger
        wrapMode: Text.Wrap
        Accessible.role: Accessible.AlertMessage
    }

    ConfirmDialog {
        id: question
        // Its button may have gone with the browser.
        onClosed: generate.forceActiveFocus(InputModality.reason)
    }
}
