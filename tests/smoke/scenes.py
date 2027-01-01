"""Every page, dialog, menu and state, one capture each. A group is one run of the app; its name
is the beginning of the names of its captures, so two runs can be compared by name."""

import contextlib
import sqlite3
from pathlib import Path

from app import WINDOWS, Failure, rows_of
from anilist import RETURN
from fixture import (JDOWNLOADER, connect_anilist, fill_disk, leave_for_later, link_device, lose_videos,
                     move_videos, other_disk, queue_more_than_fits, slugify, some_files, speeds, versions,
                     write_playlist)  # fmt: skip

GROUPS = []
LONG = "El cartógrafo de las islas que nadie recuerda y la brújula que señala siempre a las mareas"


def group(prefix, once=False, **stand):
    """Marks a walk; `stand` is what Stand.app() needs to prepare its run, and `once` leaves it to
    the last of the sizes."""

    def mark(walk):
        walk.prefix, walk.once, walk.stand = prefix, once, stand
        GROUPS.append(walk)
        return walk

    return mark


PIECES = Path(__file__).resolve().parent.parent / "qml" / "Pieces.qml"
HOME = {"name": "homePane"}
GRID = rows_of("Animes")
ANIME = rows_of("Episodios")
CATALOG = rows_of("Catálogo")
HISTORY = rows_of("Historial")
STATISTICS = {"type": "StatisticsPane"}
YEAR = {"type": "YearPane"}
DOWNLOADS = {"type": "QQuickFlickable", "in": {"name": "downloadsPage"}, "nth": 0}


# Its hours are over for today's clock; one download is forced and goes on.
SCHEDULED = {
    "downloads/scheduleMode": 1,
    "downloads/scheduleStartMinute": 23 * 60,
    "downloads/scheduleEndMinute": 7 * 60,
    "downloads/scheduleDaysMask": 127,
}


class Shots:
    """Saves the captures of one run, and only those asked for; says which look different from
    those of the folder `before`."""

    def __init__(self, folder, only, before):
        self.folder, self.only, self.before = folder, only, before
        self.taken, self.changed, self.last = 0, [], "the start"
        self.prefix = ""

    def __call__(self, app, name, hover=False):
        name = f"{self.prefix}-{name}"
        self.last = name
        if self.only and not name.startswith(tuple(self.only)):
            return
        if not hover:
            app.send("away")
        file = self.folder / f"{name}.png"
        old = self.before and self.before / file.name
        if app.send("shot", file=str(file), before=str(old) if old and old.exists() else None):
            self.changed.append(f"{self.folder.name}/{name}")
        self.taken += 1


def wanted(walk, only):
    return any(one.startswith(walk.prefix) or walk.prefix.startswith(one) for one in only)


def walk(stand, size, scenes, shots):
    shots.prefix = scenes.prefix
    with stand.app(f"{scenes.prefix}-{size.replace('@', '-')}", size, **scenes.stand) as app:
        try:
            scenes(app, shots)
        except Exception:
            with contextlib.suppress(Failure):  # the app itself may be what failed
                app.send("shot", file=str(shots.folder.parent / "failed" / f"{size}-{shots.last}.png"))
            raise
        yield app


@group("library")
def library(app, shot):
    shot(app, "home")
    app.scroll(HOME)
    shot(app, "home-end")
    app.click(like="Descargar 2", role="Button")
    shot(app, "home-download")
    app.key("Esc")
    app.scroll(HOME, 0)
    app.click(like="Hibari Station, Ep.", role="Button", right=True)
    shot(app, "home-menu")
    app.key("Esc")
    app.click(like="Filtrar la biblioteca")
    shot(app, "filter-menu")
    app.choose("Viendo")
    shot(app, "filter-watching")
    app.click(like="Filtrar la biblioteca")
    app.choose("Todos")
    app.click(name="toggleGroupsButton")
    shot(app, "groups-open")
    app.click("Aoi Rensa", role="ListItem", right=True)
    shot(app, "row-menu")
    app.choose("Crear franquicia…")
    shot(app, "create-franchise")
    app.key("Esc")
    app.click("Aoi Rensa", role="ListItem", right=True)
    app.choose("Quitar de la biblioteca…")
    shot(app, "remove")
    app.key("Esc")
    app.click(name="toggleGroupsButton")
    app.click("Amefuri Techō", role="ListItem", right=True)
    shot(app, "group-menu")
    app.key("Esc")
    app.click("Buscar en la biblioteca", role="EditableText")
    app.type("wasu")
    app.click(like="Wasuremono Center", role="ListItem", right=True)
    shot(app, "failed-menu")
    app.key("Esc")
    app.click("Buscar en la biblioteca", role="EditableText")
    app.key("Ctrl+A")
    app.type("yo")
    shot(app, "search")
    app.type("zz")
    shot(app, "search-nothing")


def few_ready(_run, profile):
    """Only three works on disk: one featured and two in «Para ver» (WideTile)."""
    keep = ("o", "hoshikuzu-ferry-segunda-travesia", "inu-to-densha")
    with contextlib.closing(sqlite3.connect(profile / "library.sqlite3")) as db, db:
        db.execute(
            f"DELETE FROM episode_file WHERE slug NOT IN ({', '.join('?' * len(keep))})",
            keep,
        )


@group("home-few", prepare=few_ready)
def home_few(app, shot):
    shot(app, "home")


PLAYLIST = rows_of("Lista de reproducción")
INU = "Inu to Densha"


def every_state(run, profile):
    """One of each: halfway, a film, new, lost, coming, failed, paused, in line and not asked for."""
    write_playlist(profile, [
        (LONG, 20), ("Amefuri Techō: La voz bajo el puente", 1), ("Lemon Soda Detectives", 2), (INU, 4),
        ("Hibari Station", 12), ("Wasuremono Center", 9), ("Usagi Kōjō", 1), ("Kaze no Kōkai", 193),
        ("Nagisa no Orchestra", 6), ("Kinmokusei", 1),
    ])  # fmt: skip
    next((profile / "downloads" / INU).glob("* 04.mp4")).unlink()


@group("playlist", prepare=every_state)
def playlist(app, shot):
    app.until("the lost file is told", lambda: app.js("app.upNext.missingCount") == 3)
    app.hover("Reproducir la lista de reproducción")
    shot(app, "home")
    app.click(like=f"{LONG}, Ep.", role="Button", in_=PLAYLIST, right=True)
    shot(app, "home-menu")
    app.key("Esc")
    app.scroll(HOME, 0)
    app.click(like="Hibari Station, Ep.", role="Button", in_=rows_of("Para ver"), right=True)
    shot(app, "work-menu")
    app.key("Esc")
    app.js("libraryPage.openPlaylist()")
    app.settle()
    shot(app, "page")
    app.hover(like="Lemon Soda", role="ListItem", in_=PLAYLIST)
    shot(app, "hover", hover=True)
    app.click(like="Lemon Soda", role="ListItem", in_=PLAYLIST, right=True)
    shot(app, "menu")
    app.key("Esc", "Down")
    shot(app, "keyboard")
    app.js("take(330); follow(150)", **PLAYLIST)
    app.settle()
    shot(app, "dragging")
    app.js("release(false)", **PLAYLIST)
    app.scroll(PLAYLIST)
    shot(app, "end")
    app.click("Vaciar la lista de reproducción")
    shot(app, "cleared")
    app.anime("Lemon Soda Detectives")
    app.click("Opciones de episodio 3")
    shot(app, "episode-menu")


@group("playlist-one", prepare=lambda run, profile: write_playlist(profile, [("Kinmokusei", 1)]))
def playlist_one(app, shot):
    """One alone, and without its file: nothing plays."""
    app.hover("Reproducir la lista de reproducción")
    app.until("why, beside it or on it", lambda: app.sees(like="Ningún episodio está descargado"))
    shot(app, "home", hover=True)
    app.js("libraryPage.openPlaylist()")
    app.settle()
    shot(app, "page")


