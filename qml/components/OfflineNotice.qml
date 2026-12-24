import AnimeHub

// No connection, said the same way on every page: «Sin conexión · Datos de las 10:41».
// `since` is when what is on view was brought («las 10:41», «ayer»), or nothing if there is none.
Notice {
    property string since

    glyph: Theme.icon.offline
    text: since !== "" ? "Sin conexión · Datos de " + since : "Sin conexión"
    action: "Reintentar"
}
