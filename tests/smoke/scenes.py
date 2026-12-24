"""Every page, dialog, menu and state, one capture each. A group is one run of the app; its name
is the beginning of the names of its captures, so two runs can be compared by name."""

import contextlib

from app import Failure
from fixture import JDOWNLOADER, link_device

GROUPS = []
LONG = "El cartógrafo de las islas que nadie recuerda y la brújula que señala siempre a las mareas"


def group(prefix, **stand):
    """Marks a walk; `stand` is what Stand.app() needs to prepare its run."""

    def mark(walk):
        walk.prefix, walk.stand = prefix, stand
        GROUPS.append(walk)
        return walk

    return mark


HOME = {"type": "QQuickFlickable", "nth": 0}
GRID = {"id": "LibraryGrid.grid"}
ANIME = {"id": "AnimePage.list"}
CATALOG = {"id": "CatalogPage.grid"}
DOWNLOADS = {"type": "QQuickFlickable", "in": {"name": "downloadsPage"}, "nth": 0}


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


def scroll(app, view, to=1.0):
    """A page's scrolling view, by its selector, at a part of its length: 1 is the end."""
    if view is ANIME:
        app.js("page.scrolled = true", **view)  # as the wheel says; untouched, it stays above
    app.js(f"contentY = originY + Math.max(0, contentHeight - height) * {to}", **view)
    app.settle()


@group("library")
def library(app, shot):
    shot(app, "home")
    scroll(app, HOME)
    shot(app, "home-end")
    app.click(like="Descargar 2", type="Button")
    shot(app, "home-download")
    app.key("Esc")
    app.click(id="LibraryList.filterButton")
    shot(app, "filter-menu")
    app.choose("Viendo (24)")
    shot(app, "filter-watching")
    app.click(id="LibraryList.filterButton")
    app.choose("Todos (56)")
    app.click(name="toggleGroupsButton")
    shot(app, "groups-open")
    app.click("Aoi Rensa", type="ItemDelegate", right=True)
    shot(app, "row-menu")
    app.choose("Crear franquicia…")
    shot(app, "create-franchise")
    app.key("Esc")
    app.click("Aoi Rensa", type="ItemDelegate", right=True)
    app.choose("Quitar de la biblioteca…")
    shot(app, "remove")
    app.key("Esc")
    app.click(name="toggleGroupsButton")
    app.click("Amefuri Techō", type="ItemDelegate", right=True)
    shot(app, "group-menu")
    app.key("Esc")
    app.click(id="LibraryList.search")
    app.type("yo")
    shot(app, "search")
    app.type("zz")
    shot(app, "search-nothing")


@group("grid")
def grid(app, shot):
    app.click("Cuadrícula")
    shot(app, "all")
    scroll(app, GRID)
    shot(app, "end")
    app.click(id="LibraryList.filterButton")
    app.choose("Archivo (4)")
    shot(app, "archive")
    app.click("Densetsu no Bentō", type="ItemDelegate", right=True)
    shot(app, "archive-menu")
    app.choose("Eliminar…")
    shot(app, "archive-delete")


@group("franchise")
def franchise(app, shot):
    app.click("Hoshikuzu Ferry", type="ItemDelegate")
    shot(app, "page")
    app.click("Más opciones")
    shot(app, "menu")
    app.choose("Añadir anime…")
    shot(app, "add")
    app.key("Esc")
    app.click("Hoshikuzu Ferry", type="PosterCard", right=True)
    shot(app, "work-menu")