@group("playlist-many", prepare=lambda run, profile: write_playlist(
    profile, [("Kaze no Kōkai", number) for number in range(1, 413)]
    + [("Inu to Densha", number) for number in range(1, 13)]))  # fmt: skip
def playlist_many(app, shot):
    app.hover("Reproducir la lista de reproducción")
    shot(app, "home")
    app.js("libraryPage.openPlaylist()")
    app.settle()
    shot(app, "page")
    app.scroll(PLAYLIST)
    shot(app, "end")


@group("grid")
def grid(app, shot):
    app.click("Animes", role="ListItem")
    shot(app, "all")
    app.scroll(GRID)
    shot(app, "end")
    app.scroll(GRID, 0)
    app.click("Ordenar por")
    shot(app, "order")
    app.key("Esc")
    app.click(like="Filtrar la biblioteca")
    app.choose("Archivo")
    shot(app, "archive")
    app.click("Densetsu no Bentō", role="ListItem", right=True)
    shot(app, "archive-menu")
    app.choose("Eliminar…")
    shot(app, "archive-delete")
    app.key("Esc")
    for entry in ("Viendo", "Archivo"):
        app.click(like="Filtrar la biblioteca")
        app.click(like=entry, role="MenuItem")
    shot(app, "archive-from-watching")
    app.click(like="Filtrar la biblioteca")
    app.click(like="Solo en disco", role="MenuItem")
    shot(app, "archive-on-disk")


@group("history")
def history(app, shot):
    app.click("Historial", role="ListItem")
    shot(app, "page")
    app.scroll(HISTORY)
    shot(app, "end")
    app.js("positionViewAtBeginning()", **HISTORY)
    app.settle()
    app.click(like="Hoshikuzu Ferry: Segunda travesía", role="ListItem", in_=HISTORY, right=True)
    shot(app, "menu")
    app.key("Esc", "Down", "Down")
    shot(app, "keyboard")
    app.key("Delete")
    shot(app, "removed")
    app.click("Deshacer")
    app.until("the line is back", lambda: app.js("activeFocus", **HISTORY))
    shot(app, "restored")
    app.click("Borrar historial")
    shot(app, "clear")


@group("statistics")
def statistics(app, shot):
    def shown(name):
        app.wait("!app.stats.loading")
        shot(app, name)

    app.js("libraryPage.openHistory('statistics')")
    shown("week")
    app.click("Anterior")
    shown("last-week")
    app.click("Mes")
    shown("month")
    app.click("Año")
    shown("year")
    app.scroll(STATISTICS)
    shown("year-end")
    app.click("Todo")
    shown("all")
    app.scroll(STATISTICS)
    shown("all-end")


@group("year")
def year(app, shot):
    app.js("libraryPage.openHistory('year')")
    app.wait("!app.yearInReview.loading")
    shot(app, "page")
    app.scroll(YEAR, 0.5)
    shot(app, "middle")
    app.scroll(YEAR)
    shot(app, "end")
    app.scroll(YEAR, 0)
    app.click(name="shareYear")
    app.wait("view.imageReady", name="yearImageDialog")
    shot(app, "image")
    app.click("Claro")
    app.wait("view.imageReady", name="yearImageDialog")
    shot(app, "image-light")
    app.js("app.message('Imagen copiada', false)")
    shot(app, "image-notice")


@group("everywhere")
def everywhere(app, shot):
    app.key("Ctrl+K")
    shot(app, "start")
    app.type("ho")
    app.wait("!search.searching", name="searchPanel")
    shot(app, "results")
    app.key("End")
    shot(app, "results-end")
    app.key("Ctrl+A")
    app.type("descargas")
    app.wait("!search.searching", name="searchPanel")
    shot(app, "actions")
    app.key("Ctrl+A")
    app.type("qwxyz")
    app.wait("!search.searching", name="searchPanel")
    shot(app, "nothing")
    app.run.broken = True
    app.type("z")
    app.wait("!search.searching", name="searchPanel")
    shot(app, "nothing-offline")
    app.run.broken = False
    for name, text in {"filters": "sin", "franchise": "hoshikuzu", "genre": "misterio"}.items():
        app.key("Ctrl+A")
        app.type(text)
        app.wait("!search.searching", name="searchPanel")
        shot(app, name)


@group("list")
def works_list(app, shot):
    app.click("Animes", role="ListItem")
    app.click("Lista")
    shot(app, "all")
    app.scroll(GRID, 0.1)  # its row is made ahead, and placed once it is near
    app.hover(like="Hoshikuzu Ferry,", in_=GRID)  # whole on view, as a press brings it
    app.press_again("Expandir Hoshikuzu Ferry", in_=GRID)
    app.send("away")
    shot(app, "unfolded")
    app.scroll(GRID, 0.5)
    shot(app, "middle")
    app.scroll(GRID)
    shot(app, "end")


@group("select")
def select(app, shot):
    """What can be done with several works at once, as posters and as a list."""
    app.click("Animes", role="ListItem")
    app.click(like="Amefuri Techō", in_=GRID, right=True)
    shot(app, "franchise-menu")
    app.choose("Seleccionar")
    app.click(like="Fuyu no Denwa", in_=GRID)
    shot(app, "posters")
    app.click("Más opciones")
    shot(app, "menu")
    app.key("Esc")
    app.click(like="Hoshikuzu Ferry", in_=GRID)
    app.click("Más opciones")
    shot(app, "watched-menu")
    app.key("Esc")
    app.click("Lista")
    shot(app, "list")


@group("select-corner")
def select_corner(app, shot):
    """The corner that chooses, under the pointer, chosen and with others chosen: posters and list."""
    app.click("Animes", role="ListItem")
    app.hover("Seleccionar Fuyu no Denwa", in_=GRID)
    shot(app, "poster", hover=True)
    app.press("Seleccionar Fuyu no Denwa", in_=GRID)
    shot(app, "poster-chosen", hover=True)
    app.click("Lista")
    app.hover("Seleccionar Garasu no Mori", in_=GRID)
    shot(app, "list", hover=True)
    # A franchise whole, by its corner alone, and partially chosen from Lista.
    app.key("Esc")
    app.click("Portadas")
    app.hover("Hoshikuzu Ferry", in_=GRID)
    app.press("Seleccionar Hoshikuzu Ferry", in_=GRID)
    whole = app.js("app.library.allWorks().filter(slug => slug.startsWith('hoshikuzu-ferry'))")
    app.send("away")
    app.wait("!fan.open", like="Hoshikuzu Ferry,", type="PosterCard")
    shot(app, "franchise-whole")
    app.js(f"pick({whole[:-1]})", type="LibraryGrid")
    shot(app, "franchise-less")
    app.js(f"pick({whole})", type="LibraryGrid")


@group("franchise-posters")
def franchise_posters(app, shot):
    """The works behind the poster of a franchise, open and with one pointed at."""
    app.long_franchise("A media tarde")
    app.click("Animes", role="ListItem")
    app.hover("A media tarde", in_=GRID)
    app.wait("open", type="FranchiseStack", nth=0)
    shot(app, "open", hover=True)
    x, y, width, _ = app.find(like="A media tarde", type="PosterCard", in_=GRID)[0]["box"]
    edge, strip = app.js("[fan.edge, fan.strip]", like="A media tarde", type="PosterCard")
    app.step(at=[x + edge + strip * 1.5, y + width])
    shot(app, "pointed", hover=True)
    app.send("away")
    app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = 0", **GRID)
    app.key("Right", "Left", "Ctrl+Right")
    shot(app, "keyboard")
    app.key("Esc")


