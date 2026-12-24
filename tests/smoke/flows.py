"""What each page must do, used as a person would: a flow is one run of the app that fails at the
first thing that does not happen. The last ones live in the app (src/app/smoke_flow.h); the rest
are walked from here, on a real queue with aria2 and a real mpv, with every wait on what it is
waiting for."""

import contextlib
import sqlite3
import traceback

from app import Failure
from fixture import CLIP, JDOWNLOADER

SIZE = "1100x720"
FLOWS = {}


def flow(name, **stand):
    """Marks a walk; `stand` is what Stand.app() needs to prepare its run."""

    def mark(walk):
        FLOWS[name] = (walk, stand)
        return walk

    return mark


def run(stand, name, run_name, out):
    """Runs a flow once; returns what went wrong, if anything did, and leaves its capture."""
    walk, needs = FLOWS[name]
    shot = out / f"{run_name}.png"
    if not walk:
        return stand.app_flow(run_name, name, shot, **needs)
    try:
        with stand.app(run_name, SIZE, **needs) as app:
            try:
                walk(app)
            except Exception:
                with contextlib.suppress(Failure):  # the app itself may be what failed
                    app.send("shot", file=str(shot))
                raise
    except Failure as failure:
        return str(failure)
    except Exception:
        return traceback.format_exc()
    return None


def expect(true, what):
    if not true:
        raise Failure(f"expected {what}")


def states(app, title):
    """What the queue has kept of a series: {episode: state}."""
    with sqlite3.connect(f"{(app.profile / 'library.sqlite3').as_uri()}?mode=ro", uri=True) as db:
        rows = db.execute("SELECT number, state FROM download WHERE anime_title = ?", [title])
        found = {int(number): state for number, state in rows}
    db.close()
    return found


def files(app, title):
    """The episodes of a work on the disk, whole: {file name: size}."""
    folder = app.profile / "downloads" / title
    return {file.name: file.stat().st_size for file in folder.glob("*.mp4")}


# ---- Downloads

FIRST, SECOND, THIRD = "Paper Moon Highway", "Umi no Mieru Zashiki", "Garasu no Mori"


def slow_downloads(run, profile):
    run.gate.clear()  # what starts stays half way until the flow opens the gate