@group("anime")
def anime(app, shot):
    app.anime(LONG)
    shot(app, "airing")
    scroll(app, ANIME)
    shot(app, "airing-end")
    scroll(app, ANIME, 0)
    app.click(id="AnimePage.moreButton")
    shot(app, "menu")
    app.choose("Quitar de la biblioteca…")
    shot(app, "remove")
    app.key("Esc")
    app.anime("Hoshikuzu Ferry: Segunda travesía")
    shot(app, "half-seen")
    app.click("Opciones de episodio 3")
    shot(app, "episode-menu")
    app.choose("Indicar dónde te quedaste…")
    shot(app, "position")
    app.key("Esc")
    app.anime("Hoshikuzu Ferry")
    shot(app, "next-season")
    app.anime("Shiroi Kiro")
    shot(app, "finished")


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


@group("anime-long")
def long(app, shot):
    app.anime("Kaze no Kōkai")
    shot(app, "page")
    scroll(app, ANIME)
    shot(app, "end")


@group("anime-downloads")
def anime_downloads(app, shot):
    app.anime("Origami Senki")
    app.click(id="PrimaryActions.chevronBtn")
    shot(app, "menu")
    app.choose("Elegir un rango…")
    shot(app, "range")
    app.key("Esc")
    app.click(id="PrimaryActions.chevronBtn")
    app.choose("Elegir episodios…")
    shot(app, "choosing")
    scroll(app, ANIME, 0.3)
    for row in (2, 3):
        app.click(id="EpisodeRow.rowButton", nth=row)
    shot(app, "chosen")
    if app.sees(id="SelectionBar.more"):  # where the bar is narrow
        app.click(id="SelectionBar.more")
        shot(app, "chosen-menu")
        app.key("Esc")
    app.key("Esc")
    app.anime("Tatami to Uchūsen")
    app.click(id="AnimePage.moreButton")
    app.choose("Descargar los episodios nuevos")
    shot(app, "automatic")
    app.key("Esc")
    app.anime("Aoi Rensa")
    app.click(id="AnimePage.moreButton")
    app.choose("Descargar vistos (25)")
    shot(app, "confirm")
    app.key("Esc")
    app.anime("Kaze no Kōkai")
    app.click(id="AnimePage.moreButton")
    app.choose("Cancelar descargas")
    shot(app, "cancel")


@group("catalog")
def catalog(app, shot):
    app.page("Catálogo")
    shot(app, "home")
    scroll(app, CATALOG)
    shot(app, "end")
    scroll(app, CATALOG, 0)
    for box, name in {"status": "status", "genreBox": "genre", "orderBox": "order"}.items():
        app.click(id=f"CatalogPage.{box}")
        shot(app, name)
        app.key("Esc")
    app.click(id="CatalogPage.search")
    app.type("yuki")
    app.until("the results of yuki", lambda: app.sees("(1)"))
    shot(app, "search")
    app.type("zz")
    app.until("no results", lambda: app.sees("(0)"))
    shot(app, "search-nothing")
    app.key("Ctrl+A", "Delete")
    app.type("mizu")
    app.until("the results of mizu", lambda: app.sees("Mizu no Kioku", type="PosterCard"))
    app.click("Mizu no Kioku", type="PosterCard")
    shot(app, "anime")
    app.click(id="AnimePage.moreButton")
    shot(app, "anime-menu")


@group("schedule")
def schedule(app, shot):
    app.page("Horario")
    shot(app, "today")
    app.click("Viernes")
    shot(app, "friday")
    app.click("Toda la semana")
    shot(app, "week")
    app.click("Solo los que sigo")
    shot(app, "week-following")


@group("downloads")
def downloads(app, shot):
    app.page("Descargas")
    app.send("speed")
    shot(app, "page")
    for part, name in ((0.4, "middle"), (0.7, "low"), (1, "end")):
        scroll(app, DOWNLOADS, part)
        shot(app, name)
    scroll(app, DOWNLOADS, 0)
    app.click(id="DownloadsHeader.stripMoreButton")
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


@group("downloads-paused", settings={"downloads/queueRunning": "false"})
def downloads_paused(app, shot):
    app.page("Descargas")
    shot(app, "page")