@group("franchise")
def franchise(app, shot):
    app.click("Hoshikuzu Ferry", role="ListItem")
    shot(app, "page")
    app.click("Más opciones")
    shot(app, "menu")
    app.choose("Añadir anime…")
    shot(app, "add")
    app.key("Esc")
    app.click("Hoshikuzu Ferry", role="Button", right=True)
    shot(app, "work-menu")
    app.key("Esc")
    app.scroll(rows_of("Biblioteca"), 0.4)
    app.click("Minatogawa Rowing", role="ListItem")
    shot(app, "three")
    app.long_franchise("A media tarde")
    app.scroll(rows_of("Biblioteca"), 0)
    app.click("A media tarde", role="ListItem")
    app.scroll(rows_of("Animes de la franquicia"), 0.5)
    shot(app, "scrolled")
    app.scroll(rows_of("Animes de la franquicia"), 0)
    app.click(in_=rows_of("Animes de la franquicia"), type="PosterCard", nth=0, right=True)
    app.choose("Quitar de la franquicia")
    shot(app, "left")


@group("anime")
def anime(app, shot):
    app.anime(LONG)
    shot(app, "airing")
    app.scroll(ANIME)
    shot(app, "airing-end")
    app.scroll(ANIME, 0)
    app.click("Más opciones")
    shot(app, "menu")
    app.choose("Quitar de la biblioteca…")
    shot(app, "remove")
    app.key("Esc")
    app.anime("Usagi Kōjō")
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    shot(app, "remove-with-downloads")
    app.key("Esc")
    app.anime("Hoshikuzu Ferry: Segunda travesía")
    shot(app, "half-seen")
    app.click("Opciones de episodio 5")
    shot(app, "episode-menu")
    app.choose("Indicar dónde te quedaste…")
    shot(app, "position")
    app.key("Esc")
    app.click("Opciones de episodio 5")
    app.choose("Marcar como visto")
    app.click("Mostrar los 5 vistos")
    shot(app, "watched")
    for label, name in {"Añadir una nota": "note", "Historial": "history"}.items():
        app.js("forceActiveFocus(Qt.TabFocusReason)", label=label, type="Button")
        app.key("Return")
        shot(app, name)
        app.key("Esc")
    app.anime("Hoshikuzu Ferry")
    shot(app, "next-season")
    app.anime("Shiroi Kiro")
    shot(app, "finished")
    app.anime("Inu to Densha")
    app.js("page.view.markAllWatched()", **ANIME)
    app.js("hide()", type="Toast")
    shot(app, "finished-on-disk")


@group("anime-kinds")
def kinds(app, shot):
    for name, title in {
        "watched-sequel": "Hoshikuzu Ferry",
        "film": "Hoshikuzu Ferry: El último muelle",
        "film-started": "Amefuri Techō: La voz bajo el puente",
        "not-started": "Origami Senki",
        "up-to-date": "Mikazuki Bakery",
        "finale": "Sora no Kagi",
        "paused-by-studio": "Fuyu no Denwa",
        "upcoming": "Akatsuki Signal",
        "no-art": "Sakana no Uta",
        "art-missing": "Machi no Akari",
        "archived": "Akai Botan",
        "downloading": "Hibari Station",
        "download-failed": "Wasuremono Center",
        "download-paused": "Usagi Kōjō",
        "download-waiting": "Jikan Yohaku",
        "on-disk": "Inu to Densha",
        "files-gone": "Suna no Tokei",
        "one-letter": "Ō",
    }.items():
        app.anime(title)
        shot(app, name)


@group("anime-more")
def more(app, shot):
    """What the page says and offers where it is not the usual."""
    app.anime("Ishi no Hana")
    shot(app, "sensitive")
    app.scroll(ANIME)
    shot(app, "sensitive-end")
    app.anime("Yoru no Zakkaya")
    shot(app, "again-on-disk")
    app.anime("Neko no Hikōki")
    shot(app, "film-again")
    app.anime("Minatogawa Rowing")
    shot(app, "again-without-file")
    app.anime("Origami Senki")
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar", role="Button")
    shot(app, "archived")
    app.click("Más opciones")
    shot(app, "archived-menu")


@group("anime-bar")
def bar(app, shot):
    """What stays under the tabs once the header is out of sight."""
    for name, title in {
        "download": "Aoi Rensa",
        "watch": "Lemon Soda Detectives",
        "long-name": LONG,
        "transfer": "Kaze no Kōkai",
        "outside": "Ishi no Hana",
        "film": "Neko no Hikōki",
    }.items():
        app.anime(title)
        app.scroll(ANIME, 0.6)
        shot(app, name)
    app.anime("Aoi Rensa")
    app.scroll(ANIME, 0.6)
    app.click("Más opciones", in_={"type": "PinnedBar"})
    shot(app, "menu")


@group("anime-corner")
def corner(app, shot):
    """The corner that chooses an episode, by the pointer and by the keyboard."""
    app.anime("Origami Senki")
    app.click("Seleccionar episodio 1")
    shot(app, "pointer", hover=True)
    app.click("Seleccionar episodio 4")
    shot(app, "two")
    app.key("Up", "Right", "Space")
    shot(app, "keyboard")
    app.key("Space")
    shot(app, "let-go")


@group("anime-long")
def long(app, shot):
    app.anime("Kaze no Kōkai")
    shot(app, "page")
    app.scroll(ANIME)
    shot(app, "end")


@group("anime-downloads")
def anime_downloads(app, shot):
    app.anime("Origami Senki")
    app.click("Más opciones")
    shot(app, "menu")
    app.choose("Descargar un rango…")
    shot(app, "range")
    app.key("Esc")
    app.click("Más opciones")
    app.choose("Elegir episodios…")
    shot(app, "choosing")
    app.scroll(ANIME, 0.3)
    for number in (8, 9):
        app.click(like=f"Episodio {number},")
    shot(app, "chosen")
    app.click(id="SelectionBar.more")
    shot(app, "chosen-menu")
    app.key("Esc")
    app.key("Esc")
    app.anime("Tatami to Uchūsen")
    app.click(id="AnimeActions.bell")
    shot(app, "news")
    app.choose("Avisar y descargar")
    shot(app, "automatic")
    app.key("Esc")
    app.click(id="AnimeActions.bell")
    app.choose("Avisos y descargas…")
    shot(app, "settings")
    app.key("Esc")
    app.anime("Aoi Rensa")
    app.click("Más opciones")
    app.choose("Descargar vistos (25)")
    shot(app, "confirm")
    app.key("Esc")
    app.anime("Kaze no Kōkai")
    app.click("Más opciones")
    app.choose("Cancelar descargas")
    shot(app, "cancel")


@group("catalog")
def catalog(app, shot):
    app.page("Catálogo")
    shot(app, "home")
    app.scroll(CATALOG)
    shot(app, "end")
    app.scroll(CATALOG, 0)
    for box, name in {"Estado": "status", "Género": "genre", "Orden": "order"}.items():
        app.click(box, role="ComboBox")
        shot(app, name)
        app.key("Esc")
    app.click(like="Formato: ")
    shot(app, "format")
    app.click("Película", role="CheckBox")
    app.click("OVA", role="CheckBox")
    app.key("Esc")
    app.click(like="Año: ")
    shot(app, "years")
    app.click("Desde", role="ComboBox")
    shot(app, "year")
    app.click("2023", role="ListItem")
    app.key("Esc")
    app.until("films and OVAs since 2023", lambda: not app.sees("Buscando…"))
    shot(app, "filtered")
    app.click("Quitar filtros", role="Button")
    app.until("the whole catalogue", lambda: app.sees("Episodios recientes"))
    app.click("Buscar en el catálogo", role="EditableText")
    app.type("yuki")
    app.until("the results of yuki", lambda: not app.sees("Buscando…"))
    shot(app, "search")
    app.type("zz")
    app.until("no results", lambda: app.sees(like="Ningún anime coincide"))
    shot(app, "search-nothing")
    app.click("Estado", role="ComboBox")
    app.click("Finalizado", role="ListItem")
    app.until("no results", lambda: app.sees(like="y los filtros"))
    shot(app, "filtered-nothing")
    app.click("Quitar filtros", role="Button")
    app.until("no results", lambda: app.sees(like="Ningún anime coincide con «yukizz»"))
    app.click("Limpiar búsqueda", role="Button", nth=1)
    app.until("the whole catalogue", lambda: app.sees("Episodios recientes"))
    app.click("Asagao no Rakugo", role="Button", nth=0, right=True)
    shot(app, "work-menu")
    app.key("Esc")
    app.click("Buscar en el catálogo", role="EditableText")
    app.type("mizu")
    app.until("the results of mizu", lambda: app.sees("Mizu no Kioku", role="Button"))
    app.click("Mizu no Kioku", role="Button")
    shot(app, "anime")
    app.click("Más opciones")
    shot(app, "anime-menu")