@flow("downloads", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads(app):
    def queue(*wanted):
        # Watched in part or whole: downloading that again is in the menus, not on the button.
        for title, menu, entry in wanted:
            app.anime(title)
            app.click(id=menu)
            app.choose(entry)

    def line():
        """The series that wait or have ended, from above."""
        rows = app.find(id="SeriesRow.headerTrigger")
        names = [(row["box"][1], row["labels"][0].split(",")[0]) for row in rows]
        return [name for _, name in sorted(names)]

    queue(
        (FIRST, "PrimaryActions.chevronBtn", "Descargar también los vistos (8)"),
        (SECOND, "AnimePage.moreButton", "Descargar vistos (4)"),
        (THIRD, "AnimePage.moreButton", "Descargar vistos (12)"),
    )
    app.page("Descargas")
    app.until("the first series transfers", lambda: "downloading" in states(app, FIRST).values())
    app.until("the other two are in line", lambda: line() == [SECOND, THIRD])

    app.click("Pausar cola")
    app.until("the whole queue stops", lambda: "downloading" not in states(app, FIRST).values())
    app.click("Reanudar cola")
    app.until("the queue goes on", lambda: "downloading" in states(app, FIRST).values())

    app.click(f"Pausar {FIRST}")
    app.until("the first series pauses", lambda: set(states(app, FIRST).values()) == {"paused"})
    app.until("the next one starts", lambda: "downloading" in states(app, SECOND).values())
    app.click(f"Reanudar — {FIRST}")
    app.until("it waits its turn again", lambda: set(states(app, FIRST).values()) == {"queued"})

    app.until("in the place it had", lambda: line() == [FIRST, THIRD])
    for _ in range(2):  # unfolded and folded again, so that the rows below stay in sight
        app.click(like=f"{THIRD},", id="SeriesRow.headerTrigger")
    app.key("Alt+Up")
    app.until("Alt+↑ takes it one place up", lambda: line() == [THIRD, FIRST])

    app.click(f"Más opciones de {THIRD}")
    app.choose("Cancelar 12 episodios")
    app.until("the cancelled series leaves the queue", lambda: not states(app, THIRD))

    gone = f"f{app.run.library.by_title[SECOND]['id']}-3"
    app.run.files[gone] = "gone"
    app.click("Aumentar descargas paralelas")
    app.run.gate.set()
    app.until("the first series arrives", lambda: len(files(app, FIRST)) == 8, 60)
    app.until("the missing file fails", lambda: states(app, SECOND).get(3) == "failed", 60)
    del app.run.files[gone]
    app.click(like="Reintentar", in_={"name": "downloadsPage"}, type="Button")
    app.until("the retry brings it", lambda: len(files(app, SECOND)) == 4, 60)
    for title in (FIRST, SECOND):
        app.until(f"{title} is completed", lambda: set(states(app, title).values()) == {"completed"})
        sizes = set(files(app, title).values())
        expect(sizes == {CLIP.stat().st_size}, f"whole files of {title}, not {sizes}")
    app.until("both are under Completadas", lambda: set(line()) == {FIRST, SECOND})

    app.click(f"Más opciones de {SECOND}")
    app.choose("Quitar…")
    app.click("Mover a la Papelera")
    app.until("its files go to the bin", lambda: not files(app, SECOND))
    expect(len(list((app.profile / "trash").rglob("*.mp4"))) == 4, "four files in the bin")
    app.click("Deshacer")
    app.until("Deshacer brings them back", lambda: len(files(app, SECOND)) == 4)


# ---- An anime

SERIES = "Lemon Soda Detectives"  # 12 episodes: the first watched, 2 to 4 on the disk


@flow("finished")
def finished(app):
    """A series seen to its end goes on with the next one, and never offers to download itself."""
    app.anime("Shiroi Kiro")
    expect(app.sees("Volver a ver"), "to watch it again")
    expect(not app.find(like="Descargar todo"), "nothing about downloading what was watched")

    app.anime("Hoshikuzu Ferry")
    expect(app.sees("Volver a ver"), "to watch it again, beside its next season")
    app.click("Seguir con Hoshikuzu Ferry: Segunda travesía")
    app.until(
        "its next season opens",
        lambda: app.sees("Hoshikuzu Ferry: Segunda travesía", name="pageTitle"),
    )


@flow("anime", transfers=True)
def anime(app):
    def row(number):
        """What the row of an episode says: date, state and download."""
        found = app.find(like=f"Episodio {number},", id="EpisodeRow.rowButton")
        return found[0]["labels"][0] if found else ""

    app.anime(SERIES)
    expect("Visto" in row(1) and "Visto" not in row(4), "the first watched and the fourth not")

    app.click("Ver episodio 4")
    app.until("mpv plays it to the end, and it counts as watched", lambda: "Visto" in row(4), 30)

    app.click("Descargar episodio 5")
    app.until("it is on the disk", lambda: app.sees("Ver episodio 5"), 30)
    expect(len(files(app, SERIES)) == 4, "four files on the disk")

    app.click("Opciones de episodio 2")
    app.choose("Marcar como visto")
    app.until("the second is watched", lambda: "Visto" in row(2))
    app.click("Opciones de episodio 1")
    app.choose("Marcar como no visto")
    app.until("the first is not", lambda: "Visto" not in row(1))
    app.click("Añadir a favoritos")
    app.until("it is a favourite", lambda: app.sees("Quitar de favoritos"))

    app.click("Opciones de episodio 3")
    app.choose("Mover a la Papelera")
    app.until("its file leaves the folder", lambda: len(files(app, SERIES)) == 3)
    expect(len(list((app.profile / "trash").rglob("*.mp4"))) == 1, "the file in the bin")
    app.until("its row offers the download again", lambda: app.sees("Descargar episodio 3"))
    app.click("Deshacer")
    app.until("Deshacer brings it back", lambda: len(files(app, SERIES)) == 4)
    app.until("and its row plays it", lambda: app.sees("Ver episodio 3"))


# ---- Schedule and search


@flow("schedule")
def schedule(app):
    def works():
        return {row["labels"][0] for row in app.find(type="SchedulePosterCard")}

    app.page("Horario")
    today = works()
    expect({"Ō", "Sora no Kagi", "Asagao no Rakugo"} <= today, f"Wednesday's works, not {today}")
    app.click("Viernes")
    expect("Hibari Station" in works() and not works() & today, "only Friday's works")
    app.click("Solo los que sigo")
    expect("Fūrin Yokochō" not in works(), "only what the library has")
    app.click("Solo los que sigo")
    app.click("Hibari Station", type="SchedulePosterCard")
    expect(app.sees("Hibari Station", name="pageTitle"), "the page of the work")
    app.click("Horario", id="Breadcrumb.link")
    expect("Hibari Station" in works(), "the way back to the same day")


@flow("search")
def search(app):
    app.key("Tab", "Ctrl+F")
    app.type("tennis")
    found = [row["labels"][0] for row in app.find(type="ItemDelegate")]
    expect(found == ["Kumo no Shita no Tennis"], f"one work in the list, not {found}")
    app.key("Esc")
    expect(len(app.find(type="ItemDelegate")) > 5, "the whole list back")
    app.click(id="LibraryList.search")
    app.type("mizu")
    app.click("Buscar en el catálogo")
    app.until("the catalogue finds it", lambda: app.sees("Mizu no Kioku", type="PosterCard"))
    expect(len(app.find(type="PosterCard")) == 1, "a single result")
    app.click("Mizu no Kioku", type="PosterCard")
    app.click("Añadir a la biblioteca")
    app.until("it is added", lambda: not app.sees("Añadir a la biblioteca"))
    app.page("Biblioteca")
    expect(app.sees("Mizu no Kioku", type="ItemDelegate"), "it in the library's list")


# ---- The keyboard

# Known: stops that the page does not scroll back to, so their frame is not seen.
OUT_OF_SIGHT = {
    "Catálogo": {"Siguientes"},
    "la ficha": {"Biblioteca", SERIES, "Copiar título"},
}


@flow("keyboard")
def keyboard(app):
    """Tab goes round every page and every kind of dialog: each stop is on screen and shows that
    it has the keyboard, and the round ends where it began."""

    def key_of(stop):
        return stop["type"], stop["id"], *stop["labels"], *stop["box"][:1]

    def round_of(place, least):
        width, height = map(int, SIZE.split("x"))

        def tab():
            app.send("key", text="Tab", quick=True)
            stop = app.focus()
            expect(stop, f"the keyboard somewhere in {place}")
            return stop

        def in_sight(stop):
            x, y, w, h = stop["box"]
            return -1 <= x + w / 2 <= width + 1 and -1 <= y + h / 2 <= height + 1

        stops = [tab()]
        lost = set()
        for _ in range(200):
            stop = tab()
            if not in_sight(stop):
                app.settle()  # the page may be on its way to it
                stop = app.focus()
            what = f"{place}: {stop['type']} {stop['labels'][:1]}"
            expect(stop["shown"] and stop["enabled"], f"{what} to answer")
            if not in_sight(stop):
                lost.add(stop["labels"][0])
            expect(stop.get("visualFocus") is not False, f"{what} framed")
            if key_of(stop) == key_of(stops[0]):
                break
            stops.append(stop)
        else:
            raise Failure(f"Tab never comes back in {place}")
        expect(lost <= OUT_OF_SIGHT.get(place, set()), f"every stop of {place} in sight: {lost}")
        expect(len(stops) >= least, f"at least {least} stops in {place}, not {len(stops)}")

    for number, page in enumerate(("Biblioteca", "Catálogo", "Horario", "Descargas"), 1):
        app.key(f"Ctrl+{number}")
        round_of(page, 8)
    app.key("Ctrl+1")
    app.anime(SERIES)
    round_of("la ficha", 12)
    app.key("Ctrl+,")
    round_of("Ajustes", 5)
    app.key("Tab", "Esc")  # known: on the (i) of a row, where the round ends, Esc closes nothing
    expect(not app.sees(name="settingsDialog"), "Esc to close Ajustes")


# ---- The app's own, shorter: after the long ones, they fill the free turns

for _name, _stand in {
    "create": {},
    "archive": {},
    "settings": {},
    "navigate": {},
    "catalog": {},
    "speed": {},
    "offer": {},
    "setup": {"settings": JDOWNLOADER},
}.items():
    FLOWS[_name] = (None, _stand)