@group("downloads-none", transfers=True)
def downloads_none(app, shot):
    app.page("Descargas")
    shot(app, "page")
    app.click(like="Descargar 3")
    shot(app, "confirm")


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
    app.click(like="Cancelar", type="MenuEntry")
    shot(app, "cancel")
    app.key("Esc")
    app.click("Más opciones de Inu to Densha")
    shot(app, "completed-menu")
    app.choose("Quitar…")
    shot(app, "completed-remove")
    app.key("Esc")
    app.click("Más opciones de Suna no Tokei")
    shot(app, "files-gone-menu")
    app.key("Esc")
    app.click("Quitar todas")
    shot(app, "completed-clear")


@group("settings")
def settings(app, shot):
    app.key("Ctrl+,")
    names = ("downloads", "general", "network", "linked-devices", "about")
    for name in names:
        app.js(f"openAt('{name}')", name="settingsDialog")
        app.settle()
        if name == "linked-devices":  # it proposes the name of whatever machine this is
            app.js("text = 'PC del salón'", id="LinkedDevicesPage.deviceName")
        shot(app, name)


@group("devices", prepare=lambda run, profile: link_device(profile))
def devices(app, shot):
    app.key("Ctrl+,")
    app.js("openAt('linked-devices')", name="settingsDialog")
    app.settle()
    shot(app, "linked")


@group("dialogs")
def dialogs(app, shot):
    app.js("app.closeDecisionNeeded()")
    app.settle()
    shot(app, "close")
    app.key("Esc")
    app.js("open()", name="changelogDialog", hidden=True)
    app.settle()
    shot(app, "changelog")
    app.key("Esc")
    for kind in ("jdownloader", "servers"):
        app.send("offer", text=kind, title="Yuki no Meikyū")
        app.settle()
        shot(app, f"offer-{kind}")
        app.key("Esc")
    for step, name in enumerate(("install", "account", "test")):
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
    app.key("Esc")
    for state in ("notify-available", "notify-downloading"):
        app.send("update", text=state)
        app.settle()
        shot(app, state)
    app.send("update", text="confirm-restart")
    app.settle()
    shot(app, "confirm-restart")


def pages(app, shot):
    shot(app, "library")
    app.click("Cuadrícula") if app.sees("Cuadrícula") else None
    shot(app, "grid")
    for page, name in {
        "Catálogo": "catalog",
        "Horario": "schedule",
        "Descargas": "downloads",
    }.items():
        app.page(page)
        shot(app, name)


@group("empty", variant="empty")
def empty(app, shot):
    pages(app, shot)


@group("one", variant="one")
def one(app, shot):
    pages(app, shot)


@group("many", variant="many")
def many(app, shot):
    shot(app, "library")
    app.js("positionViewAtEnd()", id="LibraryList.list")
    app.settle()
    shot(app, "list-end")
    app.click("Cuadrícula")
    shot(app, "grid")
    scroll(app, GRID)
    shot(app, "grid-end")


@group("offline", variant="offline")
def offline(app, shot):
    pages(app, shot)
    app.anime("Aoi Rensa")
    shot(app, "anime")


@group("errors", variant="errors")
def errors(app, shot):
    pages(app, shot)
    app.anime("Aoi Rensa")
    shot(app, "anime")


@group("hover")
def hover(app, shot):
    app.hover("Hibari Station", type="PosterCard")
    shot(app, "library", hover=True)
    app.page("Catálogo")
    app.hover("Asagao no Rakugo", type="PosterCard")
    shot(app, "catalog", hover=True)
    app.page("Horario")
    app.hover("Asagao no Rakugo", type="SchedulePosterCard")
    shot(app, "schedule", hover=True)
    app.page("Descargas")
    app.hover(like="Tatami to Uchūsen,", id="SeriesRow.headerTrigger")
    shot(app, "downloads", hover=True)
    app.anime("Lemon Soda Detectives")
    app.hover(like="Episodio 2,", id="EpisodeRow.rowButton")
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