def _catalog_return_download(_run, profile):
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute(
            "INSERT INTO download (slug, number, anime_title, state, target_path, bytes_done, bytes_total,"
            " queue_order, created_at, updated_at) VALUES (?, 1, ?, 'queued', ?, 0, 320000000, 0, 1, 1)",
            [
                slugify("Mizu no Kioku"),
                "Mizu no Kioku",
                (profile / "downloads" / "Mizu no Kioku" / "01.mp4").as_posix(),
            ],
        )
    db.close()


@group("catalog-return", prepare=_catalog_return_download)
def catalog_return(app, shot):
    """Cross-tab catalog anime shows the dual back bar and re-entering Catálogo returns to the grid."""
    app.page("Descargas")
    app.click(
        like="Mizu no Kioku,",
        role="Button",
        in_={"label": "A continuación", "role": "List"},
        right=True,
    )
    app.choose("Ver ficha")
    app.until(
        "cross-tab catalog anime loaded",
        lambda: app.sees("Mizu no Kioku", name="pageTitle") and app.js("!app.catalogAnime.loading"),
    )
    shot(app, "cross-tab-bar")
    app.page("Descargas")
    app.page("Catálogo")
    app.until("catalog grid restored on re-entry", lambda: app.js("catalogPage.depth === 1 && !app.catalog.loading"))
    shot(app, "grid-reentry")
    app.anime(LONG)
    app.anime("Mizu no Kioku")
    app.until(
        "long-origin dual bar loaded",
        lambda: app.sees("Mizu no Kioku", name="pageTitle")
        and app.js("!app.catalogAnime.loading && !app.catalogAnime.refreshing"),
    )
    shot(app, "long-origin")


@group("schedule")
def schedule(app, shot):
    app.page("Horario")
    shot(app, "today")
    app.click(like="Viernes", role="PageTab")  # «Vie» in a narrow window
    shot(app, "friday")
    app.click("Toda la semana")
    shot(app, "week")
    app.click("Solo los que sigo")
    shot(app, "week-following")


@group("downloads")
def downloads(app, shot):
    app.page("Descargas")
    app.send("speed", readings=speeds())
    shot(app, "page")
    for part, name in ((0.4, "middle"), (0.7, "low"), (1, "end")):
        app.scroll(DOWNLOADS, part)
        shot(app, name)
    app.scroll(DOWNLOADS, 0)
    app.click("Más opciones de Descargas")
    shot(app, "page-menu")
    app.key("Esc")
    app.click(name="scheduleTriggerButton")
    shot(app, "schedule")
    app.key("Esc")
    app.click(name="nativeLimitButton")
    shot(app, "limit")
    app.key("Esc")
    app.click(name="heroEpisodesToggle")
    shot(app, "first-unfolded")
    app.js("toggle('kaze-no-kokai')", name="downloadsPage")
    app.settle()
    shot(app, "episodes")
    app.click(like="Episodio 193,", role="ListItem", right=True)
    shot(app, "episode-menu")
    app.key("Esc")
    app.click(like="Tatami to Uchūsen,", role="Button", right=True)
    shot(app, "pointer-menu")
    app.key("Esc")
    app.js("app.settings.downloadEpisodesStyle = 'compact'")
    app.settle()
    shot(app, "compact-episodes")
    app.js("toggle('kaze-no-kokai')", name="downloadsPage")
    app.click(name="heroEpisodesToggle")
    shot(app, "compact")
    for part, name in ((0.5, "compact-middle"), (1, "compact-end")):
        app.scroll(DOWNLOADS, part)
        shot(app, name)


# In line, over the row that would say the same of the library.
def row_of(title, section="A continuación"):
    return {"like": f"{title},", "role": "Button", "in_": {"label": section, "role": "List"}}


@group("downloads-select")
def downloads_select(app, shot):
    """What can be done with several series at once: in line, for later and finished."""
    app.page("Descargas")
    app.js(f"contentY = {app.js('topOf(parts[0])', name='downloadsPage')} - 120", **DOWNLOADS)
    app.settle()
    shot(app, "none")
    for title in ("Tatami to Uchūsen", "Usagi Kōjō"):
        app.click(**row_of(title), held="Ctrl")
    shot(app, "line")
    app.click("Más opciones", in_={"type": "ChosenSeries"})
    shot(app, "line-menu")
    app.key("Esc")
    app.hover("Seleccionar Origami Senki")
    shot(app, "corner", hover=True)
    arrow = {"id": "SeriesRow.unfold", "in_": {"type": "SeriesRow", "in": {"label": "A continuación", "role": "List"}, "nth": 1}}
    app.click(**arrow)
    shot(app, "unfolded")
    app.click(**arrow)
    app.key("Ctrl+A")
    app.js("contentY = 0", **DOWNLOADS)
    app.click("Seleccionar Hibari Station")
    shot(app, "lead")
    app.scroll(DOWNLOADS)
    app.key("Delete")
    shot(app, "cancel")
    app.key("Esc", "Esc")
    app.click(**row_of("Inu to Densha", "Completadas"), held="Ctrl")
    app.click(**row_of("Kuroshio Delivery", "Completadas"))
    shot(app, "finished")
    app.key("Delete")
    shot(app, "remove")
    app.key("Esc", "Esc")
    app.js("app.settings.downloadEpisodesStyle = 'compact'")
    app.settle()
    app.js(f"contentY = {app.js('topOf(parts[0])', name='downloadsPage')} - 120", **DOWNLOADS)
    for title in ("Tatami to Uchūsen", "Usagi Kōjō"):
        app.click(**row_of(title), held="Ctrl")
    shot(app, "compact")


@group("downloads-select-later", prepare=leave_for_later)
def downloads_select_later(app, shot):
    """The series chosen of what was left for later."""
    app.page("Descargas")
    app.js(f"contentY = {app.js('topOf(parts[2])', name='downloadsPage')} - 120", **DOWNLOADS)
    app.settle()
    app.click(**row_of("Nagisa no Orchestra", "Más tarde"), held="Ctrl")
    shot(app, "one")
    app.key("Ctrl+A")
    shot(app, "all")


@group("downloads-paused", settings={"downloads/queueRunning": "false"})
def downloads_paused(app, shot):
    shot(app, "bar")
    app.page("Descargas")
    shot(app, "page")
    app.scroll(DOWNLOADS, 0.35)
    shot(app, "middle")


@group("downloads-scheduled", settings=SCHEDULED)
def downloads_scheduled(app, shot):
    app.page("Descargas")
    shot(app, "page")
    app.click(name="scheduleTriggerButton")
    shot(app, "window")
    app.click(like="Inicio, minutos", role="EditableText")
    app.type("37")
    shot(app, "minute")
    app.key("Space")
    shot(app, "minutes")
    app.key("Esc", "Esc")
    app.click(name="scheduleTriggerButton")
    app.click("Empezar a las")
    app.click("Empezar: +1 h")
    shot(app, "once")
    app.key("Esc")
    shot(app, "once-chosen")


def queue(*changes):
    """For `prepare`: the queue as the profile has it, changed."""

    def prepare(run, profile):
        with contextlib.closing(sqlite3.connect(profile / "library.sqlite3")) as db, db:
            for change in changes:
                db.execute(change)

    return prepare


WITHOUT_FIRST = "DELETE FROM download WHERE slug = 'hibari-station'"
HELD = ("UPDATE download SET state = 'paused', forced = 0, error_code = NULL, error_detail = NULL,"
        " retry_at = NULL WHERE state != 'completed'")  # fmt: skip


@group("downloads-together", prepare=queue(WITHOUT_FIRST))
def downloads_together(app, shot):
    """The series on top downloads two episodes at once."""
    app.page("Descargas")
    shot(app, "page")


HORIZON = {"like": "Gráfica de velocidad:"}
LIMITED = {"downloads/nativeLimitEnabled": "true", "downloads/nativeLimitKBps": 6000}
FIVE = ("UPDATE download SET state = 'downloading' WHERE slug = 'kaze-no-kokai' AND number <= 195",
        f"UPDATE download SET slug = '{slugify(LONG)}', anime_title = '{LONG}' WHERE slug = 'kaze-no-kokai'")  # fmt: skip


@group("downloads-speed")
def downloads_speed(app, shot):
    """The history of the speed from its first reading on, and one instant of it."""
    app.page("Descargas")
    app.send("speed", readings=[[2, 0, 0], [0, 640_000, 640_000]])
    shot(app, "start")
    app.send("speed", readings=[[26, 0, 0], *speeds(last=24, jd=False)])
    shot(app, "young")
    app.send("speed", readings=speeds(times=0.04, jd=False))
    shot(app, "slow")
    app.send("speed", readings=speeds(jd=False))
    shot(app, "native")
    app.send("speed", readings=speeds())
    app.hover(**HORIZON)
    shot(app, "pointer", hover=True)
    app.send("away")
    app.js("forceActiveFocus(Qt.TabFocusReason)", **HORIZON)
    shot(app, "focus")
    app.key(*["Left"] * 9)
    shot(app, "keyboard")
    app.key("Esc")
    app.js("focus = false", **HORIZON)
    # Back from an hour in the tray, or from a suspended computer: what was not read is not drawn.
    app.send("speed", readings=[each for each in speeds() if not 40 < each[0] < 96])
    shot(app, "hole")
    app.send("speed", readings=speeds(times=50, native=False))
    shot(app, "jdownloader")
    app.send("speed", readings=speeds(times=90))
    shot(app, "fast")
    app.js("forceActiveFocus(Qt.TabFocusReason)", **HORIZON)
    app.key("Home")  # the longest the figures get
    shot(app, "fast-oldest")


@group("downloads-limited", settings=LIMITED)
def downloads_limited(app, shot):
    app.page("Descargas")
    app.send("speed", readings=[[ago, min(total, 6_000_000), min(own, 6_000_000)]
                                for ago, total, own in speeds(jd=False)])  # fmt: skip
    shot(app, "page")


@group("downloads-five", prepare=queue(WITHOUT_FIRST, *FIVE), settings={"downloads/concurrent": "5"})
def downloads_five(app, shot):
    """Five at once, and the longest of the titles on top."""
    app.page("Descargas")
    app.send("speed", readings=speeds())
    shot(app, "page")


@group("downloads-held", prepare=queue(HELD))
def downloads_held(app, shot):
    """The queue runs and all of it was paused by hand."""
    shot(app, "bar")
    app.page("Descargas")
    shot(app, "page")
    app.click("Más opciones de Descargas")
    shot(app, "page-menu")
    app.key("Esc")
    app.js("app.settings.downloadEpisodesStyle = 'compact'")
    app.settle()
    app.js("toggle('kaze-no-kokai')", name="downloadsPage")
    shot(app, "compact")


@group("downloads-held-series", prepare=queue(WITHOUT_FIRST, HELD))
def downloads_held_series(app, shot):
    """On top, a series of several episodes paused: the bar and the line under it, of all of them."""
    app.page("Descargas")
    shot(app, "page")


@group("downloads-skipped", transfers=True, settings=SCHEDULED)
def downloads_skipped(app, shot):
    app.page("Descargas")
    app.click("Iniciar ahora")
    shot(app, "page")


@group("downloads-offline", variant="offline", transfers=True)
def downloads_offline(app, shot):
    app.page("Descargas")
    app.click("Descargar, Nagisa no Orchestra")
    app.until("it waits for the connection", lambda: app.sees(like="Sin conexión"))
    shot(app, "page")
    app.page("Biblioteca")
    shot(app, "bar")


@group("downloads-cut", transfers=True, prepare=lambda run, profile: run.gate.clear())
def downloads_cut(app, shot):
    """The connection goes while two episodes transfer and, once it is back, they end."""
    app.js("app.library.downloadPendingOf('paper-moon-highway')")
    app.until("they transfer", lambda: app.js("app.activity").startswith("Descargando "))
    app.run.away = True
    app.until("it says so", lambda: app.js("app.downloads.disconnected"), 60)
    shot(app, "bar")
    app.page("Descargas")
    shot(app, "page")
    app.page("Biblioteca")
    app.run.away = False
    app.run.gate.set()
    app.until("they end", lambda: app.js("app.downloads.barState") == "done", 60)
    shot(app, "ended-bar")
    app.page("Descargas")
    shot(app, "ended")


@group("downloads-none", transfers=True)
def downloads_none(app, shot):
    app.page("Descargas")
    shot(app, "page")
    app.click(like="Descargar 3")
    shot(app, "confirm")


LATER = {"downloads/enqueueStartsQueue": "false"}


@group("downloads-later-paused", settings=LATER | {"downloads/queueRunning": "false"}, prepare=leave_for_later)
def downloads_later_paused(app, shot):
    """The hour of what was left for later, with the queue paused."""
    app.page("Descargas")
    app.js(f"contentY = {app.js('topOf(parts[2])', name='downloadsPage')} - 120", **DOWNLOADS)
    app.click("Empezar a las…")
    shot(app, "choosing")
    app.click("Aplicar la hora")
    if not app.sees("Pasan a la cola a las 23:00"):
        raise Failure("the hour did not say what the paused queue does")
    shot(app, "hour")


@group("downloads-later", settings=LATER, prepare=leave_for_later)
def downloads_later(app, shot):
    """What was added without starting, under the queue."""
    app.page("Descargas")
    app.js(f"contentY = {app.js('topOf(parts[2])', name='downloadsPage')} - 120", **DOWNLOADS)
    app.settle()
    shot(app, "page")
    app.click("Más opciones de Más tarde")
    shot(app, "all-menu")
    app.key("Esc")
    app.click("Empezar a las…")
    shot(app, "hour")
    app.click("Aplicar la hora")
    shot(app, "hour-set")
    app.click(like="Nagisa no Orchestra,", role="Button", in_={"label": "Más tarde", "role": "List"})
    shot(app, "episodes")
    app.click(like="Nagisa no Orchestra,", role="Button", in_={"label": "Más tarde", "role": "List"}, right=True)
    shot(app, "series-menu")
    app.key("Esc")
    app.click(like="Episodio 7,", role="ListItem", right=True)
    shot(app, "episode-menu")
    app.key("Esc")
    app.js("app.settings.downloadEpisodesStyle = 'compact'")
    app.settle()
    shot(app, "compact")


def without_a_server(run, profile):
    """Two of what was left for later: the last episode of one is in no server, nor is the other."""
    leave_for_later(run, profile, ("Nagisa no Orchestra", "Kinmokusei"))
    for title, number in (("Nagisa no Orchestra", 11), ("Kinmokusei", 1)):
        run.links[slugify(title), number] = []
    with contextlib.closing(sqlite3.connect(profile / "library.sqlite3")) as db, db:
        db.execute("UPDATE download SET bytes_total = 0 WHERE number = 11 OR slug = 'kinmokusei'")


@group("downloads-later-missing", transfers=True, settings=LATER, prepare=without_a_server)
def downloads_later_missing(app, shot):
    """Nothing else in Descargas, and what no server has."""
    app.page("Descargas")
    app.js("app.downloads.windowShown = true")
    app.until("both are said", lambda: app.sees(like="2 sin servidores disponibles"))
    shot(app, "page")


@group("adding", transfers=True, settings=LATER)
def adding(app, shot):
    """What every way of adding says: left for later, from the page of a work and from its card."""
    app.anime("Nagisa no Orchestra")
    shot(app, "button")
    app.click("Más opciones")
    shot(app, "menu")
    app.choose("Añadir un rango a descargas…")
    shot(app, "range")
    app.key("Esc")
    app.js("page.view.downloadUnwatched()", **ANIME)
    app.until("the notice", lambda: app.sees("Deshacer"))
    shot(app, "notice")
    app.js("hide()", type="Toast")
    app.key("Alt+Left")
    app.click("Animes", role="ListItem")
    app.js("app.library.search = 'midori'")
    app.settle()
    app.click(like="Midori no Senro", in_=GRID, right=True)
    shot(app, "card-menu")


@group("adding-button", transfers=True, settings={"downloads/queueRunning": "false"})
def adding_button(app, shot):
    """The button of the page with each word of the setting, and once it is pressed."""
    app.anime("Origami Senki")
    button = {"id": "AnimeActions.download"}
    for name, starts in (("starts", "true"), ("later", "false")):
        app.js(f"app.settings.enqueueStartsQueue = {starts}")
        app.settle()
        shot(app, f"{name}")
        app.hover(**button)
        shot(app, f"{name}-hover", hover=True)
        app.hover(name="pageTitle")
        app.js("forceActiveFocus()", id="AnimeActions.moreButton")  # the press left it there without its frame
        app.js("forceActiveFocus(Qt.TabFocusReason)", **button)
        shot(app, f"{name}-focus")
        app.click(**button)
        app.until("the notice", lambda: app.sees("Deshacer"))
        app.js("hide()", type="Toast")
        shot(app, f"{name}-added")
        app.js("page.view.cancelSeries()", **ANIME)
        app.settle()


@group("adding-paused", transfers=True, settings={"downloads/queueRunning": "false"})
def adding_paused(app, shot):
    """The longest that the notice says: a long title in a paused queue, with its way out."""
    app.js(f"app.library.downloadWorks(['{slugify(LONG)}'], true)")
    app.until("the notice", lambda: app.sees("Reanudar cola"))
    shot(app, "notice")


@group("adding-full", transfers=True, settings={"downloads/queueRunning": "false"}, prepare=queue_more_than_fits)
def adding_full(app, shot):
    """The same, on a disk without room for it."""
    app.js(f"app.library.downloadWorks(['{slugify(LONG)}'], true)")
    app.until("the notice", lambda: app.sees("Almacenamiento"))
    shot(app, "notice")


@group("downloads-long", variant="queue")
def downloads_long(app, shot):
    app.page("Descargas")
    shot(app, "page")
    app.scroll(DOWNLOADS)
    shot(app, "end")


@group("downloads-series")
def downloads_series(app, shot):
    app.page("Descargas")
    app.js("toggle('origami-senki')", name="downloadsPage")
    app.js("toggle('ichiban-boshi-taxi')", name="downloadsPage")
    app.click("Más opciones de Origami Senki")
    shot(app, "waiting-menu")
    app.key("Esc")
    app.click("Más opciones de Ichiban Boshi Taxi")
    shot(app, "failed-menu")
    app.key("Esc")
    app.click("Más opciones de Kaze no Kōkai")
    app.click(like="Cancelar", role="MenuItem")
    shot(app, "cancel")
    app.key("Esc")
    app.click("Más opciones de Inu to Densha")
    shot(app, "completed-menu")
    app.choose("Quitar…")
    shot(app, "completed-remove")
    app.key("Esc")
    app.click("Más opciones de Suna no Tokei")
    shot(app, "files-gone-menu")


@group("settings")
def settings(app, shot):
    app.key("Ctrl+,")
    names = ("general", "appearance", "library", "playback", "downloads", "storage", "network",
             "linked-devices", "about")  # fmt: skip
    for name in names:
        app.js(f"openAt('{name}')", name="settingsDialog")
        app.settle()
        if name == "linked-devices":  # it proposes the name of whatever machine this is
            app.js("text = 'PC del salón'", id="LinkedDevicesPage.deviceName")
        shot(app, name)
    app.js("openAt('general')", name="settingsDialog")
    app.click("Notificaciones", role="CheckBox")
    shot(app, "notifications")
    app.js("openAt('playback')", name="settingsDialog")
    app.click("Reproductor", type="SettingChoice")
    shot(app, "playback-list")
    app.key("Esc")
    app.click("Mejora de imagen (Anime4K)", type="SettingChoice")
    shot(app, "playback-anime4k-list")
    app.key("Esc")
    auto_key = "potplayer" if WINDOWS else "vlc"
    missing_key = "mpc-hc" if WINDOWS else "celluloid"
    app.js(f"app.settings.player = '{auto_key}'")
    app.settle()
    shot(app, "playback-auto")
    app.js(f"app.settings.player = '{missing_key}'")
    app.settle()
    shot(app, "playback-missing")
    players_dir = app.profile / "players"
    players_dir.mkdir(exist_ok=True)
    bad_file = players_dir / ("vlc.exe" if WINDOWS else "vlc")
    good_file = players_dir / ("mpc-hc64.exe" if WINDOWS else "celluloid")
    for f in (bad_file, good_file):
        f.write_text("#!/bin/sh\n", encoding="utf-8")
        if not WINDOWS:
            f.chmod(0o755)
    app.send("pick-player", path=str(bad_file))
    app.click("Elegir .exe…" if WINDOWS else "Elegir…", role="Button")
    shot(app, "playback-error")
    app.send("pick-player", path=str(good_file))
    app.click("Elegir .exe…" if WINDOWS else "Elegir…", role="Button")
    shot(app, "playback-manual")
    good_file.unlink()
    app.js("app.settings.refreshPlayers()")
    app.settle()
    shot(app, "playback-manual-missing")
    app.js(f"app.settings.resetPlayerExecutable('{missing_key}'); app.settings.player = 'mpv'")
    app.settle()
    app.js("openAt('network')", name="settingsDialog")
    app.click("Proxy manual")
    app.click("SOCKS5")
    app.click("Requiere autenticación", type="Switch")
    shot(app, "network-manual")
    app.js("app.message('No se pudo abrir la carpeta de descargas.', true)")
    shot(app, "notice")
    app.js("openAt('about')", name="settingsDialog")
    app.settle()
    app.key(*["Tab"] * 6)  # a button at the right edge, with the frame of the keyboard whole
    shot(app, "focus")


STORAGE = {"name": "storageList"}


def storage_of(app):
    app.js("openAt('storage')", name="settingsDialog", hidden=True)
    app.wait("app.storage.loaded")
    app.settle()


@group("storage")
def storage(app, shot):
    storage_of(app)
    app.click(like="Yoru no Zakkaya,", role="CheckBox", in_=STORAGE)
    app.click(like="Neko no Hikōki,", role="CheckBox", in_=STORAGE)
    shot(app, "chosen")
    app.click("Mover seleccionados a la Papelera…")
    shot(app, "ask")
    app.key("Esc", "Esc")
    app.click("Mover a la Papelera todos los episodios vistos")
    shot(app, "ask-all")
    app.key("Esc")
    app.click("Ordenar por", type="SettingChoice")
    shot(app, "order")
    app.key("Esc")
    app.scroll(STORAGE)
    shot(app, "end")
    app.scroll(STORAGE, 0)
    app.hover(like="Yoru no Zakkaya,", role="CheckBox", in_=STORAGE)
    shot(app, "hover", hover=True)
    app.click(like="Yoru no Zakkaya,", role="CheckBox", in_=STORAGE)
    app.click("Mover seleccionados a la Papelera…")
    app.key("Return")
    app.wait("app.storage.undoText !== '' && !app.storage.busy")
    app.settle()
    app.scroll(STORAGE, 0)
    shot(app, "cleaned")


@group("storage-empty", variant="empty")
def storage_empty(app, shot):
    storage_of(app)
    shot(app, "page")


@group("storage-one", variant="one")
def storage_one(app, shot):
    storage_of(app)
    shot(app, "page")


@group("storage-many", variant="many", prepare=lambda run, profile: fill_disk(profile, 1000))
def storage_many(app, shot):
    storage_of(app)
    shot(app, "page")
    app.scroll(STORAGE, 0.5)
    shot(app, "middle")


@group("storage-gone")
def storage_gone(app, shot):
    """The disk of the downloads goes away with the page open, and with AnimeHub closed."""
    storage_of(app)
    (app.profile / "downloads").rename(app.profile / "gone")
    app.js("app.storage.readDisk()")
    app.wait("app.storage.diskGone")
    app.settle()
    shot(app, "page")


@group("disk-replaced", transfers=True, prepare=other_disk)
def disk_replaced(app, shot):
    """Another disk has the place of the one of the downloads, in the four places that say so."""
    app.anime("Lemon Soda Detectives")
    app.until("its page says it", lambda: app.sees("Usar este disco"))
    shot(app, "anime")
    app.js("app.diskOffered('En esa carpeta hay otro disco.', '')")
    app.wait("toast.visible")
    shot(app, "notice")
    app.js("toast.hide()")
    app.js("app.library.downloadPendingOf('suna-no-tokei')")
    app.page("Descargas")
    app.until("the finished and those that wait", lambda: len(app.find(type="ProblemButton")) == 2)
    shot(app, "downloads")
    storage_of(app)
    app.wait("app.storage.anotherDisk")
    app.settle()
    shot(app, "storage")


@group("storage-lost", prepare=lose_videos)
def storage_lost(app, shot):
    """The folder is there and nothing of what it had."""
    storage_of(app)
    app.wait("app.backup.missingEpisodes > 0")
    app.settle()
    shot(app, "page")
    app.js(f"searchDialog.search('{(app.profile / 'gone').as_uri()}')", **STORAGE)
    app.until("what is there", lambda: app.sees(like="Enlazar "))
    app.key("Return")
    app.until("the animes are back", lambda: app.js("app.storage.count") > 0)
    shot(app, "found")


BACKUP = {"name": "backupSection"}


@group("backup", prepare=lambda run, profile: move_videos(profile, "Inu to Densha", "Ō"))
def backup(app, shot):
    app.js("openAt('library')", name="settingsDialog", hidden=True)
    app.wait("app.backup.missingEpisodes > 0")
    app.settle()
    shot(app, "missing")
    app.click("Restaurar…")
    shot(app, "restore-none")
    app.key("Esc")
    copies = app.profile / "backups"
    copies.mkdir(exist_ok=True)
    for name in ("primera", "segunda"):
        app.js(f"saveIn('{(copies / name).as_uri()}')", **BACKUP)
        app.wait("app.backup.activity === 0")
    (copies / "library-before-restore-20260102-030405-006.sqlite3").write_bytes(b"x" * 9000)
    app.click("Restaurar…")
    app.wait("app.backup.copies.length === 3")
    app.settle()
    shot(app, "restore")
    app.click(like="Dañada", role="ListItem")
    app.wait("app.backup.problem !== ''")
    app.settle()
    shot(app, "restore-damaged")
    app.click(like="Manual", role="ListItem")
    app.until("what it holds", lambda: app.sees("¿Restaurar esta copia?"))
    shot(app, "restore-summary")
    app.key("Esc")
    app.js(f"searchIn('{(app.profile / 'Otro disco').as_uri()}')", **BACKUP)
    app.until("what is there", lambda: app.sees(like="Enlazar "))
    shot(app, "search")
    app.click("No están")
    shot(app, "search-missing")
    app.click("No reconocidos")
    shot(app, "search-unknown")
    app.click(like="Enlazar ")
    app.wait("app.backup.linkedText !== ''")
    app.settle()
    shot(app, "linked")
    app.js(f"searchIn('{(app.profile / 'nada').as_uri()}')", **BACKUP)
    app.wait("app.backup.problem !== ''")
    app.settle()
    shot(app, "search-failed")


ANILIST = {"name": "anilistPage"}
ADDRESS = "Dirección en la que se quedó el navegador"


def sign_in(app):
    app.js("openAt('anilist')", name="settingsDialog", hidden=True)
    app.click("Iniciar sesión")
    app.js("patience = 0", **ANILIST)
    app.until("the way without the browser", lambda: app.sees(ADDRESS))
    app.click(ADDRESS)
    app.type(RETURN)
    app.click("Iniciar sesión")


@group("anilist", prepare=connect_anilist)
def anilist(app, shot):
    app.js("openAt('anilist')", name="settingsDialog", hidden=True)
    app.settle()
    shot(app, "off")
    app.click("Iniciar sesión")
    shot(app, "signing-in")
    app.js("patience = 0", **ANILIST)
    app.until("the way without the browser", lambda: app.sees(ADDRESS))
    app.click(ADDRESS)
    app.type("no es")
    app.click("Iniciar sesión")
    app.settle()
    shot(app, "signing-in-lost")
    app.click(ADDRESS)
    app.type(RETURN)
    app.click("Iniciar sesión")
    app.wait("app.anilist.state === 5", seconds=60)  # Review
    app.settle()
    shot(app, "review")
    app.click("Ver los cambios…")
    shot(app, "changes")
    app.run.anilist.refuse = {"Rakuda to Tsuki"}
    app.click("Aplicar")
    app.wait("app.anilist.state === 7", seconds=60)  # Synced
    app.settle()
    shot(app, "refused")
    app.run.anilist.refuse = set()
    app.click("Reintentar")
    app.wait("app.anilist.state === 7 && app.anilist.refused.length === 0", seconds=60)
    app.click("Comprobar si hay progreso que traer de AniList")
    app.until("what is there", lambda: app.sees("Traer"))
    shot(app, "incoming")
    app.click("Traer")
    app.settle()
    shot(app, "brought")
    app.click("Confirmar, animes en AniList")
    shot(app, "matches")
    app.click(like="Aoi Rensa,", role="ListItem")
    shot(app, "answers")
    app.click("Buscar en AniList")
    app.type("ferry")
    app.wait("app.anilist.searchResults.length > 0")
    app.settle()
    shot(app, "search")
    app.key("Esc", "Esc")
    app.run.anilist.expired = True
    app.click("Comprobar si hay progreso que traer de AniList")
    app.wait("app.anilist.state === 2")  # Expired
    app.settle()
    shot(app, "expired")


def lose_session(run, profile):
    """As a damaged library leaves it: there was one, and nobody knows whose."""
    connect_anilist(run, profile)
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute("INSERT INTO anilist_account (id, user_id, name, expired) VALUES (1, 0, '', 1)")
    db.close()


@group("anilist-lost", prepare=lose_session)
def anilist_lost(app, shot):
    app.js("openAt('anilist')", name="settingsDialog", hidden=True)
    app.settle()
    shot(app, "page")


@group("settings-jdownloader", settings=JDOWNLOADER | {"jdownloader/mode": "local"})
def settings_jdownloader(app, shot):
    app.js("openAt('downloads')", name="settingsDialog", hidden=True)
    for name, mode in {"local": 1, "account": 2}.items():
        app.js(f"app.settings.jdownloader = {mode}")
        app.settle()
        shot(app, name)
        app.js("const view = currentPage.contentItem; "
               "view.contentY = Math.max(0, view.contentHeight - view.height)",
               name="settingsDialog")  # fmt: skip
        app.settle()
        shot(app, f"{name}-end")


@group("devices", prepare=lambda run, profile: link_device(profile))
def devices(app, shot):
    app.key("Ctrl+,")
    app.js("openAt('linked-devices')", name="settingsDialog")
    app.settle()
    shot(app, "linked")
    app.click("Desvincular Tableta")
    shot(app, "unlink")
    app.key("Esc")
    app.click("Generar código")
    app.wait("app.remote.code !== ''")
    shot(app, "code")


@group("dialogs")
def dialogs(app, shot):
    app.js("app.closeDecisionNeeded()")
    app.settle()
    shot(app, "close")
    app.key("Esc")
    app.js("app.quitDecisionNeeded()")
    app.settle()
    shot(app, "quit")
    app.key("Esc")
    app.send("versions", rows=versions(30))
    app.js("open()", name="changelogDialog", hidden=True)
    app.settle()
    shot(app, "changelog")
    app.js("positionViewAtIndex(3, 0)", name="changelogNotes")
    app.settle()
    shot(app, "changelog-middle")
    app.key("End")
    shot(app, "changelog-end")
    app.key("Esc")
    for kind in ("jdownloader", "servers"):
        app.send("offer", text=kind, title="Yuki no Meikyū")
        app.settle()
        shot(app, f"offer-{kind}")
        app.key("Esc")
    for step, name in enumerate(("install", "account")):
        app.js(f"begin({step}, false)", name="jdSetup", hidden=True)
        app.settle()
        shot(app, f"jdownloader-{name}")
        app.key("Esc")
    app.js("app.message('Se ha guardado la lista.', false)")
    app.settle()
    shot(app, "notice")
    app.js("app.message('No se pudo guardar la cola de descargas.', true)")
    app.settle()
    shot(app, "notice-problem")


@group("jdownloader", settings=JDOWNLOADER)
def jdownloader(app, shot):
    app.js("begin(1, false)", name="jdSetup", hidden=True)
    app.settle()
    shot(app, "found")
    app.key("Return")
    app.wait("!testing", name="jdSetup")
    shot(app, "test-failed")


@group("updates")
def updates(app, shot):
    app.js("openAt('about')", name="settingsDialog", hidden=True)
    for state in ("uptodate", "available", "downloading", "ready", "error"):
        app.send("update", text=state)
        app.settle()
        shot(app, state)
    for state in ("available", "downloading", "ready"):
        app.send("update", text=state)
        app.js("openAt('general')", name="settingsDialog")
        app.settle()
        shot(app, f"foot-{state}")
    app.click("Novedades")
    app.settle()
    shot(app, "news")
    app.key("Esc", "Esc")
    for state in ("notify-available", "notify-downloading"):
        app.send("update", text=state)
        app.settle()
        shot(app, state)
    app.send("update", text="confirm-restart")
    app.settle()
    shot(app, "confirm-restart")


def pages(app, shot):
    shot(app, "library")
    app.js("libraryPage.restore({ slug: '', group: 0, grid: true, history: '', playlist: false, archive: false })")
    shot(app, "grid")
    for tab in ("history", "statistics", "year"):
        app.js(f"libraryPage.openHistory('{tab}')")
        app.wait("!app.stats.loading && !app.yearInReview.loading")
        shot(app, tab)
    app.key("Ctrl+K")
    app.type("ho")
    app.wait("!search.searching", name="searchPanel")
    shot(app, "search")
    app.key("Esc")
    for page, name in {
        "Catálogo": "catalog",
        "Horario": "schedule",
        "Descargas": "downloads",
    }.items():
        app.page(page)
        shot(app, name)


@group("empty", variant="empty", prepare=some_files)
def empty(app, shot):
    app.first_files()
    shot(app, "files")
    app.key("Esc")
    pages(app, shot)
    app.page("Biblioteca")
    app.js("libraryPage.home()")
    app.click("Asagao no Rakugo", role="Button", right=True)
    app.choose("Añadir a la biblioteca")
    app.until("a home of its own", lambda: app.sees("Animes", role="ListItem"))
    shot(app, "first-anime")


@group("one", variant="one")
def one(app, shot):
    pages(app, shot)
    app.js("tabs.currentIndex = 0; libraryPage.openHistory('year')")
    app.wait("!app.yearInReview.loading")
    app.click(name="shareYear")
    app.wait("view.imageReady", name="yearImageDialog")
    shot(app, "year-image")


@group("many", variant="many")
def many(app, shot):
    shot(app, "library")
    app.scroll(rows_of("Biblioteca"))
    shot(app, "list-end")
    app.click("Animes", role="ListItem")
    shot(app, "grid")
    app.scroll(GRID)
    shot(app, "grid-end")
    for tab in ("history", "statistics", "year"):
        app.js(f"libraryPage.openHistory('{tab}')")
        app.settle()
        app.wait("!app.stats.loading && !app.yearInReview.loading")
        shot(app, tab)


@group("offline", variant="offline")
def offline(app, shot):
    pages(app, shot)
    app.anime("Aoi Rensa")
    shot(app, "anime")
    app.anime("Mizu no Kioku")  # nothing of it is known here
    app.until("it gives up", lambda: app.sees("Reintentar"))
    shot(app, "anime-unknown")


@group("stale")
def stale(app, shot):
    """What was saved, while the server answers badly."""
    app.page("Catálogo")
    app.wait("!app.catalog.loading && !app.library.scheduleRefreshing")
    app.run.broken = True
    app.js("app.catalog.reload()")
    app.js("app.library.retrySchedule()")
    app.wait("!app.catalog.loading && !app.library.scheduleRefreshing")
    shot(app, "catalog")
    app.page("Horario")
    shot(app, "schedule")
    app.page("Biblioteca")
    shot(app, "library")
    # One of Horario that is not in the library: under its card's title and poster.
    app.js("window.openAnime(app.library.weeklySchedule.find(slot => !slot.inLibrary).slug)")
    app.until("it gives up", lambda: app.sees("Reintentar"))
    shot(app, "anime-unknown")


@group("errors", variant="errors")
def errors(app, shot):
    pages(app, shot)
    app.anime("Aoi Rensa")
    shot(app, "anime")
    app.anime("Mizu no Kioku")  # nothing of it is known here
    app.until("it gives up", lambda: app.sees("Reintentar"))
    shot(app, "anime-unknown")


@group("hover")
def hover(app, shot):
    app.hover("Hibari Station", role="Button")
    shot(app, "library", hover=True)
    app.page("Catálogo")
    app.hover("Asagao no Rakugo", role="Button")
    shot(app, "catalog", hover=True)
    app.page("Horario")
    app.hover(like="Asagao no Rakugo, episodio", role="Button")
    shot(app, "schedule", hover=True)
    app.page("Descargas")
    app.hover(like="Tatami to Uchūsen,", role="Button")
    shot(app, "downloads", hover=True)
    app.anime("Lemon Soda Detectives")
    app.hover(like="Episodio 2,")
    shot(app, "episode", hover=True)


@group("keyboard")
def keyboard(app, shot):
    """The frame of the control with the keyboard, on each page. One without a tooltip, whose
    delay runs on the real clock."""
    for page, name, stop in (
        ("Biblioteca", "library", 3),
        ("Catálogo", "catalog", 4),
        ("Horario", "schedule", 3),
        ("Descargas", "downloads", 10),
    ):
        app.page(page)
        app.key(*["Tab"] * stop)
        shot(app, name)


@group("pieces", once=True)
def pieces(app, shot):
    """Every shared piece in each of its states, those that no page has now too."""
    app.js(
        f"Qt.createComponent('{PIECES.as_uri()}').createObject(contentItem, "
        "{ app: app, width: contentItem.width, height: contentItem.height, z: 100, popups: false }) !== null"
    )
    app.settle()
    view = {"name": "pieces"}
    views = app.js("Math.ceil(contentHeight / height)", **view)
    for number in range(views):
        app.scroll(view, number / (views - 1))
        if number == views - 1:
            app.js("popups = true", type="Pieces")
        shot(app, str(number + 1))
