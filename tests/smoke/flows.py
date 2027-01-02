"""What each page must do, used as a person would: a flow is one run of the app that fails at the
first thing that does not happen. The last ones live in the app (src/app/smoke_flow.h); the rest
are walked from here, on a real queue with aria2 and a real mpv, with every wait on what it is
waiting for. Things are found by what a person reads or hears of them, never by where they are, so
that a page can be laid out anew without touching its flow."""

import contextlib
import itertools
import json
import re
import shutil
import sqlite3
import time
import traceback

from app import WINDOWS, App, Failure, rows_of, start
from anilist import AHEAD, RETURN
from fixture import (CLIP, JDOWNLOADER, connect_anilist, iso, leave_for_later, lose_videos,
                     move_videos, other_disk, queue_more_than_fits, slugify, some_files, speeds,
                     take_disk, take_outer_disk, true_sizes, versions, write_playlist,
                     write_profile)  # fmt: skip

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


def count(app, query):
    with sqlite3.connect(f"{(app.profile / 'library.sqlite3').as_uri()}?mode=ro", uri=True) as db:
        found = db.execute(query).fetchone()[0]
    db.close()
    return found


def files(app, title):
    """The episodes of a work on the disk, whole: {file name: size}."""
    found = {}
    for file in (app.profile / "downloads" / title).glob("*.mp4"):
        with contextlib.suppress(FileNotFoundError):  # the app may take it away meanwhile
            found[file.name] = file.stat().st_size
    return found


# ---- Downloads

FIRST, SECOND, THIRD = "Paper Moon Highway", "Umi no Mieru Zashiki", "Garasu no Mori"


def series_of(section):
    """For `in_`: a section of Descargas."""
    return {"label": section, "role": "List"}


def line_of(app, section="A continuación"):
    """The series of a section of Descargas, from above."""
    rows = [(row["box"][1], title) for title in (FIRST, SECOND, THIRD)
            for row in app.find(like=f"{title},", role="Button", in_=series_of(section))]  # fmt: skip
    return [title for _, title in sorted(rows)]


def slow_downloads(run, profile):
    run.gate.clear()  # what starts stays half way until the flow opens the gate


def queue_three(app):
    """The first one transfers and the others wait, on Descargas."""
    # Watched in part or whole: downloading that again is in the menus, not on the button.
    for title, menu, entry in (
        (FIRST, "Más opciones", "Descargar también los vistos (8)"),
        (SECOND, "Más opciones", "Descargar vistos (4)"),
        (THIRD, "Más opciones", "Descargar vistos (12)"),
    ):
        app.anime(title)
        app.click(menu)
        app.choose(entry)
    app.page("Descargas")
    app.until("the first series transfers", lambda: "downloading" in states(app, FIRST).values())
    app.until("the other two are in line", lambda: line_of(app) == [SECOND, THIRD])


def episodes_as(app, look):
    """Ajustes › Descargas › Episodios en Descargas, and back to the page."""
    settings_page(app, "Descargas")
    app.click("Episodios en Descargas", type="SettingChoice")
    app.click(look, type="ItemDelegate")
    app.key("Esc")
    expect(not app.sees(name="settingsDialog"), "Esc to leave Ajustes")


@flow("downloads", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads(app):
    queue_three(app)

    horizon = {"like": "Gráfica de velocidad:"}
    expect(app.sees(**horizon), "the history of the speed while it downloads")
    app.click("Pausar cola")
    app.until("the whole queue stops", lambda: "downloading" not in states(app, FIRST).values())
    app.until("with nothing downloading the history goes", lambda: not app.sees(**horizon))
    # Its figures go with it where they are beside the series; under it they stay, at rest, for nothing to
    # move. By its own width: the screen may be too small for a wide window.
    lead = {"type": "LeadSeries"}
    for width in (960, 1100):
        app.js(f"width = {width}", **lead)
        app.settle()
        narrow = app.js("narrow", **lead)
        expect(narrow == (width < 1000), f"narrow at {width}, or not: {narrow}")
        said = [row["labels"][0] for row in app.find(like="Velocidad actual:")]
        expect(said == (["0 KB/s"] if narrow else []), f"the figures at {width}, not {said}")
        expect(not app.sees(**horizon), f"and no history at {width}")
    app.js("width = Qt.binding(() => parent.width)", **lead)
    app.settle()
    app.click("Reanudar cola")
    app.until("the queue goes on", lambda: "downloading" in states(app, FIRST).values())

    app.click(f"Pausar, {FIRST}")
    app.until("the first series pauses", lambda: set(states(app, FIRST).values()) == {"paused"})
    app.until("the next one starts", lambda: "downloading" in states(app, SECOND).values())
    time.sleep(0.6)  # with little movement nothing else takes as long as a press is lost there
    app.click(f"Reanudar, {FIRST}")
    app.until("it waits its turn again", lambda: set(states(app, FIRST).values()) == {"queued"})

    app.until("in the place it had", lambda: line_of(app) == [FIRST, THIRD])
    for _ in range(2):  # unfolded and folded again, so that the rows below stay in sight
        app.click(like=f"{THIRD},", role="Button", in_=series_of("A continuación"))
    app.key("Alt+Up")
    app.until("Alt+↑ takes it one place up", lambda: line_of(app) == [THIRD, FIRST])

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
    expect(app.sees(f"Quitar de la lista, {SECOND}"), "the way out of a file taken down")
    app.click(f"Más opciones de {SECOND}")
    app.choose("Reintentar")
    app.until("the retry brings it", lambda: len(files(app, SECOND)) == 4, 60)
    for title in (FIRST, SECOND):
        app.until(f"{title} is completed", lambda: set(states(app, title).values()) == {"completed"})
        sizes = set(files(app, title).values())
        expect(sizes == {CLIP.stat().st_size}, f"whole files of {title}, not {sizes}")
    app.until("both are under Completadas", lambda: set(line_of(app, "Completadas")) == {FIRST, SECOND})

    app.click(f"Más opciones de {SECOND}")
    app.choose("Quitar…")
    app.click("Mover a la Papelera")
    app.until("its files go to the bin", lambda: not files(app, SECOND))
    expect(len(list((app.profile / "trash").rglob("*.mp4"))) == 4, "four files in the bin")
    app.click("Deshacer")
    app.until("Deshacer brings them back", lambda: len(files(app, SECOND)) == 4)

    app.click("Vaciar la lista de completadas")
    app.until("the list is empty", lambda: not app.sees("Completadas", role="Heading"))
    expect(len(files(app, FIRST)) == 8, "the videos where they were")
    app.click("Deshacer")
    app.until("Deshacer fills it again", lambda: set(line_of(app, "Completadas")) == {FIRST, SECOND})


@flow("downloads-order", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_order(app):
    """The queue's order by its menu, by keyboard and by dragging, and its hours."""
    def episodes():
        """The first ones of the series unfolded, as they will be downloaded."""
        rows = app.find(like="Episodio ", role="ListItem")
        return [row["labels"][0].split(",")[0].split()[-1] for row in sorted(rows, key=lambda row: row["box"][1])]

    def held():
        return "downloading" not in states(app, FIRST).values()

    def head(title):
        return {"like": f"{title},", "role": "Button", "in_": series_of("A continuación")}

    queue_three(app)

    app.click(f"Más opciones de {THIRD}")
    app.choose("Mover al principio")
    app.until("the menu takes it to the front", lambda: line_of(app) == [THIRD, SECOND])
    app.click(**head(THIRD), right=True)
    expect(not app.sees("Mover al principio", role="MenuItem"), "nowhere further to go")
    app.choose("Mover al final")
    app.until("and to the end", lambda: line_of(app) == [SECOND, THIRD])

    app.drag(**head(THIRD), by=-90)
    app.until("dragged above the other", lambda: line_of(app) == [THIRD, SECOND])
    app.drag(**head(THIRD), by=90)
    app.until("and back under it", lambda: line_of(app) == [SECOND, THIRD])

    app.click(**head(SECOND))
    app.until("it unfolds", lambda: episodes()[:4] == ["1", "2", "3", "4"])
    app.key("Down", "Down")
    expect(app.focus()["labels"][0].startswith("Episodio 2"), "↓ on the second episode")
    app.key("Alt+Up")
    app.until("Alt+↑ takes the episode one place up", lambda: episodes()[:4] == ["2", "1", "3", "4"])
    expect(app.focus()["labels"][0].startswith("Episodio 2"), "the keyboard still on it")
    app.key("Up")
    expect(app.focus()["labels"][0].startswith(SECOND), "↑ back on the series")
    app.key("Down", "Down", "Down", "Down")
    expect(app.focus()["labels"][0].startswith("Episodio 4"), "↓ down to the last episode")
    app.key("Down")
    expect(app.focus()["labels"][0].startswith(THIRD), "and past it, on the next series")
    episodes_as(app, "Compacta")
    app.until("the episodes in a table", lambda: app.sees("Ep. 1"))
    app.click(**head(SECOND))

    # Half set it stops nothing: it counts once it is left.
    app.click(name="scheduleTriggerButton")
    app.click("Franja horaria")
    app.settle()
    expect(not app.js("app.downloads.scheduleBlocked") and not held(), "nothing stops on the way to it")
    app.key("Esc")
    app.until("out of its hours nothing transfers", held)
    app.click(name="scheduleTriggerButton")
    app.click("Siempre", role="RadioButton")
    app.settle()
    expect(app.js("app.downloads.scheduleBlocked"), "nor starts")
    app.click("Franja horaria")
    app.key("Esc")
    expect(app.js("app.downloads.scheduleBlocked"), "and the same hours again change nothing")
    app.click("Iniciar ahora")
    app.until("it starts all the same", lambda: not held())
    app.click("Volver al horario")
    app.until("back to its hours", held)
    app.click("Más opciones de Descargas")
    app.choose("Pausar cola")
    app.until("the queue is paused", lambda: app.sees("Reanudar cola"))


@flow("downloads-lead", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_lead(app):
    """The series on top with the keyboard: its menu, an episode that goes and comes back, and what
    takes the focus once the series is not there."""
    def held(what):
        """Of what has the keyboard; the page hands it on once the rows are where they go."""
        return (app.focus() or {}).get(what)

    queue_three(app)

    app.click(f"Ver episodios de {FIRST}")
    app.until("it unfolds", lambda: app.sees(like="Episodio 8", role="ListItem"))
    app.key("Menu")
    expect(app.sees("Ver ficha", role="MenuItem"), "the menu key opens the menu of the series")
    app.key("Esc")
    expect(f"Ocultar episodios de {FIRST}" in app.focus()["labels"], "back on the button it was on")

    app.click(like="Cancelar la descarga, Episodio 8")
    app.until("the last episode goes", lambda: 8 not in states(app, FIRST))
    app.click("Deshacer")
    app.until("and comes back", lambda: 8 in states(app, FIRST))
    app.click(like="Episodio 8", role="ListItem")
    app.click(like="Episodio 7", role="ListItem")
    app.key("Tab")
    expect("Episodio 7" in app.focus()["labels"][-1], "Tab on the buttons of the same episode")

    app.click(f"Ocultar episodios de {FIRST}")
    for title in (SECOND, THIRD):
        app.js(f"app.downloads.cancelSeries('{slugify(title)}')")
    app.until("only the first series is left", lambda: not line_of(app))
    for menu in (False, True):  # closed, the menu gives the keyboard back to its button
        if menu:
            app.click(f"Más opciones de {FIRST}")
            app.choose("Cancelar 8 episodios")
        else:
            app.js(f"app.downloads.cancelSeries('{slugify(FIRST)}')")
        app.until("nothing is left", lambda: not app.sees(f"Ver episodios de {FIRST}"))
        app.until("the keyboard goes to what is seen", lambda: held("shown"))
        app.click("Deshacer")
        app.until("it comes back", lambda: app.sees(f"Pausar, {FIRST}"))

    app.click(f"Pausar, {FIRST}")
    app.click(f"Reanudar, {FIRST}")
    app.run.gate.set()
    app.until("it ends", lambda: line_of(app, "Completadas") == [FIRST], 60)
    app.until("the keyboard goes to the first row left", lambda: held("box") in [
        button["box"] for button in app.find(like=f"{FIRST},", role="Button", in_=series_of("Completadas"))])  # fmt: skip
    top = {name: app.find(like=name, role="Heading")[0]["box"][1] for name in ("Completadas", "Para descargar")}
    expect(top["Completadas"] < top["Para descargar"], "what has just finished before what is missing")


def one_taken_down(run, profile):
    slow_downloads(run, profile)
    run.files[f"f{run.library.by_title[FIRST]['id']}-2"] = "gone"


@flow("downloads-steady", transfers=True, prepare=one_taken_down,
      settings={"downloads/concurrent": "2"})  # fmt: skip
def downloads_steady(app):
    """Nothing moves under the hand: a series, a row and the whole queue paused and resumed, with an
    episode that failed and others in line; and a second press is not for the series that comes."""
    queue_three(app)
    app.until("one of its episodes fails", lambda: states(app, FIRST).get(2) == "failed")

    def on_top():
        return app.js("app.downloads.headerTitle")

    def box(**on):
        return [round(side) for side in app.find(in_={"type": "LeadSeries"}, **on)[0]["box"]]

    def places():
        """Of what is always there on top, and of what goes under it."""
        return {
            "its button": box(type="TransportButton"),
            "«Ver episodios»": box(name="heroEpisodesToggle"),
            "«⋯»": box(like="Más opciones de "),
            "its progress": box(type="ProgressBar"),
            "«A continuación»": round(app.find(like="A continuación", role="Heading")[0]["box"][1]),
        }

    def stays(what):
        time.sleep(0.5)  # what moves takes 200 ms
        app.settle()
        now = places()
        moved = {name: (seen[name], place) for name, place in now.items() if seen[name] != place}
        expect(not moved, f"{what}, everything where it was, and not {moved}")

    def pause_queue(title):
        app.click("Pausar cola")
        app.until("the queue stops", lambda: app.sees("Reanudar cola"))
        stays("with the queue paused")
        expect(on_top() == title, f"{title} still on top, not {on_top()}")

    time.sleep(0.5)
    app.settle()
    seen = places()
    pause_queue(FIRST)
    app.click("Reanudar cola")
    app.until("it goes on", lambda: app.sees(f"Pausar, {FIRST}"))
    stays("with the queue on its way again")

    # The one that was going goes, another comes, and the second press of the two is lost.
    x, y, width, height = app.find(f"Pausar, {FIRST}")[0]["box"]
    app.step(at=[x + width / 2, y + height / 2], ms=200)
    app.step(button="down")
    app.step(button="up")
    app.wait(f"app.downloads.headerTitle === '{SECOND}'")  # as it comes, before anything settles
    app.step(button="down")
    app.step(button="up")
    stays("with another series on top")
    expect("paused" not in states(app, SECOND).values(), "one press, one series")

    # The first of the line is not the one that was going.
    app.click(f"Reanudar, {FIRST}")
    app.until("it is in line again", lambda: line_of(app)[:1] == [FIRST] and "queued" in states(app, FIRST).values())
    pause_queue(SECOND)

    # A row says the other thing in the same place, and what is before it does not come under the hand.
    def edges(action):
        time.sleep(0.3)
        app.settle()
        return [round(side) for side in app.find(f"{action}, {THIRD}")[0]["box"]]

    app.click("Reanudar cola")
    app.until("it goes on again", lambda: app.sees(f"Pausar, {THIRD}"))
    before = edges("Pausar")
    time.sleep(0.6)  # as long as a press is lost after a series comes
    app.click(f"Pausar, {THIRD}")
    app.until("the row pauses", lambda: app.sees(f"Reanudar, {THIRD}"))
    expect(edges("Reanudar") == before, f"as wide as before: {before}, now {edges('Reanudar')}")
    app.click("Pausar cola")
    app.until("it can be forced", lambda: app.sees(f"Forzar descarga, {THIRD}"))
    before = edges("Forzar descarga")
    app.click(f"Reanudar, {THIRD}")
    app.until("it is in line with the queue", lambda: not app.sees(f"Reanudar, {THIRD}"))
    expect(edges("Forzar descarga") == before, "forcing it does not come under the hand")
    app.send("away")
    app.until("once the hand leaves, no empty place", lambda: edges("Forzar descarga")[0] > before[0])

    # Of those that go on at the same time, one press pauses one too.
    for title in (FIRST, SECOND, THIRD):
        one = count(app, f"SELECT id FROM download WHERE number = 4 AND anime_title = '{title}'")
        app.js(f"app.downloads.forceTask({one})")
    app.until("the three go on", lambda: len(line_of(app, "También descargando")) == 2)
    first, following = line_of(app, "También descargando")
    time.sleep(0.6)  # as long as a press is lost after a series comes
    x, y, width, height = app.find(f"Pausar, {first}")[0]["box"]
    app.step(at=[x + width / 2, y + height / 2], ms=200)
    app.step(button="down")
    app.step(button="up")
    app.wait("app.downloads.active.count === 1")
    app.step(ms=250)  # the next one has glided to its place
    app.step(button="down")
    app.step(button="up")
    time.sleep(0.5)
    app.settle()
    expect("paused" in states(app, first).values(), "the one pressed pauses")
    expect("paused" not in states(app, following).values(), "and the next one goes on")


@flow("downloads-offline", variant="offline", transfers=True)
def downloads_offline(app):
    """Without a connection the band says so and has the button: each episode only until when."""
    app.page("Descargas")
    title = "Nagisa no Orchestra"
    app.click(f"Descargar, {title}")
    app.until("the band", lambda: app.sees("Reintentar"))
    app.click(f"Ver episodios de {title}")
    app.until("its episodes", lambda: len(app.find(like="Episodio ", role="ListItem")) == 6)
    for episode in app.find(like="Episodio ", role="ListItem"):
        expect("En espera · se reintenta a las " in episode["labels"][0], f"until when, not {episode['labels']}")
    expect(not app.find(like="Reintentar ahora, Episodio "), "one button for all")
    expect(not app.find(like="Pausar, Episodio "), "and none in its place")
    app.click("Más opciones, Episodio 6")
    expect(app.sees("Reintentar ahora", role="MenuItem"), "in its menu, all of it")


@flow("downloads-foot", transfers=True, prepare=slow_downloads)
def downloads_foot(app):
    """The bar at the foot from the first press to the end: without connection it says so and goes on
    by itself, and what has just finished is said before it goes."""
    app.js(f"app.library.downloadPendingOf('{slugify(FIRST)}')")
    foot = {"like": "Descargas: ", "role": "Button"}

    def said():
        return next((label for row in app.find(**foot) for label in row["labels"]), "")

    app.until("it says what it downloads", lambda: "Descargando " in said())
    app.run.away = True
    app.until("it says that there is no connection",
              lambda: "Sin conexión · se reanuda al volver" in said(), 60)  # fmt: skip
    app.page("Descargas")
    expect(app.sees(like="Sin conexión · se reanuda al volver"), "the series on top too")
    app.page("Biblioteca")
    app.run.away = False
    app.until("it goes on by itself", lambda: "Descargando " in said())
    app.run.gate.set()
    app.until("what has just finished", lambda: said().endswith(("descargado", "descargados")), 60)
    expect(not app.sees("Pausar cola"), "nothing to pause any more")
    app.until("and it goes", lambda: not app.find(**foot), 20)


@flow("downloads-forced", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_forced(app):
    """The episode forced says so, with its still and in the table, once in each."""
    queue_three(app)
    app.click(f"Ver episodios de {FIRST}")
    app.click(like="Episodio 2", role="ListItem", right=True)
    app.choose("Forzar descarga")
    app.until("a second one transfers", lambda: states(app, FIRST).get(2) == "downloading")
    expect(app.sees("Forzada", type="StateChip", in_={"type": "EpisodeLine", "nth": 1}), "its chip")
    episodes_as(app, "Compacta")
    app.until("the episodes in a table", lambda: app.sees("Ep. 2"))
    line = {"type": "EpisodeLine", "nth": 1}
    expect(len(app.find(like="Forzada · ", in_=line)) == 1, "said in its line, once")
    expect(not app.sees("Forzada", type="StateChip", in_=line), "and without the chip")
    expect(not app.sees(like="Forzada", in_={"type": "EpisodeLine", "nth": 0}), "only in its line")


def told(app):
    """The notice on view, whole."""
    return app.js("text", id="Toast.label") if app.sees("Deshacer") else ""


@flow("adding", transfers=True, prepare=slow_downloads,
      settings={"downloads/enqueueStartsQueue": "false", "downloads/concurrent": "1"})  # fmt: skip
def adding(app):
    """Added for later from the page of a work: said once with its way out and its undo, and in
    Descargas under the queue until it is started, one, a series, or all at its hour."""
    later = series_of("Más tarde")

    def held(title):
        return count(app, f"SELECT COUNT(*) FROM download WHERE anime_title = '{title}' AND paused_with_all = 2")

    def add(title, entry):
        app.anime(title)
        app.click("Más opciones")
        app.choose(entry)

    add(SECOND, "Añadir vistos a descargas (4)")
    app.until("it says what went in", lambda: told(app) == f"4 episodios de {SECOND} en Descargas, para más tarde")
    app.click("Deshacer")
    app.until("Deshacer takes them out", lambda: not states(app, SECOND))
    add(SECOND, "Añadir vistos a descargas (4)")
    app.click("Descargar", name="noticeWayOut")
    app.until("the way out starts them", lambda: "downloading" in states(app, SECOND).values())
    expect(told(app) == f"4 episodios de {SECOND} en cola", f"and says so, not {told(app)}")
    add(FIRST, "Añadir también los vistos a descargas (8)")
    add(THIRD, "Añadir vistos a descargas (12)")

    app.page("Descargas")
    app.until("both under the queue", lambda: line_of(app, "Más tarde") == [FIRST, THIRD])
    app.js("app.downloads.windowShown = true")
    app.until("how much they take", lambda: re.fullmatch(
        r"20 episodios · [\d,]+ .B", app.js("app.later.summary")))  # fmt: skip
    expect(held(FIRST) == 8 and held(THIRD) == 12, "and nothing of them started")

    def end(label):
        x, _, width, _ = app.find(label)[0]["box"]
        return x + width

    expect(end("Más opciones de Más tarde") == end(f"Más opciones de {FIRST}"), "its «⋯» over those of its rows")
    expect(end("Descargar todo (20)") == end(f"Descargar, {FIRST}"), "and what downloads all over what downloads one")
    app.click("Pausar cola")
    app.click("Reanudar cola")
    expect(held(FIRST) == 8 and held(THIRD) == 12, "the queue is another thing")

    # One episode by its menu, forced: that one alone, over the only place there is.
    app.click(like=f"{FIRST},", role="Button", in_=later)
    app.click(like="Episodio 2,", role="ListItem", right=True)
    app.choose("Forzar descarga")
    app.until("it transfers beside the other", lambda: states(app, FIRST).get(2) == "downloading")
    expect(held(FIRST) == 7, "and only it")
    app.js("hide()", type="Toast")  # it covers the next row in this window
    app.click(like="Episodio 3,", role="ListItem", right=True)
    app.choose("Quitar de Más tarde")
    app.until("out", lambda: 3 not in states(app, FIRST))
    app.click("Deshacer")
    app.until("and back", lambda: held(FIRST) == 7)

    app.click(f"Descargar, {FIRST}")
    app.until("the series goes to the queue", lambda: held(FIRST) == 0)
    app.until("the other one waits", lambda: line_of(app, "Más tarde") == [THIRD])
    app.click("Empezar a las…")
    app.click(like="Inicio, hora", role="EditableText")
    app.type("5")
    app.key("Tab")

    def day(hour):
        return "Hoy" if app.js("app.downloads.startMinute(Date.now())") < hour * 60 else "Mañana"

    expect(app.sees(f"{day(5)} a las 05:00"), "which day that is")
    app.js("app.downloads.pauseQueue()")
    app.until("with the queue paused, what it does", lambda: app.sees(f"Pasan a la cola {day(5).lower()} a las 05:00"))
    app.js("app.downloads.resumeAll()")
    app.until("and going again", lambda: app.sees(f"{day(5)} a las 05:00"))
    app.key("Esc")
    expect(app.sees("Empezar a las…"), "looked at and left, it has no hour")
    app.click("Empezar a las…")
    app.click("Aplicar la hora")
    app.until("its hour is said", lambda: app.sees("Empiezan a las 23:00"))
    app.click("Empiezan a las 23:00")
    app.click(like="Inicio, minutos", role="EditableText")
    app.type("7")
    app.js("clicked()", label="Aplicar la hora")  # as a screen reader does: the keyboard stays in the field
    app.until("what was being written as it was applied", lambda: app.sees("Empiezan a las 23:07"))
    app.click("Empiezan a las 23:07")
    app.click("Quitar la hora")
    app.until("without it", lambda: app.sees("Empezar a las…"))
    app.click("Más opciones de Más tarde")
    app.choose("Quitar todo")
    app.until("nothing left there", lambda: not app.sees("Más tarde", role="Heading"))
    app.click("Deshacer")
    app.until("all of it back", lambda: held(THIRD) == 12)
    app.click(f"Descargar, {THIRD}")
    app.until("all in line", lambda: held(THIRD) == 0 and not app.sees("Más tarde", role="Heading"))


@flow("adding-keyboard", transfers=True, prepare=slow_downloads,
      settings={"downloads/enqueueStartsQueue": "false"})  # fmt: skip
def adding_keyboard(app):
    """The same without a mouse, from the page of the work to the hour of what waits."""
    def held(title):
        return count(app, f"SELECT COUNT(*) FROM download WHERE anime_title = '{title}' AND paused_with_all = 2")

    def to(label):
        for _ in range(60):
            if label in app.focus()["labels"]:
                return
            app.key("Tab")
        raise Failure(f"the keyboard never gets to {label}")

    app.anime(FIRST)
    to("Añadir restantes a descargas (5)")
    app.key("Return")
    app.until("for later", lambda: held(FIRST) == 5)
    app.anime(THIRD)
    to("Más opciones")
    app.key("Return")
    for _ in range(12):
        if "Añadir vistos a descargas (12)" in app.focus()["labels"]:
            break
        app.key("Down")
    app.key("Return")
    app.until("the watched ones too", lambda: held(THIRD) == 12)

    app.page("Descargas")
    app.until("both under the queue", lambda: line_of(app, "Más tarde") == [FIRST, THIRD])
    to("Empezar a las…")
    app.key("Return")
    to("Inicio, hora")
    app.type("4")
    app.key("Return")
    to("Aplicar la hora")
    app.key("Space")
    app.until("its hour is said", lambda: app.sees("Empiezan a las 04:00"))
    to(f"Descargar, {FIRST}")
    app.key("Space")
    app.until("the series goes to the queue", lambda: held(FIRST) == 0)
    expect(held(THIRD) == 12, "the other one waits")
    app.until("the keyboard on what is left there", lambda: app.focus()["labels"][0].startswith(THIRD))
    to(f"Más opciones de {THIRD}")
    app.key("Return")
    for _ in range(12):
        if "Quitar de Más tarde" in app.focus()["labels"]:
            break
        app.key("Down")
    app.key("Return")
    app.until("out of there", lambda: held(THIRD) == 0)
    app.until("the keyboard on something of the page", lambda: app.focus()["shown"])
    app.key("Ctrl+z")
    app.until("and back", lambda: held(THIRD) == 12)


@flow("adding-waits", transfers=True, prepare=slow_downloads,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def adding_waits(app):
    """In a queue the person paused, what goes in says that it waits, and the way to go on."""
    app.js(f"app.library.downloadPendingOf('{slugify(FIRST)}')")
    app.until("it says why it waits", lambda: told(app) == f"5 episodios de {FIRST} en cola. La cola está en pausa")
    expect(set(states(app, FIRST).values()) == {"queued"}, "and it waits")
    app.click("Reanudar cola", name="noticeWayOut")
    app.until("the queue goes on", lambda: "downloading" in states(app, FIRST).values())


@flow("adding-full", transfers=True, prepare=queue_more_than_fits,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def adding_full(app):
    """On a disk without room for it, it goes in all the same: said, with the way to what can go."""
    app.js(f"app.library.downloadPendingOf('{slugify(FIRST)}')")
    app.until("it says what does not fit", lambda: re.fullmatch(
        f"5 episodios de {re.escape(FIRST)} en cola. La cola está en pausa. "
        r"No cabe todo en el disco. Faltan aprox. [\d.,]+ GB", told(app)))  # fmt: skip
    expect(set(states(app, FIRST).values()) == {"queued"}, "and it waits")
    app.click("Almacenamiento", name="noticeWayOut")
    app.until("on what can be cleaned", lambda: where(app) == "Ajustes, storage")


@flow("moving-to-later", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def moving_to_later(app):
    """Out of the queue without losing what they have: a series, an episode, or all from its page."""
    def held(title):
        return count(app, f"SELECT COUNT(*) FROM download WHERE anime_title = '{title}' AND paused_with_all = 2")

    move = "Mover a Más tarde"
    queue_three(app)
    app.click(like=f"{THIRD},", role="Button", in_=series_of("A continuación"), right=True)
    app.choose(move)
    app.until("it says so", lambda: told(app) == "12 episodios movidos a Más tarde")
    expect(held(THIRD) == 12 and line_of(app) == [SECOND], "only that one out of the queue")
    app.click("Deshacer")
    app.until("back in its place", lambda: held(THIRD) == 0 and line_of(app) == [SECOND, THIRD])

    # The one that transfers stops with what it has, and the next one goes.
    app.click(f"Ver episodios de {FIRST}")
    app.click(like="Episodio 1", role="ListItem", right=True)
    app.choose(move)
    app.until("it says so", lambda: told(app) == "Movido a Más tarde")
    app.until("another one goes", lambda: states(app, FIRST).get(2) == "downloading")
    expect(states(app, FIRST).get(1) == "paused" and held(FIRST) == 1, "and it waits")
    app.click("Deshacer")
    app.until("back", lambda: held(FIRST) == 0)

    app.anime(FIRST)
    app.click("Más opciones")
    app.choose(move)
    app.until("all of it", lambda: held(FIRST) == 8)
    expect(told(app) == "8 episodios movidos a Más tarde", f"said the same, not {told(app)}")
    app.until("the next series goes", lambda: "downloading" in states(app, SECOND).values())
    app.click("Más opciones")
    expect(not app.sees(move, role="MenuItem"), "nothing more to move")
    app.key("Esc")
    app.key("Ctrl+z")
    app.until("back in the queue", lambda: held(FIRST) == 0)

    app.click("Más opciones")
    app.choose(move)
    app.until("all of it again", lambda: held(FIRST) == 8)
    app.click("Más opciones")
    app.choose("Elegir episodios…")
    app.settle()
    bar, notice = (app.find(type=kind)[0]["box"] for kind in ("SelectionBar", "Toast"))
    expect(notice[1] + notice[3] <= bar[1], f"the notice over the bar of the chosen ones, not {notice} on {bar}")
    app.key("Esc")
    app.page("Descargas")
    whole = lambda: app.sees("Descargar todo (8)")  # noqa: E731
    expect(not whole(), "with one work alone there, its row says it all")
    app.js("laterFolded = true", name="downloadsPage")
    app.until("folded, its heading does", whole)


@flow("anime-steady", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def anime_steady(app):
    """Downloading from the page of a work moves neither its title nor its button, in any state of
    the downloads, with either word of the setting, at any width, with the bar of the downloads below
    or without it. What is under them moves only for the figures that come, and glides."""
    view = rows_of("Episodios")
    widths = range(820, 1921, 20)
    height = 768

    def places():
        """Title and button at each width: a frame for each, which sends the window to the next."""
        app.js(f"window.width = {widths[0]}; window.height = {height}")
        app.settle()
        code = f"""(() => {{
            const window = root.Window.window, width = window.contentItem.width
            const tools = root.tools ?? root.parent.children[1].children[0].item
            if (width === window.width)
                window.width = Math.min(width + {widths.step}, {widths[-1]})
            return [width, ...[title, tools].map(item => item.mapToItem(null, 0, 0).y)]
        }})()"""
        at = {}
        while widths[-1] not in at:
            seen = {width: tuple(ys) for width, *ys in app.frames(code, name="pageTitle")}
            if seen.keys() <= at.keys():
                break  # Windows makes no window wider than its screen, 1024 at GitHub
            at |= seen
        reached = [width for width in widths if width <= max(at)]
        expect(reached == sorted(at)[: len(reached)], f"every width, not {sorted(at)}")
        expect(WINDOWS or reached == list(widths), f"all of them, not {sorted(at)}")
        return at

    moved = []
    # Without figures, with them, with one episode left, a film, and one outside the library.
    for starts, titles in (("true", ("Origami Senki", "Tōdai no Futari", "Mizu no Kioku")),
                           ("false", ("Origami Senki", "Midori no Senro", "Kinmokusei"))):  # fmt: skip
        app.js(f"app.settings.enqueueStartsQueue = {starts}")
        for title in titles:
            app.anime(title)
            app.until("its page", lambda: app.js("page.view.loaded && page.view.batchDownloadText !== ''", **view))
            was, said = places(), {app.js("page.view.primaryText", **view)}
            for step in ("downloadUnwatched", "start", "pauseSeries", "resumeSeries"):
                if step == "start":
                    if not app.js("page.view.batchDownloadText", **view):
                        continue  # they started with the first press
                    time.sleep(0.5)  # not the second press of a double one
                    step = "downloadUnwatched"
                app.js(f"page.view.{step}()", **view)
                now = places()
                said.add(app.js("page.view.primaryText", **view))
                expect(now.keys() == was.keys(), f"the same widths, not {sorted(now)}")
                off = [width for width in was if now[width] != was[width]]
                if off:
                    moved.append(f"{title} starts={starts} {step}: at {off}, {was[off[0]]} -> {now[off[0]]}")
            expect(len(said) > 1 or app.js("page.view.primaryText", **view).startswith("Ver"),
                   f"{title} to change as it downloads, not {said}")  # fmt: skip
            app.js(f"app.downloads.cancelSeries('{slugify(title)}')")
            if app.sees(type="Toast"):
                app.js("hide()", type="Toast")
            app.until("no bar", lambda: not app.js("app.downloads.barVisible"))
    expect(not moved, "nothing moves:\n" + "\n".join(moved))

    # On a narrow window the synopsis is under them: it glides, and only once.
    app.js("window.width = 820; window.height = 700")
    app.anime("Origami Senki")
    app.settle()
    time.sleep(0.2)  # what the page opened with is in its place
    under = "mapToItem(null, 0, 0).y"
    was = app.js(under, type="Synopsis")
    app.js("page.view.downloadUnwatched()", **view)
    seen = [was, *app.frames(under, type="Synopsis")]
    expect(seen == sorted(seen) and seen[-1] > was, f"the synopsis goes down, not {seen}")
    expect(app.theme == "contrast" or max(b - a for a, b in itertools.pairwise(seen)) < (seen[-1] - was) / 2,
           f"it glides, not {seen}")  # fmt: skip


def left_with_an_hour(run, profile):
    slow_downloads(run, profile)
    leave_for_later(run, profile, ("Nagisa no Orchestra", "Kinmokusei"))


@flow("later-missed", transfers=True, prepare=left_with_an_hour,
      settings={"downloads/laterStartMs": "1773856800000"})  # fmt: skip
def later_missed(app):
    """Its hour, 18:00, came with AnimeHub closed: it starts on opening, and it is said why."""
    app.until("it says what started and why", lambda: told(app) == (
        "7 episodios de 2 animes en cola. Empezaban a las 18:00"))  # fmt: skip
    app.page("Descargas")
    app.until("it transfers", lambda: "downloading" in states(app, "Nagisa no Orchestra").values())
    expect(app.js("app.later.count") == 0, "nothing left for later")
    app.click("Deshacer")
    app.until("it waits again", lambda: app.js("app.later.count") == 7)
    expect(app.js("app.later.startMinute") == -1, "now without an hour")


@flow("chosen-to-play")
def chosen_to_play(app):
    """The chosen episodes, in their order, to the playlist: first or last, and one undo."""
    def choose(numbers, entry):
        app.click("Más opciones")
        app.choose("Elegir episodios…")
        for number in numbers:
            show_episode(app, number)
            app.key("Space")
        app.click("Más opciones", in_={"type": "SelectionBar"})
        app.choose(entry)
        expect(not app.sees(in_={"type": "SelectionBar"}), "the selection gone once it is used")

    def order_():
        with contextlib.closing(sqlite3.connect(app.profile / "library.sqlite3")) as db:
            return [int(number) for number, in db.execute("SELECT number FROM up_next ORDER BY position")]

    app.anime(SERIES)
    choose((5, 2), "Añadir a la lista de reproducción")
    app.until("in the order of the series", lambda: order_() == [2, 5])
    expect(told(app) == "2 episodios añadidos a la lista de reproducción", f"it says so, not {told(app)}")
    choose((9, 5), "Reproducir a continuación")
    app.until("ahead of the rest", lambda: order_() == [5, 9, 2])
    app.click("Deshacer")
    app.until("as it was", lambda: order_() == [2, 5])


@flow("downloads-ends", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "4"})  # fmt: skip
def downloads_ends(app):
    """Nobody to go before: with every episode of the series on top coming down, the menu of the
    next one does not offer the front; and with all of it paused by hand, one name to go on."""
    for title, menu, entry in (
        (SECOND, "Más opciones", "Descargar vistos (4)"),
        (THIRD, "Más opciones", "Descargar vistos (12)"),
        (FIRST, "Más opciones", "Descargar también los vistos (8)"),
    ):
        app.anime(title)
        app.click(menu)
        app.choose(entry)
    app.page("Descargas")
    app.until("the first series transfers whole", lambda: set(states(app, SECOND).values()) == {"downloading"})
    app.until("the others wait", lambda: line_of(app) == [THIRD, FIRST])
    app.click(f"Más opciones de {THIRD}")
    expect(app.sees("Mover al final", role="MenuItem"), "to the end, it can go")
    expect(not app.sees("Mover al principio", role="MenuItem"), "to the front, it is there")
    app.key("Esc")
    app.click(f"Más opciones de {FIRST}")
    expect(app.sees("Mover al principio", role="MenuItem"), "the last one can go to the front")
    app.key("Esc")

    for title in (FIRST, THIRD, SECOND):
        app.click(f"Pausar, {title}")
    app.until("all of it is paused", lambda: {
        state for title in (FIRST, SECOND, THIRD) for state in states(app, title).values()
    } == {"paused"})  # fmt: skip
    app.until("nothing is left to pause", lambda: not app.sees("Pausar cola"))
    app.page("Biblioteca")
    expect(app.sees("Reanudar todo", type="ToolButton"), "the bar resumes it all")
    app.page("Descargas")
    app.click("Reanudar todo")
    app.until("everything goes on", lambda: "downloading" in states(app, SECOND).values())
    app.until("and can be paused again", lambda: app.sees("Pausar cola"))


@flow("downloads-hours")
def downloads_hours(app):
    """The hours of the queue, to the minute, taken whole when they are left; ↑ and ↓ go by fives."""
    def part(name):
        return {"like": name, "role": "EditableText"}

    def minutes(name):
        return app.js(f"app.settings.{name}")

    app.page("Descargas")
    app.click(name="scheduleTriggerButton")
    app.key("Esc")
    expect(minutes("scheduleMode") == 0, "opened and closed, it is as it was")
    app.click(name="scheduleTriggerButton")
    app.click("Franja horaria")
    expect(minutes("scheduleMode") == 0, "nothing yet")
    app.click(**part("Inicio, hora"))
    app.type("8")
    app.key("Tab")
    expect("Inicio, minutos" in app.focus()["labels"], f"the minutes next, not {app.focus()}")
    app.type("37")
    app.key("Tab")
    app.key("Tab")
    app.type("27")
    app.key("Up")
    app.key("Up")
    expect(minutes("scheduleMode") == 0, "nothing of it before it is left")
    app.key("Esc")
    expect(minutes("scheduleMode") == 1, "within its hours")
    expect(minutes("scheduleStartMinute") == 8 * 60 + 37, "08:37, as written")
    expect(minutes("scheduleEndMinute") % 60 == 20, "from :27 up the list, to :25 and :20")

    app.click(name="scheduleTriggerButton")
    app.click(**part("Inicio, minutos"))
    app.key("Down")
    app.key("Tab")
    expect(minutes("scheduleStartMinute") == 8 * 60 + 37, "one end alone is not a window")
    app.key("Esc")
    expect(minutes("scheduleStartMinute") == 8 * 60 + 40, "the next five")

    app.click(name="scheduleTriggerButton")
    app.click(**part("Fin, minutos"))
    app.type("99")  # the second figure does not fit in an hour
    app.key("Esc")
    end = minutes("scheduleEndMinute")
    expect(end % 60 == 9, f"what was being written as it was closed, not {end}")

    app.click(name="scheduleTriggerButton")
    app.click(**part("Fin, minutos"))
    app.key("Space")
    app.until("Space opens the list", lambda: app.sees("20", type="ItemDelegate"))
    app.key("Down", "Return")  # from :09, which is in the list while it is what there is
    app.until("the next one of the list", lambda: app.js("to % 60", name="schedulePopup") == 10)
    app.click(**part("Fin, minutos"))
    app.key("Space")
    app.click("20", type="ItemDelegate")
    app.until("the one chosen in the list", lambda: app.js("to % 60", name="schedulePopup") == 20)
    app.key("Esc")
    expect(minutes("scheduleEndMinute") % 60 == 20, "and taken")

    # Hours that begin and end at once are said, and the last good ones stay.
    kept = minutes("scheduleEndMinute")
    app.click(name="scheduleTriggerButton")
    app.js("{ from = 480; to = 480; edited = true }", name="schedulePopup")
    expect(app.sees("El inicio y el fin son la misma hora."), "what is wrong")
    app.key("Esc")
    expect(minutes("scheduleEndMinute") == kept, "nothing of it is taken")
    app.click(name="scheduleTriggerButton")
    expect(not app.sees("El inicio y el fin son la misma hora."), "opened again, the good ones")
    app.click("Empezar a las")
    app.click("Empezar: +2 h")
    expect(minutes("scheduleMode") == 1, "its hours until this is left")
    chosen = app.js("start", name="schedulePopup")
    app.key("Esc")
    expect(minutes("scheduleMode") == 2, "once, from an hour on")
    ahead = app.js("(app.settings.scheduleStartAtMs - Date.now()) / 60000")
    expect(118 < ahead <= 121, f"two hours from now, not {ahead}")
    expect(minutes("scheduleStartAtMs") == chosen, "the very moment that was chosen")

    # To the tray with it open: it is left too.
    app.click(name="scheduleTriggerButton")
    app.click("Siempre", role="RadioButton")
    app.js("visibleChanged(false)")  # a walk's window is never on view: this is all that hiding it says
    app.settle()
    expect(not app.sees("Horario de descargas", role="Heading"), "closed with it")
    expect(minutes("scheduleMode") == 0, "and always again")

    # An hour that is written is its next time, and what is read is what is taken.
    app.click(name="scheduleTriggerButton")
    app.click("Empezar a las")
    here = app.js("app.downloads.startMinute(Date.now())")
    for later, day in ((1, "Hoy"), (0, "Mañana")):
        hour, minute = divmod(here + later, 60)
        app.click(**part("Inicio, hora"))
        app.type(f"{hour:02}")
        app.key("Tab")
        app.type(f"{minute:02}")
        app.key("Tab")
        expect(app.sees(f"{day} a las {hour:02}:{minute:02}, una sola vez"), f"{day}, at {hour}:{minute}")
    app.key("Esc")
    expect(app.sees(like=f"Empieza a las {hour:02}:{minute:02}"), "the same hour on its button")
    ahead = app.js("(app.settings.scheduleStartAtMs - Date.now()) / 60000")
    expect(23 * 60 < ahead <= 24 * 60, f"tomorrow, not in {ahead} minutes")

    # Chosen, it is that moment: past with this open, it is said, and it starts at once.
    app.click(name="scheduleTriggerButton")
    app.click("Empezar: +1 h")
    expect(app.sees(like="Hoy a las"), "in an hour")
    app.js("start -= 61 * 60000", name="schedulePopup")
    expect(app.sees("La hora ya ha pasado: empieza al cerrar"), "it has passed")
    app.key("Esc")
    expect(minutes("scheduleMode") == 0, "started, neither in a minute nor tomorrow")


@flow("downloads-speed")
def downloads_speed(app):
    """The history of the speed: the figures are those of its last reading, the keyboard goes
    through the others, and a press limits it."""
    def said(value):
        return f"{value / 1e6:.1f} MB/s".replace(".", ",") if value >= 1e6 else f"{value // 1000} KB/s"

    def large():
        """What the large figure reads; its name is always the speed of now."""
        return app.js("text", like="Velocidad actual:")

    readings = speeds()
    at = {ago: (total, own) for ago, total, own in readings}
    now, own = at[0]
    app.page("Descargas")
    app.send("speed", readings=readings)
    expect(app.sees(f"Velocidad actual: {said(now)}") and large() == said(now), "the last reading in large")
    expect(app.sees(f"AnimeHub: {said(own)}") and app.sees(f"JDownloader: {said(now - own)}"),
           "whose speed is whose")  # fmt: skip
    told = app.find(like="Gráfica de velocidad:")[0]["labels"]
    peak = said(max(total for total, _ in at.values()))
    expect(any(said(now) in label and f"máximo {peak}" in label for label in told),
           f"the speed and the highest for who hears it, not {told}")  # fmt: skip

    app.js("forceActiveFocus(Qt.TabFocusReason)", like="Gráfica de velocidad:")
    # The newest on view is the one that has been read past already.
    for key, ago in (("Left", 4), ("Left", 6), ("PgUp", 16), ("Right", 14)):
        app.key(key)
        expect(app.sees(f"hace {ago} s"), f"{key} to look {ago} s back")
        expect(large() == said(at[ago][0]), f"what was read {ago} s ago, not {large()}")
    app.key("End")
    expect(large() == said(now) and not app.sees("hace 14 s"), "End to be back at now")
    app.key("Left", "Esc")
    expect(large() == said(now) and not app.sees("hace 4 s"), "Esc too")

    app.key("Return")
    expect(app.js("opened", name="nativeLimitPopup"), "Return to open the limit")
    app.key("Esc")
    expect(not app.js("opened", name="nativeLimitPopup", hidden=True), "Esc to close it")
    expect(any("Gráfica de velocidad" in label for label in app.focus()["labels"]),
           f"the keyboard back on the history, not {app.focus()}")  # fmt: skip


@flow("downloads-still", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_still(app):
    """Reading further down, the page stays still while series go and come above."""
    page = {"type": "QQuickFlickable", "in": {"name": "downloadsPage"}, "nth": 0}

    def top():
        return app.find(like="Episodio 6", role="ListItem")[0]["box"][1]

    def stays(what):
        expect(abs(top() - seen) <= 1, f"the row where it was once {what}: {seen}, now {top()}")

    queue_three(app)
    if app.sees(type="Toast"):  # on a slow computer it is still over the last row
        app.js("hide()", type="Toast")
        app.until("the notice goes", lambda: not app.sees(type="Toast"))
    app.click(like=f"{THIRD},", role="Button")
    app.until("it unfolds", lambda: app.sees(like="Episodio 6", role="ListItem"))
    time.sleep(0.5)  # nobody reads yet while it unfolds
    for pointer in (True, False):
        app.js("contentY = Math.min(contentHeight - height, 520)", **page)
        app.settle()
        if pointer:
            app.hover(like="Episodio 6", role="ListItem")
        else:
            app.send("away")
        app.settle()
        seen = top()
        expect(0 < seen < 720, f"the row on view, at {seen}")
        app.js(f"app.downloads.cancelSeries('{slugify(SECOND)}')")
        app.until("the series above goes", lambda: not states(app, SECOND))
        stays("the series above it went")
        app.js("app.downloads.undo()")
        app.until("it comes back", lambda: len(states(app, SECOND)) == 4)
        stays("it was back")
    app.run.gate.set()
    app.until("the one on top ends", lambda: set(states(app, FIRST).values()) == {"completed"}, 60)
    stays("the series on top ended")


PICKED = {"type": "ChosenSeries"}
DOWNLOADS = {"type": "QQuickFlickable", "in": {"name": "downloadsPage"}, "nth": 0}


def row(title, section="A continuación"):
    """The row of a series of Descargas."""
    return {"like": f"{title},", "role": "Button", "in_": series_of(section)}


def picked(app):
    """The series that say they are chosen, on top or in a section."""
    return {title for title in (FIRST, SECOND, THIRD)
            for one in app.find(like=title) if any(said.endswith(", seleccionado") for said in one["labels"])}  # fmt: skip


@flow("downloads-select", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_select(app):
    """Several series chosen with the pointer, and one action for all of them."""
    def tops():
        """Where everything of the page is, to see that nothing moves."""
        return [app.find(**row(title))[0]["box"] for title in (SECOND, THIRD)] + [
            app.js("contentY", **DOWNLOADS)]

    queue_three(app)

    # Without choosing, a click unfolds as ever, and the bar is not even there.
    app.click(**row(THIRD))
    app.until("it unfolds", lambda: app.sees(like="Episodio 12", role="ListItem"))
    app.click(**row(THIRD))
    app.until("and folds", lambda: not app.sees(like="Episodio 12", role="ListItem"))
    expect(not app.sees(**PICKED), "no bar")

    before = tops()
    app.click(f"Seleccionar {SECOND}")
    app.until("the bar says it", lambda: app.sees("1 anime", in_=PICKED))
    expect(picked(app) == {SECOND}, f"that one chosen, not {picked(app)}")
    app.until("nothing moved", lambda: tops() == before)
    app.click(**row(THIRD))
    expect(picked(app) == {SECOND, THIRD}, "a click chooses now")
    expect(not app.sees(like="Episodio 12", role="ListItem"), "and does not unfold")
    app.click(**row(SECOND))
    expect(picked(app) == {THIRD}, "and lets go")

    # Its arrow unfolds as ever, and only the bar acts: not the buttons of each, on top either.
    arrow = {"id": "SeriesRow.unfold", "in_": {"type": "SeriesRow", "nth": 1}}
    app.click(**arrow)
    app.until("it unfolds", lambda: app.sees(like="Episodio 12", role="ListItem"))
    expect(picked(app) == {THIRD}, "the same one chosen")
    for button in (f"Más opciones de {THIRD}", "Pausar, Episodio 12"):
        expect(not any(one["enabled"] for one in app.find(button)), f"«{button}» out of the way")
    expect(app.js("opacity", id="EpisodeLine.actions", nth=0) == 0, "and out of sight")
    expect([app.sees(f"{what} {FIRST}") for what in ("Pausar,", "Más opciones de", "Ver episodios de")]
           == [False, False, True], "on top, only its episodes")  # fmt: skip
    app.click(**arrow)
    app.until("and folds", lambda: not app.sees(like="Episodio 12", role="ListItem"))
    app.press(type="Picture", in_={"type": "LeadSeries"})
    expect(picked(app) == {FIRST, THIRD}, "the cover on top is chosen as any row")
    app.press(type="Picture", in_={"type": "LeadSeries"})
    expect(picked(app) == {THIRD}, "and let go of")
    app.click("Salir de la selección (Esc)")
    app.until("the bar goes", lambda: not app.sees(**PICKED))
    app.until("nothing moved with it either", lambda: tops() == before)

    # Ctrl, and Mayús from the last one; the one on top is one of them.
    app.click(**row(THIRD), held="Ctrl")
    app.click(f"Seleccionar {FIRST}", held="Shift")
    expect(picked(app) == {FIRST, SECOND, THIRD} and app.sees("3 animes", in_=PICKED), "the span of the three")
    expect(not app.sees("Seleccionar todo", in_=PICKED), "nothing more to choose")
    app.key("Esc")
    app.press(type="Picture", held="Ctrl", in_={"type": "LeadSeries"})
    expect(picked(app) == {FIRST}, "with Ctrl from the start")
    app.click("Seleccionar todo", in_=PICKED)
    expect(picked(app) == {FIRST, SECOND, THIRD}, "from the one on top, with those that follow it")
    app.click("Pausar", role="Button", in_=PICKED)
    app.until("the three pause", lambda: all(
        set(states(app, title).values()) == {"paused"} for title in (FIRST, SECOND, THIRD)))  # fmt: skip
    app.until("they can go on", lambda: app.sees("Reanudar", role="Button", in_=PICKED))
    expect(not any(one["enabled"] for one in app.find("Pausar", role="Button", in_=PICKED)), "and not stop again")
    expect(picked(app) == {FIRST, SECOND, THIRD}, "still chosen")
    app.click("Reanudar", role="Button", in_=PICKED)
    app.until("one goes on", lambda: "downloading" in states(app, FIRST).values())
    app.key("Esc")
    app.until("none chosen", lambda: not picked(app) and not app.sees(**PICKED))

    app.click(**row(THIRD), held="Ctrl")
    app.click("Mover al principio", role="Button", in_=PICKED)
    app.until("ahead of the other", lambda: line_of(app) == [THIRD, SECOND])
    expect(picked(app) == {THIRD}, "it goes on chosen where it went")
    app.click("Más opciones", in_=PICKED)
    app.choose("Mover al final")
    app.until("behind it again", lambda: line_of(app) == [SECOND, THIRD])

    for back in (True, False):
        app.click(**row(SECOND), held="Ctrl")
        if not back:
            app.click(**row(THIRD))
        app.until("the two of them", lambda: picked(app) == {SECOND, THIRD})
        app.click("Más opciones", in_=PICKED)
        app.choose("Mover a Más tarde")
        app.until("said once", lambda: told(app) == "16 episodios movidos a Más tarde")
        app.until("both there", lambda: line_of(app, "Más tarde") == [SECOND, THIRD])
        app.until("gone from the line, none is chosen", lambda: not app.sees(**PICKED))
        if back:
            app.click("Deshacer")
            app.until("both back at once, in their places", lambda: line_of(app) == [SECOND, THIRD])
    app.click(f"Seleccionar {FIRST}")
    app.until("the notice over the bar", lambda: (
        lambda notice, bar: notice[1] + notice[3] <= bar[1]
    )(*(app.find(type=kind)[0]["box"] for kind in ("Toast", "ChosenSeries"))))  # fmt: skip
    app.click(**row(SECOND, "Más tarde"), right=True)
    app.choose("Seleccionar")
    expect(picked(app) == {SECOND}, "choosing in a section lets go of the other")
    app.click("Seleccionar todo", in_=PICKED)
    expect(picked(app) == {SECOND, THIRD}, "all of this one, and only of it")
    app.click("Descargar (16)", in_=PICKED)
    app.until("both in line", lambda: line_of(app) == [SECOND, THIRD])
    app.until("and none chosen", lambda: not app.sees(**PICKED))

    # Nothing of them is on the disk: taken out at once, and back at once.
    app.click(f"Seleccionar {FIRST}")
    app.click(**row(SECOND))
    app.click(**row(THIRD))
    app.click("Más opciones", in_=PICKED)
    app.choose("Cancelar 24 episodios")
    app.until("the three go", lambda: not any(states(app, title) for title in (FIRST, SECOND, THIRD)))
    app.until("and the bar", lambda: not app.sees(**PICKED))
    expect(told(app) == "3 animes quitados", f"said once, not {told(app)}")
    app.key("Ctrl+z")
    app.until("Ctrl+Z brings the three back", lambda: [
        len(states(app, title)) for title in (FIRST, SECOND, THIRD)] == [8, 4, 12])  # fmt: skip


@flow("downloads-select-steady", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_select_steady(app):
    """Pausing and going on with the chosen ones moves nothing under the hand, neither of the bar nor
    of what is on top of the page, and a second press does nothing else."""
    queue_three(app)
    ours = (FIRST, SECOND, THIRD)

    def box(*label, **on):
        return [round(side) for side in app.find(*label, **on)[0]["box"]]

    def on_top():
        return [box(name="heroEpisodesToggle"), box(type="ProgressBar", in_={"type": "LeadSeries"}),
                app.find(like="A continuación", role="Heading")[0]["box"][1]]  # fmt: skip

    def twice(action, done):
        """Two presses in a row; what is pressed stays, and says no more."""
        app.settle()
        place, page = box(action, role="Button", in_=PICKED), on_top()
        x, y, width, height = place
        app.step(at=[x + width / 2, y + height / 2], ms=200)
        for _ in range(2):
            app.step(button="down")
            app.step(button="up")
            app.step(ms=150)
        app.until(f"after «{action}»", done)
        time.sleep(0.5)
        app.settle()
        expect(box(action, role="Button", in_=PICKED) == place, f"«{action}» at {place}, not "
               f"{box(action, role='Button', in_=PICKED)}")  # fmt: skip
        expect(not app.find(action, role="Button", in_=PICKED)[0]["enabled"], f"«{action}» with nothing more to do")
        expect(on_top() == page, f"the page still at {page}, not {on_top()}")
        expect(done(), f"one press of «{action}»")

    def centred():
        x, _, width, _ = box(**PICKED)
        return abs(x + width / 2 - app.js("width", name="downloadsPage") / 2) <= 1

    for width in (1366, 820):
        app.js(f"window.width = {width}; window.height = 768")
        app.settle()
        before = on_top()
        app.click(f"Seleccionar {FIRST}")
        app.settle()
        expect(on_top() == before, f"choosing leaves all at {before}, not {on_top()}")
        expect(not app.sees(like="Pausar, ", in_={"type": "LeadSeries"}), "the bar is the one that acts")
        app.click("Seleccionar todo", in_=PICKED)
        expect(app.sees("3 animes", in_=PICKED), "the three")
        twice("Pausar", lambda: all(set(states(app, title).values()) == {"paused"} for title in ours))
        twice("Reanudar", lambda: not any("paused" in states(app, title).values() for title in ours))
        app.send("away")
        app.until("once the hand leaves, only what can be done", lambda: not app.sees(
            "Reanudar", role="Button", in_=PICKED) and app.sees("Pausar", role="Button", in_=PICKED))  # fmt: skip
        expect(centred(), "in the middle again")
        app.key("Esc")
        app.until("none chosen", lambda: not app.sees(**PICKED))
        expect(on_top() == before, f"and so does letting go of them: {on_top()}")

    # The keyboard after the pointer, which is still in the bar: what it pressed has no hand on it now.
    app.js("window.width = 1366")
    app.settle()
    app.click(**row(SECOND), held="Ctrl")
    app.click("Pausar", in_=PICKED)
    hands_on(app, PICKED, "Reanudar", "Más opciones")
    hands_on(app, PICKED, "Pausar", "Reanudar")


def half_downloaded(run, profile):
    """Three series in pause, the first two with an episode half way."""
    with sqlite3.connect(profile / "library.sqlite3") as db:
        for order, (title, number, done) in enumerate(
            ((FIRST, 1, 40), (FIRST, 2, 0), (SECOND, 3, 25), (THIRD, 1, 0), (THIRD, 2, 0)), 1
        ):
            db.execute(
                "INSERT INTO download (slug, number, anime_title, state, target_path, bytes_done, bytes_total,"
                " queue_order, created_at, updated_at) VALUES (?, ?, ?, 'paused', ?, ?, 100000000, ?, ?, ?)",
                [slugify(title), number, title, (profile / "downloads" / title / f"{number}.mp4").as_posix(),
                 done * 1000000, order, order, order],
            )  # fmt: skip
    db.close()


@flow("downloads-select-low")
def downloads_select_low(app):
    """The keyboard never goes under the bar, down to the last row of the page."""
    app.page("Descargas")
    app.click(**row("Tatami to Uchūsen"), held="Ctrl")
    app.key("Down", "Down", "Shift+Space")
    expect(app.sees("3 animes", in_=PICKED), "a span with Mayús, with the one between")
    app.key("Space", "Up", "Space", "Up")
    expect(app.sees("1 anime", in_=PICKED), "and out one by one")

    bar = app.find(**PICKED)[0]["box"]
    seen = []
    while len(seen) < 20:
        app.key("Down")
        focus = app.focus()
        if focus["labels"][0] in seen:
            break
        seen.append(focus["labels"][0])
        expect(focus["box"][1] + focus["box"][3] <= bar[1], f"{seen[-1]} over the bar, not at {focus['box']}")
    expect(seen[-1].startswith("Suna no Tokei,"), f"down to the last one, not {seen}")
    expect(app.sees("1 anime", in_=PICKED), "and walking chooses nothing")

    # At the end of the page the bar has its own room, which stays under what is read once it goes.
    def last():
        return app.find(**row("Suna no Tokei", "Completadas"))[0]["box"]

    tall = app.js("contentHeight", **DOWNLOADS)
    app.scroll(DOWNLOADS)
    end = last()
    expect(end[1] + end[3] <= bar[1], "the last row over the bar")
    app.key("Esc")
    app.until("the bar goes", lambda: not app.sees(**PICKED))
    expect(last() == end, f"nothing moved with it, from {end} to {last()}")
    app.scroll(DOWNLOADS, 0.5)
    app.until("the room goes out of sight", lambda: app.js("contentHeight", **DOWNLOADS) == tall - 44)
    app.scroll(DOWNLOADS)
    before = last()
    app.click(**row("Suna no Tokei", "Completadas"), held="Ctrl")
    app.until("chosen at the very end", lambda: app.sees("1 anime", in_=PICKED))
    expect(last() == before, f"nothing moves as it comes, from {before} to {last()}")


@flow("downloads-select-force", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_select_force(app):
    """With the queue in pause, the chosen ones start all the same."""
    queue_three(app)
    app.click("Pausar cola")
    app.until("it pauses", lambda: app.sees("Reanudar cola"))
    app.click(**row(SECOND), held="Ctrl")
    app.click(**row(THIRD))
    app.click("Más opciones", in_=PICKED)
    expect(not app.sees("Reintentar ahora", role="MenuItem"), "nothing waits to try again")
    app.choose("Forzar descarga")
    app.until("the two of them, whole", lambda: all(
        app.sees(like=f"{number} forzadas") for number in (4, 12)))  # fmt: skip
    app.until("and they transfer", lambda: "downloading" in states(app, SECOND).values())
    expect(set(states(app, FIRST).values()) <= {"queued", "paused"}, "not the other one")
    app.click("Más opciones", in_=PICKED)
    expect(not app.sees("Forzar descarga", role="MenuItem"), "nor again")


# What the sections of Descargas show, from above: [title, top, height].
SHOWN = """JSON.stringify([0, 1, 2, 3].map(at => parts[at]).filter(part => part.visible).reduce((all, part) =>
    all.concat([part.children[0]], Array.from({ length: part.repeater.count }, (_, row) => part.repeater.itemAt(row))), [])
    .filter(one => one?.visible && one.opacity > 0).map(one => [one.title, topOf(one), one.headHeight ?? one.height]))"""


def long_queue(run, profile):
    """A queue in pause of nine series with something of each downloaded, what was left for later and
    ten finished ones."""
    leave_for_later(run, profile)
    with sqlite3.connect(profile / "library.sqlite3") as db:
        kept = {title for title, in db.execute("SELECT DISTINCT anime_title FROM download")}
        titles = [title for title in run.library.by_title if title not in kept][:19]
        for order, title in enumerate(titles, 1):
            for number in (1, 2):
                done = order > 9
                db.execute(
                    "INSERT INTO download (slug, number, anime_title, state, target_path, bytes_done, bytes_total,"
                    " queue_order, created_at, updated_at, finished_at) VALUES (?, ?, ?, ?, ?, ?, 100000000, ?, ?, ?, ?)",
                    [slugify(title), number, title, "completed" if done else "paused",
                     (profile / "downloads" / title / f"{number}.mp4").as_posix(),
                     100000000 if done else 40000000 * (number == 1), order, order, order, order if done else None],
                )  # fmt: skip
    db.close()


def series_in(app, section):
    """All the series of a section of Descargas, from above."""
    found = app.find(like="Seleccionar ", role="CheckBox", in_=series_of(section))
    return [one["labels"][0].removeprefix("Seleccionar ") for one in found]


@flow("downloads-select-room", transfers=True, prepare=long_queue,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def downloads_select_room(app):
    """As several leave at once, and as they come back, what is under them goes with them: no series
    is ever written over another."""
    def moves(start, after):
        """Every frame of it, with what comes next in the page."""
        start()
        way = [json.loads(frame) for frame in app.frames(SHOWN, 32, name="downloadsPage")]
        for step, frame in enumerate(way):
            for (one, top, height), (other, next_top, _) in itertools.pairwise(frame):
                expect(next_top >= top + height - 1, f"{other} under {one} in frame {step}, not {next_top - top}")
        under = [next(top for title, top, _ in frame if title == "Más tarde") for frame in way]
        expect(under in (sorted(under), sorted(under, reverse=True)), f"one way, not {under}")
        expect(len(set(under)) >= 8 or app.theme == "contrast", f"it goes there, not {under}")
        app.settle()
        expect(app.js("contentY", **DOWNLOADS) == at, "the page stays")
        now = series_in(app, "A continuación")
        expect(now == after, f"{after} at the end, not {now}")

    def press(label):
        x, y, width, height = app.find(label, role="Button")[0]["box"]
        app.step(at=[x + width / 2, y + height / 2])
        app.step(button="down", ms=1)
        return lambda: app.step(button="up", ms=1)

    app.page("Descargas")
    whole = series_in(app, "A continuación")
    expect(len(whole) == 8, f"eight in line, not {whole}")
    for chosen in (whole[1:3], whole[::2] + whole[5:6], whole):
        app.click(**row(chosen[0]), held="Ctrl")
        for title in chosen[1:]:
            app.click(f"Seleccionar {title}")
        app.js(f"contentY = {app.js('topOf(parts[1])', name='downloadsPage')} - 100", **DOWNLOADS)
        app.settle()
        at = app.js("contentY", **DOWNLOADS)
        app.key("Delete")
        asked = next(one["labels"][0] for one in app.find(like="Cancelar ", role="Button"))
        moves(press(asked), [title for title in whole if title not in chosen])
        moves(lambda: app.send("key", text="Ctrl+z", quick=True), whole)


@flow("downloads-select-empty", transfers=True, prepare=long_queue,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def downloads_select_empty(app):
    """A whole section taken out by keyboard: the page stays, the keyboard goes to what is next to it
    and not to what acts on all of the queue, and «Deshacer» brings it back in view."""
    def on():
        return next(iter((app.focus() or {}).get("labels", [])), "")

    def at():
        return app.js("contentY", **DOWNLOADS)

    def in_view(title, section):
        x, top, width, height = app.find(**row(title, section))[0]["box"]
        return 60 <= top and top + height <= app.js("height", **DOWNLOADS)

    def lands(title, section):
        app.until(f"the keyboard on {title}", lambda: on().startswith(f"{title},"))
        app.settle()
        expect(in_view(title, section), f"{title} in view")

    app.page("Descargas")
    later, done = series_in(app, "Más tarde"), series_in(app, "Completadas")
    app.js(f"contentY = {app.js('topOf(parts[2])', name='downloadsPage')} - 200", **DOWNLOADS)
    app.settle()
    before = at()
    app.click(**row(later[0], "Más tarde"), held="Ctrl")
    app.key("Ctrl+A")
    app.key("Delete")
    app.until("all of it goes", lambda: not series_in(app, "Más tarde"))
    lands(done[0], "Completadas")
    expect(at() == before, f"the page where it was, at {before} and not at {at()}")
    app.key("Ctrl+z")
    app.until("it comes back", lambda: series_in(app, "Más tarde") == later)
    expect(in_view(later[0], "Más tarde") and at() == before, f"where it was, not at {at()}")

    # The last one of the page, with nothing after it: what is before it.
    app.click(**row(done[0], "Completadas"), held="Ctrl")
    app.key("Ctrl+A")
    app.key("Delete", "Return")  # one has a video on the disk: out of the list
    app.until("the finished ones go", lambda: not series_in(app, "Completadas"))
    lands(later[-1], "Más tarde")
    app.key("Ctrl+z")
    app.until("back too", lambda: series_in(app, "Completadas") == done)
    app.until("in view", lambda: in_view(done[0], "Completadas") and in_view(done[1], "Completadas"))

    # They go while the question has the keyboard, which it gives back then to a row that is no more.
    app.click(**row(done[0], "Completadas"), held="Ctrl")
    app.key("Ctrl+A")
    app.key("Delete")
    expect(app.sees("Quitar de la lista", role="Button"), "the question")
    app.js(f"app.downloads.forgetEpisodes({[slugify(title) for title in done]}.map("
           "slug => Array.from(app.downloads.finishedOf(slug))).reduce((all, ids) => all.concat(ids)))")  # fmt: skip
    app.until("the finished ones go behind it", lambda: not series_in(app, "Completadas"))
    app.key("Esc")
    lands(later[-1], "Más tarde")
    app.key("Ctrl+z")
    app.until("back once more", lambda: series_in(app, "Completadas") == done)

    # The only one left, by its menu; and from the bar.
    app.click(**row(done[0], "Completadas"), held="Ctrl")
    for title in done[1:-1]:
        app.click(f"Seleccionar {title}")
    app.key("Delete", "Return")
    app.until("one is left", lambda: series_in(app, "Completadas") == done[-1:])
    lands(done[-1], "Completadas")
    app.key("Menu")
    for _ in range(12):
        if on() == "Quitar de la lista":
            break
        app.key("Down")
    app.key("Return")
    app.until("it goes", lambda: not series_in(app, "Completadas"))
    lands(later[-1], "Más tarde")
    app.key("Space", "Ctrl+A")
    for _ in range(60):
        if on() == "Quitar de Más tarde":
            break
        app.key("Tab")
    app.key("Return")
    app.until("none for later", lambda: not series_in(app, "Más tarde"))
    lands(series_in(app, "A continuación")[-1], "A continuación")


def hands_on(app, bar, label, neighbour):
    """Pressed with the keyboard, a button of the bar that has no more use goes, and the keyboard to
    the one next to it, in its frame."""
    for _ in range(80):
        if held(app) == label:
            break
        app.key("Tab")
    expect(held(app) == label, f"the keyboard on «{label}», not on {held(app)}")
    app.key("Return")
    app.until(f"«{label}» goes", lambda: not app.sees(label, role="Button", in_=bar))
    app.settle()
    expect(held(app) == neighbour and app.focus()["framed"],
           f"from «{label}» to «{neighbour}», not {app.focus()}")  # fmt: skip


@flow("downloads-select-bar", transfers=True, prepare=long_queue,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def downloads_select_bar(app):
    """What leaves the bar once pressed with the keyboard leaves it to its neighbour."""
    app.js("window.width = 1366; window.height = 768")
    app.page("Descargas")
    line, done = series_in(app, "A continuación"), series_in(app, "Completadas")
    app.click(**row(line[2]), held="Ctrl")
    app.send("away")
    app.settle()
    hands_on(app, PICKED, "Mover al principio", "Reanudar")
    expect(app.js("window.app.downloads.headerSlug") == slugify(line[2]), "and it does what it says")
    hands_on(app, PICKED, "Seleccionar todo", "Reanudar")
    expect(app.sees(f"{len(line) + 1} animes", in_=PICKED), "all of them, with the one on top")
    hands_on(app, PICKED, "Reanudar", "Más opciones")
    app.key("Esc")
    app.until("none chosen", lambda: not app.sees(**PICKED))

    app.click(**row(done[1], "Completadas"), held="Ctrl")
    app.send("away")
    app.settle()
    hands_on(app, PICKED, "Seleccionar todo", "Quitar…")


@flow("downloads-select-again", transfers=True, prepare=long_queue,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def downloads_select_again(app):
    """What is taken back and out again at once leaves nothing behind, nothing moves while the page is
    out of sight, and the keyboard given to a row is not taken from who has it later."""
    def placed():
        return app.js("parts.every(part => !part.shifting && part.tall === part.due)", name="downloadsPage", hidden=True)

    def still():
        return placed() and app.js("returned === null", name="downloadsPage", hidden=True)

    app.page("Descargas")
    line = series_in(app, "A continuación")
    later = series_in(app, "Más tarde")
    slug = slugify(later[0])
    other = slugify(line[-1])
    app.js(f"window.app.later.remove('{slug}'); window.app.later.catchUp()")
    app.until("it goes", lambda: still() and series_in(app, "Más tarde") == later[1:])
    app.js("contentY = 0", **DOWNLOADS)
    app.js(f"window.undoLast(); window.app.later.remove('{slug}'); window.app.later.catchUp()")
    expect(app.js("returned === null", name="downloadsPage", hidden=True),
           "taking it out again leaves returned null right away")
    app.until("the page rests", still)
    expect(series_in(app, "Más tarde") == later[1:], "out again")
    app.key("Ctrl+z")
    app.until("and back", lambda: still() and series_in(app, "Más tarde") == later)

    app.page("Biblioteca")
    app.js(f"window.app.later.remove('{slug}'); window.app.later.catchUp()")
    expect(placed(), "all of it in its place at once behind another page")
    app.js("window.undoLast()")
    expect(placed(), "and as it comes back")
    app.until("nothing left behind", still)
    app.page("Descargas")
    expect(series_in(app, "Más tarde") == later, "where it was")

    # Its row goes behind a question, and the keyboard to the one next to it.
    app.click(**row(later[0], "Más tarde"), held="Ctrl")
    app.key("Menu")
    app.js(f"window.app.later.remove('{slug}'); window.app.later.catchUp()")
    app.key("Esc")
    app.until("on the next one", lambda: held(app).startswith(f"{later[1]},"))
    app.js("forceActiveFocus(Qt.TabFocusReason)", label="Descargas", role="PageTab")
    app.js("contentY = 0", **DOWNLOADS)
    app.settle()
    app.key("Ctrl+,")
    expect(app.sees(name="settingsDialog"), "Ajustes")
    app.key("Esc")
    app.until("Ajustes closes", lambda: not app.sees(name="settingsDialog"))
    app.settle()
    expect(held(app) == "Descargas", f"the keyboard back on the tab, not on {held(app)}")
    expect(app.js("contentY", **DOWNLOADS) == 0, "without going by the row, which the page would follow")

    # An unrelated series arriving right after undo+remove or during undo settling must not be chased.
    app.js("contentY = 0", **DOWNLOADS)
    app.js(f"window.undoLast(); window.app.later.remove('{slug}'); window.app.later.catchUp();"
           f"window.app.downloads.moveToLater('{other}'); window.app.later.catchUp()")
    app.until("settled after undo+remove+arrival", still)
    expect(app.js("contentY", **DOWNLOADS) == 0, "unrelated arrival after undo+remove does not yank scroll")
    app.js("window.undoLast()")
    app.until("other back in line", lambda: still() and line[-1] in series_in(app, "A continuación"))

    app.js(f"window.app.downloads.cancelSeries('{slugify(line[0])}'); window.app.downloads.catchUp()")
    app.until("top row gone", lambda: still() and line[0] not in series_in(app, "A continuación"))
    app.js("contentY = 0", **DOWNLOADS)
    app.js(f"window.undoLast(); window.app.downloads.moveToLater('{other}'); window.app.later.catchUp()")
    expect(app.js("returned === null || returned.length === 1", name="downloadsPage", hidden=True),
           "unrelated arrival during undo settling is not scooped into returned")
    app.until("settled during undo+arrival", still)
    expect(app.js("contentY", **DOWNLOADS) == 0, "unrelated arrival during undo settling does not yank scroll")


@flow("downloads-select-out", transfers=True, prepare=half_downloaded,
      settings={"downloads/queueRunning": "false"})  # fmt: skip
def downloads_select_out(app):
    """What is half downloaded is taken out with one question for all of it."""
    def on():
        return next(iter((app.focus() or {}).get("labels", [])), "")

    def left():
        return count(app, "SELECT COUNT(*) FROM download")

    question, consequence = "¿Cancelar 5 episodios de 3 animes?", "Se borrarán los 65 MB descargados de 2 episodios."
    app.page("Descargas")
    app.click(**row(SECOND), held="Ctrl")
    app.key("Delete", "Ctrl+A")
    expect(on() == "Seguir descargando", f"the question keeps the keyboard, not {on()}")
    app.key("Esc")
    app.until("answered", lambda: not app.sees(like="¿Cancelar"))
    expect(picked(app) == {SECOND}, "and nothing else is chosen under it")
    app.key("Ctrl+A")
    expect(picked(app) == {SECOND, THIRD}, "all of its section, without the one on top")
    app.click(f"Seleccionar {FIRST}")
    app.click(**row(SECOND))
    app.click(**row(SECOND))
    for key in (True, False):
        if key:
            app.key("Delete")
        else:
            app.click("Más opciones", in_=PICKED)
            app.choose("Cancelar 5 episodios…")
        app.until("one question for all", lambda: app.sees(question) and app.sees(consequence))
        expect("Seguir descargando" in app.focus()["labels"], "an Intro in a hurry loses nothing")
        app.key("Esc")
        app.until("refused", lambda: not app.sees(question))
        expect(left() == 5 and app.sees("3 animes", in_=PICKED), "all as it was, still chosen")
        app.until("the keyboard where it was", lambda: (
            on().startswith(f"{SECOND},") if key else on() == "Más opciones"))  # fmt: skip
    app.key("Delete")
    app.click("Cancelar 5 episodios", role="Button")
    app.until("they go", lambda: left() == 0)
    app.until("and the bar", lambda: not app.sees(**PICKED))
    app.until("the keyboard on something of the page", lambda: app.focus()["shown"])
    app.key("Ctrl+z")
    app.until("Ctrl+Z brings them all", lambda: left() == 5)
    app.page("Biblioteca")
    app.page("Descargas")
    app.key("Ctrl+A")
    expect(picked(app) == {FIRST, SECOND, THIRD}, "from nowhere, from the top")
    expect(on() == FIRST, f"with the keyboard on one, not {on()}")
    app.key("Return")
    expect(picked(app) == {SECOND, THIRD}, "where Intro chooses too, as a click there")
    app.key("Esc", "Ctrl+,", "Ctrl+A")
    expect(not picked(app), "nothing under Ajustes")
    app.key("Esc")
    app.until("Ajustes closes at once", lambda: app.js("modalLayers") == 0)

    # One alone, by its own menu.
    app.click(**row(SECOND), right=True)
    app.choose("Cancelar 1 episodio…")
    app.click("Cancelar 1 episodio", role="Button")
    app.until("only that one", lambda: not states(app, SECOND) and left() == 4)


@flow("downloads-select-keys", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_select_keys(app):
    """The same without a mouse, with what a screen reader says of it."""
    def on():
        """What has the keyboard."""
        return next(iter((app.focus() or {}).get("labels", [])), "")

    def to(label):
        for _ in range(60):
            if on() == label:
                return
            app.key("Tab")
        raise Failure(f"the keyboard never gets to {label}")

    queue_three(app)
    for _ in range(60):
        if on().startswith(f"{SECOND},"):
            break
        app.key("Tab")
    expect(on().startswith(f"{SECOND},") and not on().endswith("seleccionado"), "on a row, not chosen")
    app.key("Return")
    app.until("Intro unfolds it", lambda: app.sees(like="Episodio 4", role="ListItem"))
    app.key("Return")
    app.key("Space")
    expect(picked(app) == {SECOND} and on().endswith(", seleccionado"), "the space bar chooses, and it says so")
    bar = app.find(type="ChosenSeries")
    expect(bar and "1 anime" in bar[0]["labels"], "the bar says how many")
    app.until("folded again", lambda: not app.sees(like="Episodio 4", role="ListItem"))
    app.key("Down", "Shift+Space")
    expect(picked(app) == {SECOND, THIRD}, "a span with Mayús")
    app.key("Space")
    expect(picked(app) == {SECOND}, "and one let go of")
    app.key("Ctrl+A")
    expect(picked(app) == {SECOND, THIRD}, "all of the section")
    app.key("Esc")
    app.until("Esc lets go of all", lambda: not picked(app))
    expect(on().startswith(f"{THIRD},"), f"the keyboard where it was, not on {on()}")

    rises(app, PICKED, "2 animes")

    # From the bar, back to the row it came from.
    app.key("Space")
    to("Salir de la selección (Esc)")
    app.key("Space")
    app.until("back on its row", lambda: not picked(app) and on().startswith(f"{THIRD},"))
    app.key("Space")
    to("Más opciones")
    app.key("Esc")
    app.until("with Esc too", lambda: not picked(app) and on().startswith(f"{THIRD},"))

    # From the menu of the series, which gives it back.
    app.key("Menu")
    for _ in range(12):
        if on() == "Seleccionar":
            break
        app.key("Down")
    app.key("Return")
    app.until("chosen by its menu", lambda: picked(app) == {THIRD})
    app.until("the keyboard on it", lambda: on().startswith(f"{THIRD},"))
    app.key("Menu")
    expect(app.sees("Quitar de la selección", role="MenuItem"), "and let go of the same way")
    app.key("Esc")

    # Nothing of it was downloaded: it goes without a question, and the keyboard stays in the list.
    app.key("Delete")
    app.until("it goes", lambda: not states(app, THIRD))
    expect(not app.sees(like="¿"), "without asking")
    app.until("the keyboard on what is next to it", lambda: on().startswith(f"{SECOND},"))
    app.key("Ctrl+z")
    app.until("back", lambda: line_of(app) == [SECOND, THIRD])


@flow("downloads-select-moves", transfers=True, prepare=slow_downloads,
      settings={"downloads/concurrent": "1"})  # fmt: skip
def downloads_select_moves(app):
    """Chosen while real transfers go through the queue: each stays chosen until it ends, and
    nothing else is."""
    queue_three(app)
    app.click(**row(SECOND), held="Ctrl")
    app.click("Pausar cola")
    app.click("Reanudar cola")
    app.until("it goes on", lambda: "downloading" in states(app, FIRST).values())
    expect(picked(app) == {SECOND}, "the same one")
    app.js(f"app.downloads.pauseSeries('{slugify(FIRST)}')")
    app.until("the chosen one goes up", lambda: "downloading" in states(app, SECOND).values())
    app.until("on top", lambda: app.sees(f"Ver episodios de {SECOND}"))
    expect(picked(app) == {SECOND} and app.sees("1 anime", in_=PICKED), f"still that one, not {picked(app)}")
    app.click(**row(THIRD))
    app.run.gate.set()
    app.until("the first of them ends", lambda: set(states(app, SECOND).values()) == {"completed"}, 60)
    app.until("the other one is left", lambda: picked(app) == {THIRD} or not picked(app))
    app.until("it ends", lambda: set(states(app, THIRD).values()) == {"completed"}, 60)
    app.until("none chosen, nothing by surprise", lambda: not picked(app) and not app.sees(**PICKED))
    expect(set(states(app, FIRST).values()) == {"paused"}, "and the first one as it was left")

    # Finished, they go with the same bar.
    def dragged(title):
        """How many videos go with it out of the window."""
        return app.js("files().length", type="FileDrag", hidden=True, **{"in": {
            "type": "SeriesRow", "in": series_of("Completadas"), "nth": line_of(app, "Completadas").index(title)}})  # fmt: skip

    app.click(**row(SECOND, "Completadas"), held="Ctrl")
    expect([dragged(title) for title in (SECOND, THIRD)] == [4, 12], "each with its own while it goes alone")
    app.click(**row(THIRD, "Completadas"))
    expect([dragged(title) for title in (SECOND, THIRD)] == [16, 16], "and with those of all the chosen ones")
    app.click("Quitar…", in_=PICKED)
    expect(app.sees("¿Quitar 2 animes de Descargas?"), "one question")
    app.click("Mover a la Papelera")
    app.until("the videos go to the bin", lambda: not files(app, SECOND) and not files(app, THIRD))
    app.click("Deshacer")
    app.until("and all of them come back", lambda: len(files(app, SECOND)) == 4 and len(files(app, THIRD)) == 12)
    app.until("to the list", lambda: set(line_of(app, "Completadas")) == {SECOND, THIRD})


# ---- An anime

SERIES = "Lemon Soda Detectives"  # 12 episodes: the first watched, 2 to 4 on the disk


@flow("finished")
def finished(app):
    """A series seen to its end goes on with the next one, and never offers to download itself."""
    app.anime("Shiroi Kiro")
    expect(app.sees("Descargar ep. 1", role="Button"), "without its file, watching it again starts by bringing it")
    expect(not app.sees("Volver a ver"), "and it does not say otherwise")
    expect(not app.find(like="Descargar todo"), "nothing about downloading what was watched")
    app.anime("Neko no Hikōki")
    expect(app.sees("Volver a ver"), "with its file, to watch it again")

    app.anime("Hoshikuzu Ferry")
    expect(app.sees("Descargar ep. 1", role="Button"), "the same beside its next season")
    app.click("Seguir con Hoshikuzu Ferry: Segunda travesía")
    app.until(
        "its next season opens",
        lambda: app.sees("Hoshikuzu Ferry: Segunda travesía", name="pageTitle"),
    )


@flow("finished-clean", transfers=True)
def finished_clean(app):
    """Watched to its end, its files go to the bin from its page, by keyboard too, and come back."""
    title = "Inu to Densha"
    app.anime(title)
    offer = {"like": "Mover a la Papelera · ", "type": "LinkText"}
    expect(not app.sees(**offer), "nothing to clean of one to watch")
    app.click("Más opciones")
    app.choose("Marcar todo como visto")
    app.until("it is offered with its size", lambda: app.sees(**offer))
    top = app.find(name="pageTitle")[0]["box"][1]
    others = {name: files(app, name) for name in ("Yoru no Zakkaya", "Tōdai no Futari")}
    whole = files(app, title)
    expect(len(whole) == 12, f"twelve files, not {len(whole)}")

    app.js("forceActiveFocus(Qt.TabFocusReason)", **offer)
    app.key("Return")
    app.until("they leave its folder", lambda: not files(app, title))
    expect(len(list((app.profile / "trash").rglob("*.mp4"))) == 12, "the twelve in the bin")
    expect({name: files(app, name) for name in others} == others, "and nothing of any other anime")
    expect(app.sees(like="12 episodios en la Papelera · "), "it says so")
    app.until("nothing left to clean", lambda: not app.sees(**offer))
    expect(app.focus()["framed"], f"the keyboard on what there is to do, not {app.focus()}")
    expect(app.find(name="pageTitle")[0]["box"][1] == top, "the title in its place")
    app.click("Deshacer")
    app.until("all of them back", lambda: files(app, title) == whole)
    app.until("and offered again", lambda: app.sees(**offer))


@flow("anime-header")
def anime_header(app):
    """The header stands still whatever its buttons and its figures say."""

    def tops():
        return [app.find(name="pageTitle")[0]["box"][1], app.js("mapToItem(null, 0, 0).y", type="Actions")]

    app.js("window.width = 1500")  # with room beside the buttons
    app.anime(SERIES)
    before = tops()
    for number in (2, 3, 4):
        app.js(f"page.view.markWatched({number})", **rows_of("Episodios"))
        app.settle()
        expect(tops() == before, f"the header where it was after episode {number}: {before}, not {tops()}")


@flow("backdrop")
def backdrop(app):
    """From one page to another, and from one anime to the next, there is always an art whole on view: the
    canvas is not seen between two of them. And it ends in its own, with no other kept."""
    art = {"type": "Backdrop"}
    bare = "Machi no Akari"  # neither its art nor its poster can be had: only the canvas is left
    works = ("Hibari Station", SERIES, bare, "Kaze no Kōkai")
    whole = "[front, back].filter(one => one.key !== '' && one.opacity === 1).length"

    def walk(what, go):
        toned = "true" if bare in what else "String(front.field) !== ''"
        app.js(go)
        way = app.frames(whole, 26, **art)
        expect(all(way), f"{what}: an art whole in every frame, not {way}")
        app.settle()
        shown = app.js(f"[front.key === key, front.opacity, back.key, String(front.colours) !== '', {toned}]", **art)
        expect(shown == [True, 1, "", True, True], f"{what}: its own alone at the end, not {shown}")

    for title in works:
        walk(f"from Inicio to {title}", f"window.openAnime('{slugify(title)}')")
        walk(f"from {title} to Inicio", "libraryPage.home()")
    for title in (*works, *works[:2]):
        walk(f"from an anime to {title}", f"window.openAnime('{slugify(title)}')")
    # Three in a row, each before the last has come: the last one stays.
    for title in works[:3]:
        app.js(f"window.openAnime('{slugify(title)}')")
        way = app.frames(whole, 4, **art)
        expect(all(way), f"in a hurry to {title}: {way}")
    walk(f"the last of three, {works[2]}", "0")
    # With no art before it, it opens in its own colours.
    for title in works[:2]:
        app.click("Animes", role="ListItem")
        app.js(f"window.openAnime('{slugify(title)}')")
        first = app.frames("front.key === key && front.opacity === 1 && String(front.field) !== ''", 3, **art)
        expect(all(first), f"{title} from the posters in its colours from the first frame, not {first}")
        app.settle()
        drawn = app.js("front.drawn", **art)
        expect(drawn == 1, f"{title} with its art too, not {drawn} of it")
    # Without an art, or with one that cannot be had, in the colours of its poster: on the page, and as it
    # opens again with nothing before it.
    toned = "front.opacity === 1 && String(front.colours) === String(fallback) && String(front.field) !== ''"
    for what, source in (
        ("with no art", "''"),
        ("with one that cannot be had", "String(fallback).replace(/poster.[^/]+$/, 'backdrop/missing.png')"),
    ):
        app.js(f"source = {source}", **art)
        walk(what, "0")
        expect(app.js(f"{toned} && front.drawn === 0", **art), f"{what}, those of its poster")
        app.click("Animes", role="ListItem")
        app.js(f"window.openAnime('{slugify(works[1])}')")
        seen = app.frames(toned, 26, **art)
        expect(all(seen), f"{what}, from the posters: those and no other, not {seen}")


@flow("anime-position")
def anime_position(app):
    """Where it was left opens on the minute it has, chosen: typing another takes its place."""
    app.anime("Hoshikuzu Ferry: Segunda travesía")
    app.click("Opciones de episodio 5")
    app.choose("Indicar dónde te quedaste…")
    at = app.js("[text, selectedText]", id="PositionDialog.minute")
    expect(at[0] != "" and at[0] == at[1], f"the one it has, chosen, not {at}")
    app.type("4:05")
    app.key("Return")
    app.until("the one typed", lambda: app.js("page.view.positionText(5)", **rows_of("Episodios")) == "4:05")


@flow("anime-first")
def anime_first(app):
    """The first page made in a session shows nothing that is not on it."""
    app.js(f"window.openAnime('{slugify(SERIES)}')")
    seen = app.frames("visible", 30, type="SelectionBar", hidden=True)
    expect(not any(seen), f"no bar of the chosen ones, not {seen}")
    app.click("Seleccionar episodios")
    expect(app.sees(type="SelectionBar"), "until they are chosen")


@flow("anime-fold")
def anime_fold(app):
    """The rows glide as the watched ones are shown and folded away, and nothing else of the page does."""
    rows = rows_of("Episodios")

    place = "itemAtIndex(page.view.episodes.rows.rowOf(9)).mapToItem(null, 0, 0).y"

    def way():
        return app.frames(place, 45, **rows)

    app.js("window.height = 1100")
    app.anime("Hoshikuzu Ferry: Segunda travesía")
    folded = way()[0]
    title = app.find(name="pageTitle")[0]["box"]
    app.press_again("Mostrar los 4 vistos")
    down = way()
    slid(down, folded, folded + 4 * app.js("itemAtIndex(0).height", **rows), 1600, "shown")
    expect(app.sees("Ocultar los 4 vistos"), "the way back")
    app.press_again("Ocultar los 4 vistos")
    slid(way(), down[-1], folded, 1600, "folded away")
    # Turning round halfway, from where they are.
    app.press_again("Mostrar los 4 vistos")
    half = app.frames(place, 5, **rows)
    app.press_again("Ocultar los 4 vistos")
    slid(way(), half[-1], folded, 1600, "turned round halfway")
    expect(app.find(name="pageTitle")[0]["box"] == title, "the title where it was")

    # Where they are further down than what is seen, they come in from its foot.
    app.js("window.height = 720")
    app.settle()
    app.click("Mostrar los 4 vistos")
    app.press_again("Ocultar los 4 vistos")
    seen = app.frames("itemAtIndex(0).mapToItem(null, 0, 0).y", 20, **rows)
    expect(seen[-1] < seen[0] < 720, f"seen from the first frame, not {seen}")


def episode(app, number):
    """What the card or the row of an episode says: its date, where it stands."""
    found = app.find(like=f"Episodio {number},")
    return " ".join(found[0]["labels"]) if found else ""


def place(app):
    """How far down the page of the anime is, from its first row; None at its top."""
    return app.js("contentY > originY ? contentY : null", **rows_of("Episodios"))


def show_episode(app, number):
    """As the history or a notice does, once it has opened the page."""
    app.js(f"page.showEpisode({number})", **rows_of("Episodios"))
    app.settle()


@flow("anime", transfers=True)
def anime(app):
    app.anime(SERIES)
    expect(not episode(app, 1), "the first, watched, folded away")
    app.click("Mostrar el visto")
    expect("Visto" in episode(app, 1) and "Visto" not in episode(app, 4), "the first watched and the fourth not")

    app.click("Ver episodio 4")
    app.until("mpv plays it to the end, and it counts as watched", lambda: "Visto" in episode(app, 4), 30)

    app.click("Descargar episodio 5")
    app.until("it is on the disk", lambda: app.sees("Ver episodio 5"), 30)
    expect(len(files(app, SERIES)) == 4, "four files on the disk")

    app.click("Opciones de episodio 2")
    app.choose("Marcar como visto")
    app.until("the second is watched", lambda: "Visto" in episode(app, 2))
    app.click("Deshacer")
    app.until("Deshacer takes the mark away", lambda: "Visto" not in episode(app, 2))
    app.click(like="Episodio 1,", right=True)  # a row; a card, below
    app.choose("Marcar como no visto")
    app.until("the first is not", lambda: "Visto" not in episode(app, 1))
    app.click("Añadir a favoritos")
    app.until("it is a favourite", lambda: app.sees("Quitar de favoritos"))

    app.click(like="Episodio 3,", right=True)
    app.choose("Mover a la Papelera")
    app.until("its file leaves the folder", lambda: len(files(app, SERIES)) == 3)
    expect(len(list((app.profile / "trash").rglob("*.mp4"))) == 1, "the file in the bin")
    app.until("its card offers the download again", lambda: app.sees("Descargar episodio 3"))
    app.click("Deshacer")
    app.until("Deshacer brings it back", lambda: len(files(app, SERIES)) == 4)
    app.until("and its card plays it", lambda: app.sees("Ver episodio 3"))
    said = [app.js("text", id="UpNextCard.line", nth=at) for at in range(len(app.find(id="UpNextCard.line")))]
    expect(said and all("·" not in one or "\u00a0· " in one and " ·" not in one for one in said),
           f"«·» goes with what is before it: {said}")  # fmt: skip


@flow("anime-go-back")
def anime_go_back(app):
    """Watched further than remembered: from an episode on none is, in one go and with one way back."""
    app.anime("Wasuremono Center")
    app.click("Mostrar los 6 vistos")
    app.click(like="Episodio 6,", right=True)
    expect(not app.sees("Marcar como no visto desde aquí"), "the last one watched, by itself")
    app.key("Esc")
    app.click(like="Episodio 3,", right=True)
    expect(not app.sees("Marcar como visto hasta aquí"), "nothing before it left to mark")
    app.choose("Marcar como no visto desde aquí")
    app.until("none from the third on is watched", lambda: "Visto" not in episode(app, 3) + episode(app, 6))
    expect("Visto" in episode(app, 2), "the second still")
    expect(app.sees("Episodios 3–6 marcados como no vistos"), "one notice")
    expect(app.sees(like="Descargar restantes (7)"), "those of after the third are to be watched again")
    app.click("Deshacer")
    app.until("all of them back", lambda: "Visto" in episode(app, 3) and "Visto" in episode(app, 6))


@flow("disk-away", transfers=True, prepare=take_disk)
def disk_away(app):
    """Started without the disk of the downloads: every place says why, nothing is forgotten nor
    offered again, and with the disk back everything is as it was."""
    away = "El disco no está conectado"

    def links():
        return count(app, "SELECT group_concat(slug || number || '=' || file_id) FROM "
                          "(SELECT * FROM episode_file ORDER BY slug, number, file_id)")

    def refuses(what):
        app.js("toast.hide()")
        what()
        app.wait("toast.visible")
        expect(app.sees(f"{away}.", type="Toast"), f"«{away}.» and not {app.find(type='Toast')}")

    before = links()
    app.until("Inicio still has what goes on", lambda: "Hibari Station" in shelf(app, "Para ver"))
    refuses(lambda: app.js("app.continueWatching('hibari-station')"))
    app.anime(SERIES)
    app.until("its page says it", lambda: away in episode(app, 4))
    expect(not app.sees("Descargar episodio 4"), "nothing to download again")
    expect(app.sees("Descargar episodio 5"), "what it never had, still to download")
    refuses(lambda: app.click("Ver episodio 4"))
    settings_page(app, "Almacenamiento")
    app.until("Almacenamiento knows", lambda: app.js("app.storage.loaded && app.storage.diskGone"))
    app.key("Esc")
    refuses(lambda: app.js("app.openDownloadFolder()"))
    expect(not (app.profile / "Disco").exists(), "nothing made in the place of the disk")
    expect(links() == before, "the library to keep every link")

    (app.profile / "Disco fuera").rename(app.profile / "Disco")
    app.until("the disk is back", lambda: "En disco" in episode(app, 4), 60)
    expect(links() == before, "the library as it was")

    app.click("Opciones de episodio 4")
    app.choose("Mover a la Papelera")
    app.until("it is in the bin", lambda: "En disco" not in episode(app, 4) and app.sees("Deshacer"))
    (app.profile / "Disco").rename(app.profile / "Disco fuera")
    app.key("Ctrl+z")
    waits = f"{away}. Se deshará al conectarlo · Episodio 4 en la Papelera"
    app.until("the undo waits for the disk", lambda: app.sees(waits, type="Toast") and app.sees("Cancelar"))
    expect(not app.sees("Deshacer"), "it is being undone already")
    app.click("Añadir a favoritos")
    app.until("another change", lambda: app.sees("Quitar de favoritos"))
    app.key("Ctrl+z")
    expect(app.sees("Deshecho · Añadido a favoritos"), "Ctrl+Z is of the last change")
    app.js("toast.hide()")
    app.until("the one that waits has its notice again", lambda: app.sees(waits, type="Toast"))
    expect("En disco" not in episode(app, 4), "nothing back in the place of the disk")
    (app.profile / "Disco fuera").rename(app.profile / "Disco")
    app.until("it is undone as the disk is back", lambda: "En disco" in episode(app, 4), 60)
    app.until("and it says so", lambda: app.sees("Deshecho · Episodio 4 en la Papelera"))
    expect(count(app, "SELECT count(*) FROM episode_file") == before.count("="), "with its link")

    app.click("Ver episodio 4")
    app.until("mpv plays it to the end, and it is folded away as watched", lambda: not episode(app, 4), 30)

    settings_page(app, "Almacenamiento")
    app.until("Almacenamiento has watched episodes", lambda: app.js("app.storage.loaded && app.storage.recoverableCount > 0"))
    app.click("Mover a la Papelera todos los episodios vistos")
    app.click("Mover a la Papelera", type="Button")
    app.until("cleanup undoable", lambda: app.js("app.storage.undoText !== '' && !app.storage.busy"))
    cleaned_summary = app.js("app.storage.undoText")
    expect("Se quedan en disco" not in cleaned_summary, f"clean summary without kept clause: {cleaned_summary}")
    app.key("Esc")

    app.js("app.libraryAnime.trashFile(3)")
    app.until("episode 3 is in the bin", lambda: app.sees("Deshacer"))
    (app.profile / "Disco").rename(app.profile / "Disco fuera")
    app.click("Deshacer")
    waits_ep3 = f"{away}. Se deshará al conectarlo · Episodio 3 en la Papelera"
    app.until("first undo waits", lambda: app.sees(waits_ep3, type="Toast"))
    app.js("app.storage.undo()")
    waits_two = f"{away}. Se deshará al conectarlo · {cleaned_summary} · 1 más en espera"
    app.until("second undo waits with pending count", lambda: app.sees(waits_two, type="Toast"))
    app.click("Cancelar")
    app.until("cancelling top undo reveals the remaining one", lambda: app.sees(waits_ep3, type="Toast"))
    app.click("Cancelar")
    app.until("all given up", lambda: not app.sees(waits_ep3, type="Toast"))
    app.key("Ctrl+z")
    expect(app.js("app.undoWaiting") == "", "nothing waits")


@flow("disk-replaced", transfers=True, prepare=other_disk)
def disk_replaced(app):
    """Another disk has the place of the one of the downloads: nothing goes to its bin, and one
    action, wherever it says so, takes it."""
    other = "En esa carpeta hay otro disco"
    take = "Usar este disco"
    app.anime(SERIES)
    app.until("its page says it", lambda: other in episode(app, 4))
    app.until("with the way out", lambda: app.sees(take, type="LinkText"))
    there = files(app, SERIES)
    app.click("Opciones de episodio 4")
    app.choose("Mover a la Papelera")
    app.until("the notice offers it", lambda: app.sees(take, in_={"type": "Toast"}))
    expect(files(app, SERIES) == there, "nothing of the other disk in the bin")
    app.page("Descargas")
    app.until("so does its row in Descargas", lambda: app.sees(like=take, type="ProblemButton"))
    settings_page(app, "Almacenamiento")
    app.until("Almacenamiento knows", lambda: app.js("app.storage.loaded && app.storage.anotherDisk"))
    app.click(take, type="Button", in_={"name": "settingsDialog"})
    app.until("it is taken", lambda: not app.js("app.storage.diskGone"))
    app.key("Esc")
    app.anime(SERIES)
    app.until("and everything is on disk", lambda: "En disco" in episode(app, 4))
    expect(not app.sees(take, type="LinkText"), "nothing else to say")


@flow("anime-keyboard", transfers=True, prepare=slow_downloads)
def anime_keyboard(app):
    """What has the keyboard goes (its episode is watched, its button gives way): the next has it."""
    list_ = rows_of("Episodios")

    def on(what, why):
        focus = app.focus()
        expect(any(what in label for label in focus["labels"]) and focus["framed"], f"{why}, not {focus}")

    def mark(entry):
        app.key("Menu")
        for _ in range(12):
            if entry in app.focus()["labels"]:
                break
            app.key("Down")
        app.key("Return")
        app.settle()

    app.anime(SERIES)
    show_episode(app, 2)
    mark("Marcar como visto")
    app.until("the second folded away", lambda: not episode(app, 2))
    on("Episodio 3", "the keyboard on the first card there is now")
    mark("Marcar como visto")
    app.until("the third too", lambda: not episode(app, 3))
    on("Episodio 4", "and again")
    app.js("forceActiveFocus(Qt.TabFocusReason)", label="Deshacer", type="Button")
    app.key("Return")
    app.until("the third back", lambda: episode(app, 3))
    on("Episodio 4", "after Deshacer, where it was")

    app.js("page.view.episodes.showWatched = true", **list_)
    show_episode(app, 2)
    mark("Marcar como no visto")
    app.until("the second is a card", lambda: app.js("page.view.episodes.next.rowOf(2)", **list_) == 0)
    on("Episodio 2", "the keyboard on it still")
    app.key("Down")
    app.key("Down")
    on("Episodio 6", "the second row under the cards")
    app.js("page.view.episodes.showWatched = false", **list_)
    mark("Marcar como visto hasta aquí")
    app.until("all up to it folded away", lambda: not episode(app, 6))
    on("Episodio 7", "on what comes after")
    app.key("Esc")
    expect(not app.sees(SERIES, name="pageTitle"), "Esc still leaves the page")

    # The button that downloads gives way to the one that pauses, and back once they are let go of.
    app.anime("Ishi no Hana")
    app.js("forceActiveFocus(Qt.TabFocusReason)", like="Descargar todo", type="Button")
    app.key("Return")
    app.until("they are on their way", lambda: app.sees(like="Pausar", type="Button"))
    on("Pausar", "the keyboard on the button that took its place")
    app.js("app.downloads.cancelSeries('" + slugify("Ishi no Hana") + "')")
    app.until("none is", lambda: app.sees(like="Descargar todo", type="Button"))
    on("Descargar todo", "and back")


@flow("anime-archived")
def anime_archived(app):
    """Put away in Archivo, its page says so and takes it back."""
    app.anime("Origami Senki")
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar", role="Button")
    expect(app.sees("Movido a Archivo") and app.sees("Deshacer"), "it says so, with the way back")
    app.until("its page says it is there", lambda: app.sees("Archivado"))
    app.click("Más opciones")
    expect(app.sees("Eliminar…", role="MenuItem"), "from there, it can only be deleted")
    expect(not app.sees("Quitar de la biblioteca…"), "and not taken out again")
    app.key("Esc")
    app.click("Deshacer")
    app.until("Deshacer brings it back", lambda: not app.sees("Archivado"))

    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar", role="Button")
    app.until("put away again", lambda: app.sees("Archivado"))
    app.click("Restaurar a la biblioteca", role="Button")
    app.until("its own button takes it back", lambda: not app.sees("Archivado"))
    expect(app.sees("De vuelta en la biblioteca"), "and it says so")
    expect(not app.sees("Restaurar a la biblioteca"), "the button gone with its reason")


def one_for_later(run, profile):
    slow_downloads(run, profile)
    leave_for_later(run, profile, ("Nagisa no Orchestra",))


@flow("anime-deleted", transfers=True, prepare=one_for_later)
def anime_deleted(app):
    """Deleted for good, its downloads are cancelled with it, also those left for later; it says so before."""
    film, later = "Kinmokusei", "Nagisa no Orchestra"
    app.js(f"app.library.downloadWorks(['{slugify(film)}'])")

    def half():
        return [file for file in (app.profile / "downloads" / film).glob("*") if file.suffix in (".part", ".mega")]

    app.until("half of the film here", half)
    for title, said in ((film, "1 descarga sin terminar."), (later, "6 descargas sin terminar.")):
        app.anime(title)
        app.click("Más opciones")
        app.choose("Quitar de la biblioteca…")
        expect(app.sees(f"Eliminar cancela también {said}"), f"what goes with {title}")
        app.click("Eliminar", role="Button")
        app.until("cancelled with it", lambda title=title: set(states(app, title).values()) == {"cancelled"})
    app.until("nothing left of the film", lambda: not half())
    app.anime("Aoi Rensa")
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    expect(not app.sees(like="Eliminar cancela"), "nothing of it for one without downloads")


@flow("anime-back")
def anime_back(app):
    """The way back leaves nothing of its own over the place it leads to; and ↑ goes back as ↓ came."""

    def back(place, tip):
        link = f"Volver a {place}"
        app.hover(link)
        app.wait(f"ToolTip.toolTip.visible && ToolTip.toolTip.text.startsWith('{link}')", label=link)
        app.click(link)
        expect(not app.js("ToolTip.toolTip.visible", **tip), f"nothing of it left at {place}")

    app.anime("Shiroi Kiro")
    app.anime("Hoshikuzu Ferry: Segunda travesía")
    back("Shiroi Kiro", {"label": "Volver a Inicio"})  # the pointer is on the next one now
    app.hover("Catálogo", role="PageTab")
    back("Inicio", {"label": "Catálogo", "role": "PageTab"})

    app.js(f"window.openAnime('{slugify('Shiroi Kiro')}')")  # the last one on view: as it was left
    app.send("step", ms=16)
    app.send("step", ms=16)
    seen = app.js("[head.tools.height, head.tools.implicitHeight, head.tools.lineHeight]", **rows_of("Episodios"))
    expect(seen[0] == seen[1] >= seen[2], f"the figures whole at once, not {seen}")

    app.anime("Hoshikuzu Ferry: Segunda travesía")
    show_episode(app, 13)
    app.key("Down")
    down = app.focus()
    expect("Episodio" not in down["labels"][0], f"past the last row, what there is to know, not {down}")
    app.key("Up")
    expect("Episodio 13" in app.focus()["labels"][0], f"and back to the last row, not {app.focus()}")


@flow("anime-queue", transfers=True, prepare=slow_downloads)
def anime_queue(app):
    """Choosing episodes and asking for them; a card's download is let go of again."""
    app.anime(FIRST)
    app.click("Seleccionar episodios")
    show_episode(app, 1)
    app.key("Space")
    app.key("Down", "Down", "Shift+Space")
    expect(app.sees(like="seleccionados"), "several chosen with Mayús and the space bar")
    chosen = app.js("page.view.episodes.selectedCount", **rows_of("Episodios"))
    app.click(like="Descargar", in_={"type": "SelectionBar"}, type="Button")
    app.until("the chosen ones wait in the queue", lambda: len(states(app, FIRST)) == chosen)
    expect(not app.sees(like="seleccionados"), "the selection gone once it is used")
    app.click("Deshacer")
    app.until("Deshacer takes them out of it", lambda: not states(app, FIRST))

    app.click("Seleccionar episodios")
    if not app.sees("Seleccionar todo", role="Button"):  # a narrow window
        app.click("Más opciones", in_={"type": "SelectionBar"})
    app.click("Seleccionar todo")
    app.key("Esc")
    expect(not app.sees(like="seleccionados"), "Esc to leave the selection")
    expect(app.sees(FIRST, name="pageTitle"), "and not the page")


@flow("anime-record")
def anime_record(app):
    """The score, the note and the history, and what is set for the series."""
    app.anime(SERIES)
    show_episode(app, 12)
    app.js("forceActiveFocus(Qt.TabFocusReason)", type="ScoreStars")
    app.key("Right", "Right")
    app.until("two stars with the arrows", lambda: app.sees("2 de 10"))
    app.key("Delete")
    app.until("no score again", lambda: app.sees("Sin puntuar"))
    app.key("Tab")
    app.key("Return")
    # Tab goes on from the text, with nothing to save yet and with something.
    for key, stop in (("Tab", "Cancelar"), ("Shift+Tab", "Nota"), ("Con subtitulos", "Nota"), ("Tab", "Guardar"),
                      ("Tab", "Cancelar"), ("Shift+Tab", "Guardar"), ("Shift+Tab", "Nota"), ("Tab", "Guardar")):  # fmt: skip
        app.type(key) if " " in key else app.key(key)
        expect(stop in app.focus()["labels"], f"«{stop}» after {key}, not {app.focus()}")
    app.key("Return")
    app.until("the note on the page", lambda: app.sees("Con subtitulos"))

    show_episode(app, 2)
    app.key("Menu")
    app.choose("Marcar como visto")
    app.until("it is in the history", lambda: app.sees("Historial", type="Button"))
    app.js("forceActiveFocus(Qt.TabFocusReason)", label="Historial", type="Button")
    app.key("Return")
    expect(app.sees(like="Episodio 2", in_={"type": "HistoryDialog"}), "the second episode in the history")
    app.key("Esc")

    app.key("Home")
    app.click("Más opciones")
    app.choose("Añadir a Ver más tarde")
    expect(app.js("page.view.watchLater", **rows_of("Episodios")), "it kept for later")
    app.click("Más opciones")
    expect(app.sees("Quitar de Ver más tarde", role="MenuItem"), "and what takes it out")
    app.key("Esc")
    app.click("Más opciones")
    app.choose("Avisos y descargas…")
    expect(app.sees("Audio"), "what is set for the series")
    app.key("Esc")
    app.click("Más opciones")
    app.choose("Copiar enlace")
    expect(app.sees("Enlace copiado"), "the link copied")


@flow("anime-folds")
def anime_folds(app):
    """What has no room leaves for «⋯», and the keyboard goes there with it."""
    folder, more = "Abrir la carpeta", "Más opciones"
    actions = {"id": "AnimeActions.buttons"}
    app.js("window.width = 1366")
    app.anime("Inu to Densha")
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=folder, type="Button")
    width = app.js("width", **actions)
    while app.sees(folder, type="Button"):
        expect(width > 200, "it leaves before the main one is alone")
        expect(folder in app.focus()["labels"], f"the keyboard on it at {width}, not {app.focus()}")
        width -= 20
        app.js(f"available = {width}", **actions)
        app.settle()
    expect(more in app.focus()["labels"], f"on «{more}» at {width}, not {app.focus()}")
    app.key("Return")
    expect(app.sees(folder, role="MenuItem"), "and it in there")


@flow("anime-bar")
def anime_bar(app):
    """What to do with the anime stays at hand down its page, for the pointer and the keyboard."""
    bar = {"type": "PinnedBar"}
    view = rows_of("Episodios")
    name = "Aoi Rensa"
    app.anime(name)
    expect(not app.sees(name, in_=bar), "at its top, only the header")
    app.scroll(view, 0.5)
    expect(app.sees(name, in_=bar), "its name in the bar")
    action = app.js("page.view.primaryText || page.view.batchDownloadText", **view)
    expect(app.sees(action, in_=bar), f"and its main action, «{action}»")

    # The keyboard: in it, and what it goes through does not stay under it.
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=action, type="Button", in_=bar)
    expect(app.focus()["framed"], "the main action of the bar with the keyboard")
    app.key("Tab")
    app.key("Tab")
    show_episode(app, 20)
    for _ in range(6):
        app.key("Up")
        top = app.focus()["box"][1]
        foot = app.find(**bar)[0]["box"]
        expect(top >= foot[1] + foot[3], f"the row whole under the bar, not at {top}")

    # Its menu says the same; and while episodes are chosen, their own bar has the action.
    app.click("Más opciones", in_=bar)
    app.choose("Quitar de favoritos")
    app.until("it is no favourite", lambda: not app.js("page.view.favorite", **view))
    show_episode(app, 20)
    app.key("Space")
    expect(not app.sees(name, in_=bar), "it gone while episodes are chosen")
    app.key("Esc")
    expect(app.sees(name, in_=bar), "and back after")

    # The header comes back with the keyboard where it was: on what to do.
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=action, type="Button", in_=bar)
    app.key("Home")
    expect(not app.sees(name, in_=bar), "it goes when the header is back")
    expect(action in app.focus()["labels"], f"the same action of the header with the keyboard, not {app.focus()}")


@flow("anime-place")
def anime_place(app):
    """Where the page was is where it comes back to; and an episode is brought into view."""
    long = "Kaze no Kōkai"
    for title in ("Usagi Kōjō", "Wasuremono Center", "Suna no Tokei"):  # with rows of several heights
        app.anime(title)
        expect(place(app) is None, f"{title} from its top")
    app.anime("Hoshikuzu Ferry: Segunda travesía")
    app.anime(long)
    show_episode(app, 200)
    focus = app.focus()
    expect("Episodio 200" in focus["labels"][0] and focus["framed"], f"episode 200 framed, not {focus}")
    expect(100 < focus["box"][1] < 600, f"and in the middle of the window, not at {focus['box']}")
    app.anime("Hoshikuzu Ferry")
    expect(place(app) is None, "another anime from its top")
    app.click(f"Volver a {long}")
    expect(app.sees(long, name="pageTitle"), "the way back by its name")
    back = app.find(like="Episodio 200,")[0]["box"]
    expect(abs(back[1] - focus["box"][1]) < 2, f"at the same place: {focus['box']}, not {back}")
    app.key("Esc")
    expect(app.sees("Hoshikuzu Ferry: Segunda travesía", name="pageTitle"), "Esc to the one before")

    expect(not episode(app, 2), "the watched ones folded away")
    show_episode(app, 2)
    expect("Episodio 2" in app.focus()["labels"][0], "a watched one unfolded and with the keyboard")
    show_episode(app, 6.5)
    expect("Episodio 6,5" in app.focus()["labels"][0], "one of the next, on its card")
    stands = place(app)
    show_episode(app, 999)
    expect(place(app) == stands, "one that is not there moves nothing")

    app.page("Catálogo")
    app.anime("Mizu no Kioku")  # not in the library: its page stays in the catalogue
    app.js("page.openAnime('shio-no-machi-baseball'); page.showEpisode(20)", **rows_of("Episodios"))
    app.until("asked for before its episodes arrive, it waits for them",
              lambda: "Episodio 20" in app.focus()["labels"][0])


# ---- The playlist

PLAYLIST = "Lista de reproducción"


def listed(app):
    """The playlist's page, from above: {what each row says}, or its shelf's cards in order."""
    rows = app.find(role="ListItem", in_=rows_of(PLAYLIST))
    return [row["labels"][0] for row in sorted(rows, key=lambda row: row["box"][1])]


def order(app):
    """Its episodes, as «Hibari Station 10»."""
    said = [row.split(", ") for row in listed(app)]
    return [f"{words[0]} {words[1].split()[1]}" if words[1].startswith("Episodio") else words[0] for words in said]


def watched(app, title, number):
    """What the library has kept of an episode: (state, minute it was left at)."""
    with sqlite3.connect(f"{(app.profile / 'library.sqlite3').as_uri()}?mode=ro", uri=True) as db:
        row = db.execute("SELECT state, position_ms FROM episode WHERE slug = ? AND number = ?",
                         [slugify(title), number]).fetchone()  # fmt: skip
    db.close()
    return row


@flow("playlist", transfers=True, prepare=slow_downloads)
def playlist(app):
    """Episodes of several works in one list: put in it, moved, played, and gone once watched."""
    hibari, inu = "Hibari Station", "Inu to Densha"
    expect(not app.sees(PLAYLIST, role="Heading"), "no list while nothing is in it")
    app.anime(SERIES)
    app.click("Opciones de episodio 3")
    app.choose("Añadir a la lista de reproducción")
    app.until("it says so", lambda: app.sees("Episodio 3 añadido a la lista de reproducción"))
    app.click("Opciones de episodio 5")
    app.choose("Añadir a la lista de reproducción")
    app.click("Opciones de episodio 3")
    expect(not app.sees("Añadir a la lista de reproducción", role="MenuItem"), "each once in it")
    expect(app.sees("Quitar de la lista de reproducción", role="MenuItem"), "the way out of it")
    app.key("Esc")
    app.click("Volver a Inicio")
    app.click(like=f"{hibari}, Ep. 10", role="Button", right=True)
    app.choose("Reproducir a continuación")
    app.anime(inu)
    app.click("Opciones de episodio 1")
    app.choose("Añadir a la lista de reproducción")
    app.click("Volver a Inicio")
    app.until("the shelf with the four", lambda: app.sees("Lista de reproducción, 4", role="Heading"))

    app.click("Ver toda la lista de reproducción")
    whole = [f"{hibari} 10", f"{SERIES} 3", f"{SERIES} 5", f"{inu} 1"]
    expect(order(app) == whole, f"the four in the order given, not {order(app)}")
    expect(app.sees(like="Queda"), "what is left of it")
    expect("Sin descargar" in listed(app)[2], "why the third would not play")

    # Moved by keyboard, by its menu and by dragging; taken out, and back.
    app.click(like=f"{inu}, Episodio 1", role="ListItem", right=True)
    app.choose("Mover al principio")
    app.until("the menu takes it to the front", lambda: order(app)[0] == f"{inu} 1")
    app.key("Alt+Down")
    app.until("Alt+↓ one place down", lambda: order(app)[:2] == [f"{hibari} 10", f"{inu} 1"])
    expect(app.focus()["labels"][0].startswith(inu), "the keyboard still on it")
    app.drag(like=f"{inu}, Episodio 1", role="ListItem", by=180)
    app.until("dragged to the end", lambda: order(app) == whole)
    app.click(like=f"{SERIES}, Episodio 3", role="ListItem", right=True)
    app.choose("Quitar de la lista")
    app.until("it leaves", lambda: order(app) == [whole[0], *whole[2:]])
    app.click("Deshacer")
    app.until("Deshacer puts it back in its place", lambda: order(app) == whole)
    app.click("Vaciar la lista de reproducción")
    expect(app.sees("La lista de reproducción está vacía"), "nothing in it")
    app.click("Deshacer")
    app.until("Deshacer fills it again", lambda: order(app) == whole)

    # One without its file is asked for from its row, and joins by itself once it is here.
    app.click(like=f"Descargar, {SERIES}, Episodio 5")
    app.until("it says how far it is", lambda: "Descargando" in listed(app)[2])
    app.run.gate.set()
    app.until("it is on the disk", lambda: app.sees(like=f"Ver, {SERIES}, Episodio 5"), 60)
    expect(order(app) == whole, "all where they were")

    app.click("Reproducir")
    app.until("mpv plays the whole of it, and each leaves once watched",
              lambda: app.sees("La lista de reproducción está vacía"), 90)  # fmt: skip
    for title, number in ((hibari, 10), (SERIES, 3), (SERIES, 5), (inu, 1)):
        expect(watched(app, title, number)[0] == 2, f"{title} {number} watched")
    for title, number in ((hibari, 11), (SERIES, 2), (SERIES, 4), (inu, 2)):
        expect(watched(app, title, number)[0] == 0, f"{title} {number} not touched")


def some_missing(run, profile):
    write_playlist(profile, [(SERIES, 6), ("Inu to Densha", 4), (SERIES, 2), ("Kinmokusei", 1)])
    next((profile / "downloads" / "Inu to Densha").glob("* 04.mp4")).unlink()


@flow("playlist-missing", prepare=some_missing)
def playlist_missing(app):
    """Each one without its file says why and what to do; the rest plays without them."""
    app.click("Ver toda la lista de reproducción")
    app.until("why each would not play", lambda: ["Sin descargar" in row for row in listed(app)] == [True, False, False, True]
              and "El archivo no está" in listed(app)[1])  # fmt: skip
    expect(app.sees(like="Volver a descargar, Inu to Densha"), "the way to have it again")
    expect(app.sees("Descargar 3 episodios"), "all of them at once")
    said = app.js("text", name="downloadPlaylist")
    expect(said == "Descargar 3 episodios", f"what it downloads for the eye too, not «{said}»")
    app.click("Reproducir")
    left = [f"{SERIES} 6", "Inu to Densha 4", "Kinmokusei"]
    app.until("only what can be played is, and leaves", lambda: app.js("app.upNext.count") == 3)
    expect(order(app) == left, f"the three without a file, not {order(app)}")
    expect(app.sees(like="Ningún episodio está descargado"), "why nothing plays now")
    play = app.find("Reproducir", role="Button")
    expect(play and not play[0]["enabled"], f"no playing without a file, not {play}")
    app.key("Esc")
    expect(app.sees(f"{PLAYLIST}, 3", role="Heading"), "Esc back in Inicio")
    app.anime(SERIES)
    app.key("Esc")

    # A work that leaves takes its own, and brings them back.
    app.anime("Kinmokusei")
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar", role="Button")
    app.until("the film leaves the list", lambda: app.js("app.upNext.count") == 2)
    app.click("Deshacer")
    app.until("and comes back with its work", lambda: app.js("app.upNext.count") == 3)


def held(app):
    """What has the keyboard, by its name; nothing when nothing does."""
    return next(iter((app.focus() or {"labels": []})["labels"]), "")


@flow("playlist-keyboard", prepare=lambda run, profile: write_playlist(
    profile, [("Hibari Station", 10), (SERIES, 3), ("Inu to Densha", 1), ("Ō", 9)]))
def playlist_keyboard(app):
    """Whatever leaves the list or comes back to it, the keyboard is on something to go on from."""
    whole = ["Hibari Station 10", f"{SERIES} 3", "Inu to Densha 1", "Ō 9"]

    def goes_on(why):
        app.key("Down")
        expect(", Episodio " in held(app), f"↓ on a row {why}, not {app.focus()}")
        app.key("Esc")
        expect(app.sees(f"{PLAYLIST}, 4", role="Heading"), f"Esc back in Inicio {why}")

    app.click("Ver toda la lista de reproducción")
    app.click(like=f"{SERIES}, Episodio 3", role="ListItem", right=True)
    app.choose("Quitar de la lista")
    app.until("it leaves", lambda: len(order(app)) == 3)
    app.until("the keyboard on the one in its place", lambda: held(app).startswith("Inu to Densha, Episodio 1"))
    app.click("Deshacer")
    app.until("Deshacer puts it back", lambda: order(app) == whole)
    goes_on("after Deshacer")
    app.click("Ver toda la lista de reproducción")
    app.click("Vaciar la lista de reproducción")
    app.click("Deshacer")
    app.until("Deshacer fills it again", lambda: order(app) == whole)
    goes_on("once it is full again")
    app.click("Ver toda la lista de reproducción")
    app.key("Down")
    app.key("Menu")
    app.js("app.upNext.removeEpisode(%r, 3)" % slugify(SERIES))
    app.key("Esc")
    app.settle()
    expect(held(app).startswith("Inu to Densha, Episodio 1"), f"the next one, its menu over one gone, not {app.focus()}")
    row = held(app).split(",")[0]
    for key, stop in (("Tab", f"Ver, {row}"), ("Tab", f"Opciones de {row}"),
                      ("Shift+Backtab", f"Ver, {row}"), ("Shift+Backtab", f"{row}, Episodio"),
                      ("Shift+Backtab", "Vaciar")):  # fmt: skip
        app.key(key)
        expect(any(text.startswith(stop) for text in app.focus()["labels"]),
               f"«{stop}» after {key}, not {app.focus()}")  # fmt: skip


@flow("playlist-sizes", prepare=lambda run, profile: write_playlist(
    profile, [("Hibari Station", number) for number in range(1, 12)]))
def playlist_sizes(app):
    """It opens at its top in a large window, and its actions change place with the keyboard on them."""
    rows, play = {"name": "playlistRows"}, "Reproducir"

    def at_its_top(size):
        app.settle()
        expect(app.js("contentY === originY", **rows), f"its top at {size}")
        expect(len(app.find(play, role="Button")) == 1, f"«{play}» once at {size}")

    app.js("window.width = 1920; window.height = 1080")
    app.click("Ver toda la lista de reproducción")
    at_its_top("1920x1080")
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=play, type="Button")
    for width in (820, 1366):
        app.js(f"window.width = {width}")
        at_its_top(width)
        focus = app.focus()
        expect(focus and play in focus["labels"] and focus["shown"], f"the keyboard on «{play}» at {width}, not {focus}")
    # And down the list it stays where it was.
    app.js("currentIndex = 8; positionViewAtIndex(7, 0); forceActiveFocus(Qt.TabFocusReason)", **rows)
    down = "contentY - originY - headerItem.height"
    before = app.js(down, **rows)
    app.js("window.width = 820")
    app.settle()
    expect(app.js(down, **rows) == before, f"the same row on top, not {before} and {app.js(down, **rows)}")


@flow("playlist-tip", prepare=lambda run, profile: write_playlist(
    profile, [("El cartógrafo de las islas que nadie recuerda y la brújula que señala siempre a las mareas", 20)]
    + [("Kaze no Kōkai", number) for number in range(1, 12)]))  # fmt: skip
def playlist_tip(app):
    """The whole name of a cut row leaves the list's own actions in sight."""
    app.js("window.width = 820")
    app.js("libraryPage.openPlaylist()")
    app.settle()
    app.hover(like="El cartógrafo", role="ListItem", in_=rows_of(PLAYLIST))
    app.until("its whole name", lambda: app.sees(like="mareas", type="ToolTip"))
    expect(all(app.frames("visible", 30, like="mareas", type="ToolTip")), "and it stays")
    x, y, width, height = app.js("[parent.mapToItem(null, x, 0).x, parent.mapToItem(null, 0, y).y, width, height]",
                                 like="mareas", type="ToolTip")  # fmt: skip
    row = app.find(like="El cartógrafo", role="ListItem", in_=rows_of(PLAYLIST))[0]["box"][1]
    above = [button for button in app.find(type="Button", in_=rows_of(PLAYLIST)) if button["box"][1] < row]
    expect(any("Reproducir" in button["labels"] for button in above), f"the list's own actions over it, not {above}")
    for button in above:
        left, top, wide, tall = button["box"]
        expect(left + wide <= x or x + width <= left or top + tall <= y or y + height <= top,
               f"«{button['labels'][0]}» clear of it: {button['box']} under {[x, y, width, height]}")
    expect(y + height <= app.js("window.height"), "and it whole in the window")


@flow("playlist-shelf", prepare=lambda run, profile: write_playlist(
    profile, [("Hibari Station", 10), (SERIES, 3), ("Inu to Densha", 1), ("Ō", 9)]))
def playlist_shelf(app):
    """The list emptied from Inicio with Supr: the keyboard on the next card, and then on Para ver."""
    app.js("focusRow()", type="PlaylistShelf")
    app.key("Down")  # the keyboard is in use
    app.js("focusRow()", type="PlaylistShelf")
    for left in ([SERIES, "Inu", "Ō"], ["Inu", "Ō"], ["Ō"]):
        if len(left) == 1:
            app.key("Menu")
            app.choose("Quitar de la lista")
        else:
            app.key("Delete")
        app.settle()
        expect(app.js("app.upNext.count") == len(left), f"one less than {left}")
        expect(held(app).startswith(left[0]) and app.focus()["shown"], f"{left[0]} with the keyboard, not {app.focus()}")
        if len(left) > 1:
            # It leaves by itself with its menu open: as a card, and as a tile.
            slug, number = {SERIES: (slugify(SERIES), 3), "Inu": ("inu-to-densha", 1)}[left[0]]
            app.key("Menu")
            app.js(f"app.upNext.removeEpisode('{slug}', {number})")
            app.key("Esc")
            app.settle()
            expect(held(app).startswith(left[1]) and app.focus()["shown"],
                   f"{left[1]} with the keyboard after the menu of one gone, not {app.focus()}")
            app.js(f"app.upNext.playNext('{slug}', [{number}])")
            app.js("focusRow(0)", type="PlaylistShelf")
            app.settle()
    app.key("Delete")
    app.until("without any, the first of Para ver", lambda: not app.sees(like=PLAYLIST, role="Heading") and
              any(held(app) in card["labels"] for card in app.find(role="Button", in_=rows_of("Para ver"))))
    app.click("Deshacer")
    app.until("the shelf again", lambda: app.sees(f"{PLAYLIST}, 1", role="Heading"))
    expect(held(app) != "" and app.focus()["shown"], f"the keyboard on something in sight, not {app.focus()}")


@flow("notice-keyboard")
def notice_keyboard(app):
    """«Deshacer» with the mouse gives the keyboard back to what had it."""
    app.click("Animes", role="ListItem")
    app.click(like="Fuyu no Denwa", in_=WORKS, right=True)
    app.choose("Seleccionar")
    app.click("Añadir a favoritos", in_=CHOSEN)
    app.click("Deshacer")
    app.until("back where it was", lambda: held(app) == "Añadir a favoritos")
    app.key("Esc")
    expect(not app.sees(in_=CHOSEN), "Esc out of the selection")
    app.js("forceActiveFocus(Qt.TabFocusReason)", **WORKS)
    app.key("Ctrl+a")
    app.click("Más opciones", in_=CHOSEN)
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar")
    app.until("nothing left", lambda: app.js("app.library.total") == 0)
    app.click("Deshacer")
    app.until("all of it back", lambda: app.js("app.library.total") > 50)
    app.key("Down")
    expect(held(app) != "" and app.focus()["shown"], f"the keyboard in the page, not {app.focus()}")


@flow("notice-dialog", prepare=lambda run, profile: write_playlist(
    profile, [("Hibari Station", 10), (SERIES, 3), ("Inu to Densha", 1)]))
def notice_dialog(app):
    """A dialog opened from the button of a notice that goes meanwhile gives the keyboard to who had it before."""
    def on_notice():
        app.until("the notice", lambda: app.sees("Deshacer"))
        app.js("forceActiveFocus(Qt.TabFocusReason)", name="noticeAction")

    def noticed():
        app.click("Ver toda la lista de reproducción")
        app.key("Up")  # not the one that leaves
        before = held(app)
        app.js("app.upNext.removeEpisode('inu-to-densha', 1)")
        on_notice()
        expect(held(app) == "Deshacer", f"the keyboard on the notice, not {app.focus()}")
        app.key("Ctrl+,")
        app.until("the settings over it", lambda: held(app) not in ("", "Deshacer"))
        return before

    before = noticed()
    app.key("Esc")
    app.until("the notice there still, back on it", lambda: held(app) == "Deshacer")
    app.js("hide()", type="Toast")
    app.until("without it, on the row", lambda: held(app) == before)
    app.js("app.upNext.append('inu-to-densha', [1])")
    app.key("Esc")
    before = noticed()
    app.js("hide()", type="Toast")
    app.key("Esc")
    app.until("back on the row", lambda: held(app) == before)

    # The row that had it leaves too: the list, not the page's tab.
    app.js("app.upNext.append('inu-to-densha', [1])")
    app.click(like="Inu to Densha, Episodio 1", role="ListItem", right=True)
    app.key("Esc")
    app.js(f"app.upNext.removeEpisode('{slugify(SERIES)}', 3)")
    on_notice()
    app.js("app.upNext.removeEpisode('inu-to-densha', 1)")
    app.settle()
    app.js("hide()", type="Toast")
    app.until("on the row left", lambda: held(app).startswith("Hibari Station, Episodio 10"))


def nothing_here(run, profile):
    write_playlist(profile, [("Kinmokusei", 1), (SERIES, 6), (SERIES, 7), ("Lemon Soda Detectives", 8)])


@flow("undo-key")
def undo_key(app):
    """Ctrl+Z takes back the last change, with its notice there, gone or without one; and a notice
    does not offer to take back what is not the last."""

    def mark(number):
        app.click(f"Opciones de episodio {number}")
        app.choose("Marcar como visto")
        app.until(f"episode {number} is watched", lambda: not episode(app, number))

    app.anime(SERIES)
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "nothing yet to take back")
    mark(2)
    app.js("hide()", type="Toast")
    app.key("Ctrl+z")
    app.until("back without its notice", lambda: episode(app, 2))
    expect(app.sees("Deshecho · Episodio 2 marcado como visto"), "it says what it took back")
    expect(not app.sees("Deshacer"), "and nothing else to take back")
    app.js("hide()", type="Toast")
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "once")

    mark(2)
    app.click("Deshacer")
    app.until("back with its button", lambda: episode(app, 2))
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "what its button took back is done with")

    mark(2)
    expect(app.sees("Deshacer"), "the mark can be taken back")
    app.click("Añadir a favoritos")
    app.settle()
    expect(not app.sees("Deshacer"), "its notice goes with the next change")
    app.page("Catálogo")
    app.key("Ctrl+z")
    expect(app.sees("Deshecho · Añadido a favoritos"), "the star, from another page")
    app.page("Biblioteca")
    app.until("no favourite", lambda: app.sees("Añadir a favoritos"))
    expect(not episode(app, 2), "and the mark stays")

    # Where a text is written, Ctrl+Z is of the text; and what was done behind a dialog waits.
    mark(3)
    app.key("Ctrl+f")
    app.type("abc")
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "the search takes its own text back")
    app.js("page.forceActiveFocus()", **rows_of("Episodios"))
    app.key("Ctrl+,")
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "nothing taken back from behind Ajustes")
    app.key("Esc")
    app.key("Ctrl+z")
    app.until("then it is", lambda: episode(app, 3))

    # What nothing takes back is the last change too: nothing before it is offered any more.
    mark(3)
    app.js("page.view.setAudio(AnimeView.Dubbed)", **rows_of("Episodios"))
    app.settle()
    expect(not app.sees("Deshacer"), "the notice gone with the audio")
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "and nothing to take back")
    mark(5)
    app.js("app.backup.linked()")
    app.settle()
    expect(not app.sees("Deshacer"), "nor with the videos just linked, whose way back is in Ajustes")
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "and nothing before them to take back")
    mark(4)
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    app.click("Eliminar", role="Button")
    app.until("it is gone", lambda: app.sees("Eliminado de la biblioteca"))
    app.key("Ctrl+z")
    expect(not app.sees(like="Deshecho"), "nothing said to come back of what is deleted")


@flow("undo-joined")
def undo_joined(app):
    """Added from its own page, the way back is what there is to offer; from elsewhere, its page,
    with Ctrl+Z to take it back."""
    app.page("Catálogo")
    app.anime("Mizu no Kioku")
    app.click("Añadir a la biblioteca")
    app.until("it says so, with the way back", lambda: app.sees("Añadido a la biblioteca") and app.sees("Deshacer"))
    expect(not app.sees("Abrir"), "not to open the page it is on")
    app.click("Deshacer")
    app.until("it can be added again", lambda: app.sees("Añadir a la biblioteca", type="Button"))
    joined = "SELECT COUNT(*) FROM anime WHERE in_library = 1"
    works = count(app, joined)
    for add, said in (("addWork", "Añadido a la biblioteca"), ("addForLater", "Añadido a Ver más tarde")):
        app.js("const slot = app.library.weeklySchedule.find(slot => !slot.inLibrary);"
               f"app.library.{add}(slot.slug, slot.title, slot.posterUrl)")
        app.until("from another place, its page", lambda said=said: app.sees(said) and app.sees("Abrir"))
        app.key("Ctrl+z")
        expect(app.sees(f"Deshecho · {said}"), "the last change is that it came in")
        app.until("and out", lambda: count(app, joined) == works)
    app.js("const slot = app.library.weeklySchedule.find(slot => !slot.inLibrary);"
           "app.library.addWork(slot.slug, slot.title, slot.posterUrl)")
    app.until("there again", lambda: count(app, joined) == works + 1)
    with sqlite3.connect(app.profile / "library.sqlite3") as db:  # as a program that asks for it
        db.execute("INSERT INTO download (slug, number, anime_title, state, target_path, queue_order, created_at, updated_at) "
                   "SELECT slug, 1, title, 'queued', '', 99, 1, 1 FROM anime WHERE in_library = 1 "
                   "ORDER BY added_at DESC LIMIT 1")
    db.close()
    app.key("Ctrl+z")
    app.settle()
    expect(not app.sees(like="Deshecho"), "with a download of it going since, nothing said to come back")
    expect(app.sees("Añadido a la biblioteca") and app.sees("Abrir"), "and what was said before still there")
    expect(count(app, joined) == works + 1, "and it stays")


@flow("undo-download", transfers=True, prepare=slow_downloads,
      settings={"downloads/enqueueStartsQueue": "false"})  # fmt: skip
def undo_download(app):
    """What is done with downloads is the last change as any other: Ctrl+Z takes it back with its
    notice gone, and what changed nothing leaves the one before it to take back."""
    slug = slugify(SECOND)

    def held():
        return count(app, f"SELECT COUNT(*) FROM download WHERE slug = '{slug}' AND paused_with_all = 2")

    def ask():
        app.js(f"app.library.downloadWork('{slug}', '{SECOND}', '', [1, 2])")

    def start():
        time.sleep(0.5)  # not the second press of a double one
        app.js(f"app.later.start('{slug}')")

    def takes_back(what):
        app.js("hide()", type="Toast")
        app.key("Ctrl+z")
        app.until(f"it took back «{what}»", lambda: app.sees(f"Deshecho · {what}"))
        expect(not app.sees("Deshacer"), "with nothing else to take back")
        app.js("hide()", type="Toast")
        app.key("Ctrl+z")
        app.settle()
        expect(not app.sees(like="Deshecho"), "once")

    app.page("Descargas")
    app.js("app.downloads.pauseQueue()")
    ask()
    app.until("both for later", lambda: held() == 2)
    takes_back(f"2 episodios de {SECOND} en Descargas, para más tarde")
    app.until("out of Descargas", lambda: not states(app, SECOND))

    ask()
    start()
    app.until("in line", lambda: len(states(app, SECOND)) == 2 and not held())
    app.js(f"app.downloads.moveToLater('{slug}')")
    app.until("for later", lambda: held() == 2)
    takes_back("2 episodios movidos a Más tarde")
    app.until("in line as they were", lambda: len(states(app, SECOND)) == 2 and not held())

    # Asked again, there they are: the last thing done is still what came before.
    app.js(f"app.downloads.moveToLater('{slug}', 0)")
    start()
    app.until("in line once more", lambda: not held())
    app.js("app.settings.enqueueStartsQueue = true")
    ask()
    app.until("it says they are there", lambda: app.sees("Ya están en cola"))
    expect(not app.sees("Deshacer"), "with nothing of it to take back")
    takes_back(f"2 episodios de {SECOND} en cola")
    app.until("back for later", lambda: held() == 2)

    # The disk says what does not fit once something else was done: told, with that one to take back.
    app.js(f"app.library.downloadWork('{slugify(FIRST)}', '{FIRST}', '', [1])")
    app.js(f"app.library.setFavorite(['{slug}'], true)")
    app.js("app.library.requests.told('No cabe todo en el disco', 'Almacenamiento', 'Episodio 1 en cola', true, true)")
    app.until("what does not fit", lambda: app.sees("No cabe todo en el disco") and app.sees("Almacenamiento"))
    expect(not app.sees("Deshacer"), "with no way back of what is not the last change")
    takes_back("Añadido a favoritos")

    # Cancelled from the page of the work, which nothing takes back: nor what was before it.
    start()
    app.until("in line for its page", lambda: not held())
    app.anime(SECOND)
    app.js("page.view.cancelSeries()", **rows_of("Episodios"))
    app.until("cancelled", lambda: "queued" not in states(app, SECOND).values())
    expect(not app.sees("Deshacer"), "the notice gone with them")
    app.key("Ctrl+z")
    app.settle()
    expect(not app.sees(like="Deshecho"), "and nothing to take back")


@flow("notice-place")
def notice_place(app):
    """Over a dialog the notice is above; once the last one closes it is at the foot again."""

    def at():
        x, y, width, height = app.find(type="Toast")[0]["box"]
        return "above" if y < 100 else "foot" if y > 500 else y

    app.anime(SERIES)
    app.click("Opciones de episodio 2")
    app.choose("Marcar como visto")
    app.until("the notice", lambda: app.sees("Deshacer"))
    expect(at() == "foot", f"at the foot, not {at()}")
    app.key("Ctrl+,")
    app.until("over Ajustes, above", lambda: at() == "above")
    app.key("Esc")
    app.until("and back at the foot", lambda: at() == "foot")
    expect(app.sees("Deshacer"), "with its button still")


@flow("playlist-blocked", prepare=nothing_here)
def playlist_blocked(app):
    """On Inicio too, why nothing of it plays: beside the button, or on it where that does not fit."""
    why = "Ningún episodio está descargado"
    play = "Reproducir la lista de reproducción"
    expect(not app.sees(like=why), "no room for it beside the button")
    app.hover(play)
    app.until("the reason under the pointer", lambda: app.sees(like=why))
    app.hover("Ver toda la lista de reproducción")
    app.until("gone with the pointer", lambda: not app.sees(like=why))
    for _ in range(40):
        if held(app) == play:
            break
        app.key("Tab")
    expect(held(app) == play and app.focus()["framed"], f"the keyboard on it, not {app.focus()}")
    app.until("the reason with the keyboard", lambda: app.sees(like=why))
    app.key("Return")
    expect(app.js("app.upNext.count") == 4, "and nothing plays")
    app.key("Tab")
    app.until("gone with the keyboard", lambda: not app.sees(like=why))
    app.js("width = 1500", type="PlaylistShelf")  # a window is never wider than its screen
    app.until("beside the button, with room", lambda: app.sees(like=why))
    app.key("Shift+Backtab")

    # What can be played comes and goes with the keyboard on the button: it stays there, and works.
    expect(held(app) == play, f"back on it, not {app.focus()}")
    app.js("app.upNext.append('hibari-station', [10])")
    app.until("one of them can be played", lambda: app.js("app.upNext.playable"))
    app.js("app.upNext.removeEpisode('hibari-station', 10)")
    app.until("none again", lambda: not app.js("app.upNext.playable"))
    expect(held(app) == play and app.focus()["framed"], f"the keyboard still on it, not {app.focus()}")
    app.js("app.upNext.append('hibari-station', [10])")
    app.until("and again one", lambda: app.js("app.upNext.playable"))
    expect(held(app) == play and app.focus()["framed"], f"the keyboard on it all along, not {app.focus()}")
    app.key("Return")
    app.until("Enter plays it, and it leaves once watched", lambda: app.js("app.upNext.count") == 4, 60)
    app.js("app.upNext.clear()")
    app.until("without the list, on something in sight", lambda: held(app) != "" and app.focus()["shown"])


def one_behind(run, profile):
    """Ō: the ninth, on disk and aired today, with the eighth not watched yet."""
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute("UPDATE episode SET state = 0 WHERE slug = ? AND number = 8", [slugify("Ō")])
    db.close()


@flow("playlist-cards", prepare=one_behind)
def playlist_cards(app):
    """A card about an episode adds that one, whatever comes next in its work."""
    schedule = {"name": "schedulePage"}
    app.page("Horario")
    for entry, said in (("Añadir a la lista de reproducción", "Episodio 9 añadido a la lista de reproducción"),
                        ("Reproducir a continuación", "Episodio 9 se reproducirá a continuación")):  # fmt: skip
        app.click(like="Ō, episodio 9", role="Button", in_=schedule, right=True)
        app.choose(entry)
        app.until(f"«{said}»", lambda said=said: app.sees(said))
        expect(app.js("app.upNext.rowOf(%r, 9)" % slugify("Ō")) == 0, "the ninth in the list")
        app.js("app.upNext.clear()")
    app.page("Biblioteca")
    app.click(like="Ō, Ep. 9", in_={"type": "UpcomingAgenda"}, right=True)
    app.choose("Añadir a la lista de reproducción")
    app.until("Inicio's agenda too", lambda: app.js("app.upNext.count") == 1)
    expect(app.js("app.upNext.rowOf(%r, 9)" % slugify("Ō")) == 0, "the ninth from Inicio's agenda")


@flow("playlist-long", prepare=lambda run, profile: write_playlist(
    profile, [("Kaze no Kōkai", number) for number in range(1, 413)]
    + [(title, number) for title in ("Lemon Soda Detectives", "Inu to Densha", "Tsumugi to Yoru no Ichiba",
       "Yoru no Zakkaya", "Hibari Station", "Sora no Kagi", "Tōdai no Futari") for number in range(1, 13)]
    + [("Ō", number) for number in range(1, 5)]))  # fmt: skip
def playlist_long(app):
    """Five hundred: the page opens at once, and a move makes no row again but its own."""
    rows = rows_of(PLAYLIST)
    app.wait("app.upNext.count === 500")
    app.send("away")
    # console.time() reads a clock of its own: the app's stands still in a walk.
    app.js("console.time('playlist open'); libraryPage.openPlaylist(); console.timeEnd('playlist open')")
    app.settle()
    app.click(name="downloadPlaylist")
    folder = app.js("app.settings.nativeDownloadDirectory")
    expect(app.sees(like=f" animes, en {folder}."), "where, as this system writes a folder")
    app.key("Esc")
    same = app.js("""(() => {
        const before = [0, 1, 2, 3].map(index => itemAtIndex(index))
        console.time('playlist move')
        step(0, 1)
        forceLayout()
        console.timeEnd('playlist move')
        return before[1] === itemAtIndex(0) && before[0] === itemAtIndex(1) && before[3] === itemAtIndex(3)
    })()""", **rows)
    print(*(line for line in app.output().splitlines() if "playlist" in line), sep="\n")
    expect(same, "the same rows in other places, none made again")
    app.settle()
    app.js("model.move(1, 499); reveal(499)", **rows)
    app.settle()
    expect(app.js("itemAtIndex(499)?.number", **rows) == 1, "the first at the end, and in sight")
    expect(app.sees(PLAYLIST, role="ToolBar"), "playing it still at hand down there")
    there = held(app)
    app.key("Shift+Backtab")
    expect(app.focus()["name"] == "playPlaylistBar", f"one Shift+Tab from the rows, not {app.focus()}")
    app.key("Tab")
    expect(held(app) == there, f"and Tab back to the same row, not {app.focus()}")
    expect(app.js("[...Array(499).keys()].every(row => model.rowOf('kaze-no-kokai', row + 2) === row || row > 410)",
                  **rows), "and the rest in their order")  # fmt: skip


# ---- The home


def shelf(app, name):
    """The works of a row of the home, each once."""
    cards = [card for kind in ("PosterCard", "EpisodeCard") for card in app.find(type=kind, in_=rows_of(name))]
    cards.sort(key=lambda card: card["box"][0])
    found = [card["labels"][0] for card in cards]
    expect(len(found) == len(set(found)), f"each work once in {name}, not {found}")
    return found


@flow("home")
def home(app):
    # The queue is read once the page is there, and takes from the row what it already holds.
    app.until("the queue is read", lambda: "Hibari Station" not in shelf(app, "Para descargar"))
    expect(shelf(app, "Para ver")[0] == "Hibari Station", "what goes on first")
    expect(not app.sees(type="HomeDiscovery", hidden=True), "what others follow not even asked for")


@flow("home-changes", transfers=True, prepare=slow_downloads)
def home_changes(app):
    first, second, third, *_ = shelf(app, "Para descargar")
    for title in (first, third):
        app.js(f"app.library.downloadPendingOf('{slugify(title)}')")
    app.until("two leave the row at once", lambda: shelf(app, "Para descargar")[0] == second)
    for title in (first, third):
        app.js(f"app.downloads.cancelSeries('{slugify(title)}')")
    app.until("and come back to their places",
              lambda: shelf(app, "Para descargar")[:3] == [first, second, third])  # fmt: skip


def moved(app, title, count=45):
    """Where the row is in each of the next frames."""
    return app.frames("contentX - originX", count, **rows_of(title))


def slid(way, start, end, page, what):
    """From one place to another as a hand would: on its way at once (within three frames, on the
    busiest PC), always onwards, never a big step, and there at the end. At rest it is on a whole pixel."""
    steps = [after - before for before, after in zip([start, *way], way)]
    if end < start:
        steps = [-step for step in steps]
    expect(abs(way[-1] - end) < 0.5, f"{what}: at {end:.0f}, not at {way[-1]:.0f}")
    expect(max(steps[:3]) > 1, f"{what}: on its way at once, not {way}")
    expect(min(steps) > -0.6, f"{what}: always onwards, not {way}")
    expect(max(steps) <= page / 4, f"{what}: no step of {max(steps):.0f} on a page of {page:.0f}")
    expect(sum(step > 0.5 for step in steps) >= 10, f"{what}: seen on its way, not {way}")


@flow("shelves")
def shelves(app):
    """A row of the home, with the arrows, the wheel, a touchpad and the keyboard."""
    title = "Para descargar"
    row, cards = {"label": title, "type": "Shelf"}, rows_of(title)

    def page():
        return app.js("columns * stride", **row)

    def pictures():
        """How many of the cards that are there have theirs, by the place of each."""
        pictures = app.find(type="Picture", in_=cards)
        ready = [app.js("ready", type="Picture", in_=cards, nth=at) for at in range(len(pictures))]
        return sum(ready), len(ready)

    def to_the_end():
        while app.find("Siguientes", in_=row)[0]["enabled"]:
            app.click("Siguientes", in_=row)

    app.until("the queue is read", lambda: "Hibari Station" not in shelf(app, title))
    app.until("the next page is ready", lambda: pictures()[0] >= app.js("2 * columns", **row))
    top = app.find(**row, hidden=True)[0]["box"][1]
    app.js(f"contentY = Math.min(contentY + {top} - 200, contentHeight - height)", id="LibraryHome.page")
    page, stride = page(), app.js("stride", **row)
    end = app.js("last", **row) * stride

    app.press_again("Siguientes", in_=row)
    slid(moved(app, title), 0, page, page, "one press")
    app.press_again("Anteriores", in_=row)
    slid(moved(app, title), page, 0, page, "and back")
    app.press_again("Siguientes", in_=row)
    start = moved(app, title, 6)
    app.press_again("Siguientes", in_=row)
    slid(start + moved(app, title), 0, min(2 * page, end), page, "two presses in a row")
    before = pictures()
    expect(before[0] == before[1], f"every picture that is there, not {before}")
    app.settle()
    to_the_end()
    expect(abs(moved(app, title, 1)[0] - end) < 0.5, "the last page, whole")
    app.wheel(title, y=-120, shift=True, **{"list": True})
    expect(max(abs(at - end) for at in moved(app, title, 20)) < 0.5, "nothing past the end")

    # Mayús with the usual wheel, as Windows and Linux send it, and a wheel that tilts.
    for turn in ({"y": 120, "shift": True}, {"x": 120}):
        app.wheel(title, list=True, **turn)
        slid(moved(app, title), end, end - stride, page, f"a notch back with {turn}")
        app.wheel(title, list=True, **{key: -value if value is not True else value for key, value in turn.items()})
        slid(moved(app, title), end - stride, end, page, f"a notch on with {turn}")
    app.wheel(title, list=True, y=120, shift=True)
    way = moved(app, title, 3)
    app.wheel(title, list=True, y=120, shift=True)
    slid(way + moved(app, title), end, end - 2 * stride, page, "two notches")

    # Fingers: it goes with them and, let go, stops on a whole card.
    place = end - 2 * stride
    way = []
    for _ in range(10):
        app.wheel(title, list=True, x=15)
        way += moved(app, title, 1)
    expect(place - way[-1] > 60 and way == sorted(way, reverse=True), f"it follows the fingers, not {way}")

    def off():
        """How far from a whole card, but for the fraction of a pixel a row at rest leaves out."""
        at = moved(app, title, 1)[0]
        return abs(at - round(at / stride) * stride)

    app.until("on a whole card", lambda: off() < 0.5)
    expect(moved(app, title, 1)[0] <= way[-1] + 0.5, "further on, not back")

    # The usual wheel is the page's.
    at, top = moved(app, title, 1)[0], app.js("contentY", id="LibraryHome.page")
    app.wheel(title, list=True, y=-120)
    app.frames("0", 10)
    expect(app.js("contentY", id="LibraryHome.page") != top, "the page goes down")
    expect(moved(app, title, 1)[0] == at, "and the row stays")

    # The keyboard, a card at a time past the edge.
    app.settle()
    to_the_end()
    app.js("focusRow()", **row)
    first = app.js("first", **row)
    app.js(f"currentIndex = {first}", **cards)
    app.send("key", text="Left", quick=True)
    slid(moved(app, title), end, end - stride, page, "← past the edge")
    before = pictures()
    expect(before[0] == before[1], f"what was seen, with its picture, not {before}")


# ---- Schedule and search


@flow("schedule")
def schedule(app):
    page = {"name": "schedulePage"}
    tabs = {"type": "DayTabs", "in": page}

    def works():
        """The works on view, by what each card says: «Ō, episodio 9, 15:02, Emitido»."""
        cards = app.find(like=", episodio ", role="Button", in_=page)
        return {next(text for text in card["labels"] if ", episodio " in text).split(", episodio ")[0]
                for card in cards}  # fmt: skip

    def check_divider_and_dot(today_label, sunday_label):
        today_tab = app.find(today_label, type="TabButton", in_=tabs)
        expect(len(today_tab) == 1, f"today tab {today_label!r} shown")
        dot = app.find(name="scheduleTodayDot", in_=tabs)
        expect(len(dot) == 1, "today dot shown")
        tbox, dbox = today_tab[0]["box"], dot[0]["box"]
        expect(tbox[0] < dbox[0] and dbox[0] + dbox[2] < tbox[0] + tbox[2],
               f"today dot inside {today_label!r}: tab={tbox}, dot={dbox}")  # fmt: skip
        dom = app.find(sunday_label, type="TabButton", in_=tabs)[0]["box"]
        div = app.find(name="scheduleWeekDivider", in_=tabs)[0]["box"]
        week = app.find("Toda la semana", type="TabButton", in_=tabs)[0]["box"]
        expect(dom[0] + dom[2] < div[0] and div[0] + div[2] < week[0],
               f"divider between {sunday_label!r} and Toda la semana: dom={dom}, div={div}, week={week}")  # fmt: skip

    def check_week_visible(target, where):
        expect(target.js("currentIndex === 7 && itemAt(7).checked && itemAt(7).Accessible.selected", **tabs),
               f"week tab selected ({where})")  # fmt: skip
        tbox = target.find(**tabs)[0]["box"]
        week_matches = target.find("Toda la semana", type="TabButton", in_=tabs)
        expect(len(week_matches) == 1 and week_matches[0]["shown"], f"week tab shown ({where})")
        wbox = week_matches[0]["box"]
        expect(tbox[0] - 0.5 <= wbox[0] and wbox[0] + wbox[2] <= tbox[0] + tbox[2] + 0.5,
               f"week tab unclipped inside DayTabs ({where}): tabs={tbox}, week={wbox}")  # fmt: skip

    def day_labels(is_compact):
        return ("Mié 18", "Vie 20", "Dom 22") if is_compact else ("Miércoles 18", "Viernes 20", "Domingo 22")

    app.js("window.width = 1366")
    app.settle()
    app.page("Horario")
    today = works()
    expect({"Ō", "Sora no Kagi", "Asagao no Rakugo"} <= today, f"Wednesday's works, not {today}")
    # Windows makes no window wider than its screen (1024 px on GitHub Actions), where compact tabs apply.
    initial_compact = app.js("window.width") < 1160
    expect(app.js("compact", **tabs) == initial_compact,
           f"compact={initial_compact} at {app.js('window.width')} px")  # fmt: skip
    today_label, friday_label, sunday_label = day_labels(initial_compact)
    expect(app.sees(today_label, type="TabButton", in_=tabs), "today keeps its real weekday and date")
    expect(not app.sees(like="Hoy ", type="TabButton", in_=tabs), "today never replaced with Hoy")
    wed = app.find(today_label, type="TabButton", in_=tabs)[0]
    expect(any("Miércoles 18, hoy" in label for label in wed["labels"]), f"today's accessible name keeps hoy: {wed}")
    expect(app.js("itemAt(2).Accessible.selected && !itemAt(7).Accessible.selected", **tabs),
           "Accessible.selected mirrors checked tab")  # fmt: skip
    check_divider_and_dot(today_label, sunday_label)

    # Keyboard ←/→/Home/End walks all 8 stops (0..7) without breaking activeFocusOnTab.
    app.js("itemAt(day).forceActiveFocus(Qt.TabFocusReason)", **tabs)
    app.settle()
    app.key("Home")
    walked = [app.js("currentIndex", **tabs)]
    for _ in range(7):
        app.key("Right")
        walked.append(app.js("currentIndex", **tabs))
        expect(app.focus()["framed"], f"keyboard focus ring on tab {walked[-1]}")
        expect(app.js(f"itemAt({walked[-1]}).Accessible.selected", **tabs),
               f"Accessible.selected follows keyboard tab {walked[-1]}")  # fmt: skip
    expect(walked == list(range(8)), f"Home then → across all 8 tabs, not {walked}")
    check_divider_and_dot(today_label, sunday_label)  # today dot stays visible on Toda la semana
    app.key("Left")
    expect(app.js("currentIndex", **tabs) == 6, "← from Toda la semana to Domingo")
    app.key("End")
    expect(app.js("currentIndex", **tabs) == 7, "End jumps to Toda la semana")
    app.key("Home", "Right", "Right")
    expect(app.js("currentIndex", **tabs) == 2, "back to today via keyboard")

    # Every desktop width from 820 to 1366 fits all 8 tabs + divider without horizontal clipping.
    for width in (820, 980, 1024, 1100, 1159, 1160, 1366):
        app.js(f"window.width = {width}")
        app.settle()
        if app.js("window.width") < width:
            break  # Windows makes no window wider than its screen, 1024 at GitHub
        want_compact = width < 1160
        expect(app.js("compact", **tabs) == want_compact, f"compact={want_compact} at {width} px")
        expect(app.js("contentWidth <= width", **tabs),
               f"day tabs fit without overflow at {width} px: "
               f"contentWidth={app.js('contentWidth', **tabs)}, width={app.js('width', **tabs)}")  # fmt: skip
        expect(app.js("contentX", **tabs) == 0, f"contentX stays 0 at {width} px")
        w_today, _, w_sunday = day_labels(want_compact)
        expect(app.sees(w_today, type="TabButton", in_=tabs), f"{w_today!r} at {width} px")
        expect(not app.sees(like="Hoy ", type="TabButton", in_=tabs), f"never Hoy at {width} px")
        check_divider_and_dot(w_today, w_sunday)
        tbox = app.find(**tabs)[0]["box"]
        all_tabs = app.find(type="TabButton", in_=tabs)
        expect(len(all_tabs) == 8 and len({round(t["box"][1]) for t in all_tabs}) == 1,
               f"all 8 tabs on one row at {width} px: {all_tabs}")  # fmt: skip
        for tab in all_tabs:
            box = tab["box"]
            expect(tbox[0] - 0.5 <= box[0] and box[0] + box[2] <= tbox[0] + tbox[2] + 0.5,
                   f"tab unclipped at {width} px: tabs={tbox}, tab={tab}")  # fmt: skip

    # Selecting Toda la semana and resizing 1366 → 980 → 820 keeps weekTab visible and selected.
    app.click("Toda la semana", type="TabButton", in_=tabs)
    for width in (1366, 980, 820):
        app.js(f"window.width = {width}")
        app.settle()
        expect(app.js("contentWidth <= width", **tabs), f"week view day tabs fit at {width} px")
        check_week_visible(app, f"resize {width}")

    app.js("window.width = 1366")
    app.settle()
    app.click(friday_label, type="TabButton", in_=tabs)
    expect("Hibari Station" in works() and not works() & today, "only Friday's works")
    check_divider_and_dot(today_label, sunday_label)  # today dot stays visible on another day
    app.click("Solo los que sigo")
    expect("Fūrin Yokochō" not in works(), "only what the library has")
    app.click("Solo los que sigo")
    app.click(like="Hibari Station, episodio", role="Button", in_=page)
    expect(app.sees("Hibari Station", name="pageTitle"), "the page of the work")
    app.click("Volver a Horario")
    expect("Hibari Station" in works(), "the way back to the same day")

    # Startup in "week" mode at 980 px keeps Toda la semana selected and unclipped; even under
    # forced overflow at 820 px, ensureVisible scrolls weekTab into view instead of clipping it.
    week_profile = app.profile / "week-start"
    write_profile(app.profile.parent / "template", week_profile, app.run.library, app.run.answers,
                  downloads=False, settings={"ui/scheduleViewMode": "week"})
    try:
        with App(app.exe, week_profile, "980x700", 1, app.run.api, iso(app.run.library.now),
                 app.run.base, False, app.theme, app.run.environment) as week_app:
            week_app.page("Horario")
            expect(week_app.js("compact", **tabs), "startup 980 px uses compact tabs")
            expect(week_app.js("contentWidth <= width", **tabs), "startup 980 px fits without overflow")
            check_week_visible(week_app, "startup 980 week")
            week_app.js("counts = ['999','999','999','999','999','999','999','9999']", **tabs)
            week_app.settle()
            week_app.js("window.width = 820")
            week_app.settle()
            expect(week_app.js("contentWidth > width && contentX > 0", **tabs),
                   "overflow on resize scrolls active weekTab into view")  # fmt: skip
            check_week_visible(week_app, "overflow 820 week")
            week_app.js("window.width = 980")
            week_app.settle()
            expect(week_app.js("contentWidth <= width && contentX === 0", **tabs),
                   "widening back clamps contentX to 0")  # fmt: skip
            check_week_visible(week_app, "widened 980 week")
            if wrong := week_app.wrong():
                raise Failure("week startup complaints:\n" + "\n".join(wrong))
    finally:
        shutil.rmtree(week_profile, ignore_errors=True)


@flow("server-down")
def server_down(app):
    """A server that answers badly is not a lost connection: what was saved says it is not up to
    date, on every page, until it answers."""
    behind = {"Catálogo": "El catálogo no está al día", "Horario": "El horario no está al día",
              "Biblioteca": "El horario no está al día"}  # fmt: skip
    asked = {"Catálogo": "app.catalog.reload()", "Horario": "app.library.retrySchedule()"}
    waiting = "app.catalog.loading || app.library.scheduleRefreshing"
    app.page("Catálogo")
    app.wait(f"!({waiting})")
    app.run.broken = True
    for ask in asked.values():
        app.js(ask)
    app.wait(f"!({waiting})")
    for page, text in behind.items():
        app.page(page)
        expect(app.sees(like=text), f"{text}, in {page}")
        expect(not app.sees(like="Sin conexión"), f"no lost connection in {page}")
    app.run.broken = False
    for page in asked:
        app.page(page)
        app.click("Reintentar")
        app.until("it is up to date", lambda: not app.sees(like=behind[page]))


@flow("search")
def search(app):
    """The library's own search, and the one over everything (Ctrl+K), as a person types."""

    def listed():
        """The works in the library's list, as the list shows them: not those it makes ahead."""
        rows = app.find(role="ListItem", in_=rows_of("Biblioteca"))
        rows = [row for row in rows if row["box"][1] < int(SIZE.split("x")[1])]
        return [row["labels"][0] for row in sorted(rows, key=lambda row: row["box"][1])]

    def lists(what, holds):
        """The list asked once for each look, until it holds what was typed."""
        app.until(what, lambda: holds(listed()), 10)

    whole = listed()
    app.key("Tab", "Ctrl+F")
    app.type("tennis")
    lists("one work in the list", lambda rows: rows == ["Kumo no Shita no Tennis"])
    app.key("Esc")
    lists("the whole list back", lambda rows: rows == whole)
    app.click("Inicio")  # the mouse, and then the keyboard at once
    app.key("Ctrl+F")
    for asked, title in {
        "yuki": "Yuki no Meikyū",  # far down the list: its row is made anew
        "MEIKYU": "Yuki no Meikyū",
        "ryusei kit": "Ryūsei Kitchen",
        "segunda travesia": "Hoshikuzu Ferry",
    }.items():
        app.type(asked)
        found = 2 if title == "Hoshikuzu Ferry" else 1
        lists(f"{title} first for «{asked}», and nothing else",
              lambda rows: rows[:1] == [title] and len(rows) == found)
        app.key("Ctrl+A", "Delete")
    lists("the whole list back when nothing is asked", lambda rows: rows == whole)

    app.type("mizu")
    app.click("Buscar en el catálogo", role="Button")
    app.until("the catalogue finds it", lambda: app.sees("Mizu no Kioku", role="Button"))
    expect(not app.sees("Sora no Kagi", role="Button"), "nothing else among the results")
    app.click("Mizu no Kioku", role="Button")
    app.click("Añadir a la biblioteca")
    app.until("it is added", lambda: not app.sees("Añadir a la biblioteca"))
    app.page("Biblioteca")
    app.until("it is in the library's list", lambda: "Mizu no Kioku" in listed())

    # Over everything, letter by letter: faster than the catalogue, slower than it, with its
    # answers in the middle of a word and without it. The row that is lit opens.
    for how, lag, pause, words in (
        ("fast", 0, 0.03, ("zutto", "mi", "yane")),
        ("slowly", 0, 0.45, ("tonari", "ho", "astronomer")),
        ("with late answers", 0.35, 0.3, ("ichigo", "tempor", "zutto tonari no")),
        ("without the catalogue", 0, 0.3, ("hibari", "lemon", "ryusei")),
    ):
        app.run.lag, app.run.broken = lag, how == "without the catalogue"
        for word in words:
            app.key("Ctrl+K")
            for end in range(1, len(word) + 1):
                app.type(word[end - 1])
                in_hand(app, f"«{word[:end]}», typed {how}")
                time.sleep(pause)
            title = answered(app, f"«{word}», typed {how}")
            app.key("Return")
            opened = app.find(name="pageTitle")
            expect(opened and opened[0]["labels"][0] == title,
                   f"{title}, lit for «{word}» typed {how}, not {opened}")  # fmt: skip
    app.run.lag = 0

    # The catalogue down, and nothing by that name here: asked again, it answers.
    app.key("Ctrl+K")
    app.type("rakugo")
    app.wait("!search.searching", **PANEL)
    expect(app.sees("No hay resultados de «rakugo»"), "nothing without the catalogue")
    expect(not app.sees("Buscar en el catálogo", in_=PANEL), "nowhere to go that is down")
    app.click("Reintentar", in_=PANEL)
    app.wait("!search.searching", **PANEL)
    expect(app.focus()["name"] == "searchField", "the keyboard still where it writes")
    app.run.broken = False
    app.key("Return")
    expect(answered(app, "«rakugo», asked again") == "Asagao no Rakugo", "what it found")
    app.run.broken = True
    app.key("Ctrl+A")
    app.type("...")
    app.wait("!search.searching", **PANEL)
    expect(app.js("count", **RESULTS) == 0, "no page nor action for three dots")
    app.key("Esc")


@flow("browse")
def browse(app):
    """The catalogue from deep in it: an anime and back, another width, a search, each filter and no
    network."""
    grid = rows_of("Catálogo")

    def place():
        return app.js("contentY - originY", **grid)

    app.page("Catálogo")
    app.click("Orden", role="ComboBox")
    app.key("Esc", "Tab", *["Down"] * 4)
    here, work = place(), app.focus()["labels"]
    expect(here > 600, f"the arrows to take the page along, not to {here}")
    app.key("Return")
    expect(app.sees(work[0], name="pageTitle"), f"the page of {work[0]}")
    app.key("Esc")
    expect((place(), app.focus()["labels"]) == (here, work), "the same place and work, back")

    first = "indexAt(leftMargin + 10, contentY + topMargin + 90)"
    before = app.js(first, **grid)
    app.js("width = 840")
    app.settle()
    columns = app.js("Math.floor((width - leftMargin) / cellWidth)", **grid)
    expect(0 <= before - app.js(first, **grid) < columns, "the same posters in a narrow window")
    app.js(f"width = {SIZE.split('x')[0]}")
    app.settle()
    expect(app.js(first, **grid) == before, "and back in the wide one")

    app.click("Buscar en el catálogo", role="EditableText")
    app.type("yuki")
    app.until("only its results", lambda: not app.sees("Buscando…"))
    expect(app.sees("Yuki no Meikyū", role="Button"), "the result, from its top")
    order = {"label": "Orden", "role": "ComboBox"}
    expect(app.js("displayText", **order) == "Más populares", "a search by what is best known")
    expect(not app.sees("Quitar filtros"), "no filter to take away")
    app.type("zz")
    app.until("nothing found", lambda: app.sees("Ningún anime coincide con «yukizz»"))
    # The one in the box, and the one under what is said.
    app.click("Limpiar búsqueda", role="Button", nth=1)
    app.until("the whole catalogue", lambda: app.sees("Episodios recientes"))
    expect(app.js("displayText", **order) == "Recién añadidos", "and the last ones added out of it")
    expect("Buscar en el catálogo" in app.focus()["labels"], "the keyboard in the search")

    for state, one, other in (("Finalizado", "Hoshikuzu Ferry", "Fuyu no Denwa"),
                              ("Próximamente o en pausa", "Fuyu no Denwa", "Hoshikuzu Ferry")):  # fmt: skip
        app.click("Estado", role="ComboBox")
        app.click(state, role="ListItem")
        app.until(f"only what is {state}", lambda: app.js("!app.catalog.loading")
                  and app.sees(one, role="Button") and not app.sees(other, role="Button"))  # fmt: skip
    app.click("Quitar filtros", role="Button")
    app.until("the whole catalogue", lambda: app.sees("Episodios recientes"))

    app.run.broken = True

    def failed():
        app.scroll(grid)  # past the pages it had saved
        return app.sees(like="No se pudieron cargar más animes.")

    app.until("why no more came", failed)
    had = app.js("count", **grid)
    app.run.broken = False
    app.click("Reintentar")
    app.until("the next page", lambda: app.js("count", **grid) > had)

    # By the keyboard: two formats, the years from one on, and all of it back at once.
    app.click(like="Formato: ")
    app.key("Tab", "Space", "Tab", "Space", "Esc")
    expect(app.sees("Formato: Película, OVA"), "the formats chosen, on their field")
    app.key("Tab", "Tab", "Tab", "Return")
    expect(app.sees("Desde", role="ComboBox"), "the years, after the genre")
    app.key(*["Down"] * 4, "Esc")  # past «Cualquiera», from 2026 back
    expect(app.sees("Año: Desde 2023"), "from 2023 on")
    app.until("films and OVAs since 2023", lambda: app.js("!app.catalog.loading")
              and app.js("count", **grid) == 3)  # fmt: skip
    app.click("Quitar filtros", role="Button")
    app.until("the whole catalogue", lambda: app.sees("Episodios recientes"))
    app.wait("!app.catalog.loading")
    expect(app.sees("Formato: Todos los formatos") and app.sees("Año: Cualquier año"), "none on")


# ---- The library

HOME = {"name": "homePane"}
WORKS = rows_of("Animes")
CHOSEN = {"type": "SelectionActions"}


def at(app, view):
    return app.js("contentY - originY", **view)


@flow("home-places")
def home_places(app):
    """What each part of the home opens, and the way back to the same place of it."""
    app.click(like="Ver ficha de ", in_=HOME)
    expect(app.sees("Ō", name="pageTitle"), "the page of the work that leads")
    app.key("Alt+Left")
    app.scroll(HOME, 0.4)
    app.click(like="Descargar 2", role="Button", in_=HOME)
    expect(app.sees(like="¿Descargar "), "a large batch to ask first")
    app.click("Cancelar")
    place = at(app, HOME)
    app.click(like="Minatogawa Rowing 2, Ep.", role="Button", in_=HOME)
    expect(app.sees("Minatogawa Rowing 2", name="pageTitle"), "its page")
    app.key("Alt+Left")
    expect(at(app, HOME) == place, "the home where it was")
    app.click(like="21:30, Kuroshio Delivery")
    expect(app.sees("Kuroshio Delivery", name="pageTitle"), "the page of what airs")
    app.key("Alt+Left")
    app.click("Ver horario")
    expect(app.sees("Toda la semana"), "the schedule")


@flow("first-start", variant="empty")
def first_start(app):
    """With nothing in it, the home says where to begin, whole on the first view and with nothing
    beside it; the first steps, once hidden, stay so."""
    expect(app.sees("Tu biblioteca está vacía") and app.sees("Hoy se emite"), "where to begin")
    app.until("the episodes added last", lambda: app.sees("Episodios recientes"))
    steps = [app.find(like=f"{number}. ")[0]["box"] for number in (1, 2, 3)]
    foot = app.js("window.contentItem.height")
    expect(steps[0][1] < steps[1][1] < steps[2][1] and steps[2][1] + steps[2][3] < foot, f"the three steps: {steps}")
    expect(not app.sees(type="LibraryList"), "no list with nothing to list")
    app.key("Ctrl+F")  # nothing to search in either
    app.js("indexOfValue('system') >= 0 && activated(currentIndex = indexOfValue('system'))",
           label="Reproductor", role="ComboBox")  # fmt: skip
    expect(app.js("app.settings.player") == "system", "the player chosen in its step")
    # Its order for the keyboard is that of the steps, and ends in what others follow.
    app.js("forceActiveFocus(Qt.TabFocusReason)", label="Ocultar los primeros pasos", type="Button")
    walked = []
    for _ in range(4):
        app.key("Tab")
        walked.append(app.focus()["labels"][0])
    expect(walked == ["Explorar el catálogo", "Buscar tus episodios…", "Cambiar…", "Reproductor"],
           f"step by step, not {walked}")  # fmt: skip
    app.click("Ocultar los primeros pasos")
    expect(not app.sees(like="1. "), "the first steps away")
    expect(app.sees("Tu biblioteca está vacía"), "and still why there is nothing")
    kept = "String(app.settings.value('library/firstStepsHidden'))"
    expect(app.js(kept) == "true", "it kept")
    app.click("Explorar el catálogo")
    app.until("the catalogue", lambda: app.sees("Asagao no Rakugo", role="Button"))


@flow("first-day", variant="empty", transfers=True, prepare=slow_downloads)
def first_day(app):
    """From the first window to the first episode downloading, in three presses."""
    app.click("Explorar el catálogo")
    app.until("the catalogue", lambda: app.sees("Asagao no Rakugo", role="Button"))
    app.click("Asagao no Rakugo", role="Button", nth=0)
    app.until("its page with its episodes", lambda: app.sees(like="Descargar", type="Button"))
    offered = [text for row in app.find(like="Descargar", type="Button") for text in row["labels"][:1]]
    app.click(offered[0], type="Button")
    app.until("it on its way", lambda: "downloading" in states(app, "Asagao no Rakugo").values())
    app.page("Biblioteca")
    app.click("Inicio", role="ListItem")
    expect(not app.sees("Tu biblioteca está vacía"), "the home of a library with an anime")
    expect(app.sees("Episodios recientes"), "and what others follow, under the little it has")


@flow("first-files", variant="empty", prepare=some_files)
def first_files(app):
    """Who comes with files: the folder says which anime they are of, and they join the library."""
    dialog = {"type": "EpisodeSearchDialog"}
    app.first_files()
    expect(app.sees("3 episodios encontrados · 2 vídeos no reconocidos"), "how many")
    said = [text for row in app.find(like="Se añade a tu biblioteca") for text in row["labels"][:1]]
    expect(len(said) >= 2, f"what joins the library, not {said}")
    app.click("Añadir 3 episodios")
    app.until("the home with them", lambda: app.js("app.library.readyCount") == 2 and app.sees(like="Para ver"))
    # The home has them while the last ones are still being joined.
    app.until("the question gone", lambda: not app.sees(**dialog))
    expect(app.sees(hidden=True, **dialog), "closed, and not with the page it was asked from")
    expect(app.js("app.library.total") >= 2, "both in the library")
    expect(not app.sees("Tu biblioteca está vacía") and app.sees("Animes", role="ListItem"), "its list with it")
    expect(app.js("window.modalLayers") == 0, "the window awake again")
    app.key("Ctrl+K")
    expect(app.sees(type="SearchPanel"), "with its shortcuts")


@flow("dialog-gone")
def dialog_gone(app):
    """A question that goes with its page, without closing, leaves the window as it was."""
    made = "Qt.createQmlObject('import AnimeHub; ModalDialog {}', window)"
    counted = app.js(f"(() => {{ const one = {made}; one.open(); one.destroy(); return window.modalLayers }})()")
    expect(counted == 1, f"open, not {counted}")
    app.settle()
    expect(app.js("window.modalLayers") == 0, "and gone")
    app.key("Ctrl+K")
    expect(app.sees(type="SearchPanel"), "with its shortcuts")


@flow("first-one", variant="one")
def first_one(app):
    """A home with one anime is not left empty under it."""
    app.until("what others follow", lambda: app.sees("Episodios recientes"))
    expect(app.sees(type="HomeDiscovery"), "in its own part")


@flow("order-kept", settings={"ui/library/order": "3", "ui/library/orderReversed": "true", "ui/library/view": "list"})
def order_kept(app):
    """The order it was left in, with its direction, after closing AnimeHub."""
    app.click("Animes", role="ListItem")
    left = app.js("[Number(app.library.order), app.library.reversed].join()")
    expect(left == "3,true", f"by what is seen, the least first, not {left}")
    app.click("Ordenar por Vistos")
    expect(app.js("String(app.settings.value('library/orderReversed'))") == "false", "that kept too")


@flow("order")
def order_by_columns(app):
    """Every heading of the list sorts by it, and the other way round when pressed again."""

    def head(name):
        return app.js("Accessible.description", label=f"Ordenar por {name}", role="ColumnHeader")

    def titles():
        return [app.js(f"itemAtIndex({row})?.text ?? ''", **WORKS) for row in range(6)]

    app.js("window.width = 1366")  # with all its columns
    app.click("Animes", role="ListItem")
    app.click("Lista")
    app.js("app.library.grouped = false")
    app.settle()
    expect(head("Título") == "Orden ascendente", f"by title from the start, not «{head('Título')}»")
    first = titles()
    # A smaller screen keeps the window narrower, and there «Emisión» has no column.
    airing = ["Emisión"] if app.js("window.width") >= 1366 else []
    for name in ["Vistos", "En disco", *airing]:
        app.click(f"Ordenar por {name}")
        one, way = titles(), head(name)
        app.click(f"Ordenar por {name}")
        other = titles()
        expect(one != other and way != head(name), f"by {name}, both ways: {one}, {other}")
        expect(head("Título") == "", "and no other column says it sorts")
    # With the keyboard, and from the posters too.
    app.js("forceActiveFocus(Qt.TabFocusReason)", label="Ordenar por Título", role="ColumnHeader")
    app.key("Return")
    expect(titles() == first, "the titles again with Return")
    app.key("Space")
    expect(titles() != first and head("Título") == "Orden descendente",
           f"from the last one with Space, not {titles()}, «{head('Título')}», with {app.focus()}")  # fmt: skip
    app.click("Portadas")
    expect(app.sees(like="Ordenar: Título ↓"), "the posters say the same order")
    app.click("Ordenar por", role="ComboBox")
    app.key("Return")
    expect(app.sees(like="Ordenar: Título ↑"), "chosen again, the other way")
    expect("Ordenar por" in app.focus()["labels"], f"the keyboard where it was, not in {app.focus()}")


@flow("fold")
def fold(app):
    """Unfolding a franchise opens room for its works; what follows is moved, not swapped."""
    app.click("Animes", role="ListItem")
    app.click("Lista")
    title = "Hoshikuzu Ferry"
    place = app.js("Array.from({ length: count }, (_, row) => itemAtIndex(row)?.text ?? '')"
                   f".indexOf('{title}')", **WORKS)  # fmt: skip
    app.js(f"positionViewAtIndex({place}, ListView.Center)", **WORKS)
    app.settle()
    after = app.js(f"itemAtIndex({place + 1}).text", **WORKS)
    where = (f"Array.from({{ length: count }}, (_, row) => itemAtIndex(row)).find(row => row?.text === '{after}')?.y"
             f" - itemAtIndex({place}).y")  # fmt: skip
    start = app.js(where, **WORKS)
    app.press_again(f"Expandir {title}", in_=WORKS)
    way = app.frames(where, 30, **WORKS)
    end = start + 60 * app.js(f"itemAtIndex({place}).works.length", **WORKS)
    seen = {y for y in way if start < y < end}
    expect(way == sorted(way) and way[-1] == end and len(seen) >= 8, f"the row that follows to go down, not {way}")
    # Another order is another list: nothing slides.
    app.js("app.library.sortBy(app.library.order)")
    ys = app.frames("Array.from({ length: 4 }, (_, row) => itemAtIndex(row)?.y ?? -1).join()", 6, **WORKS)
    expect(len(set(ys)) == 1, f"the rows in their place at once, not {ys}")


@flow("works")
def works(app):
    """All the works: two ways of seeing them, their order, several chosen at once and undo."""

    def first():
        return app.js("itemAtIndex(0).text", **WORKS)

    def order(name):
        app.click("Ordenar por")
        app.click(name, role="ListItem")

    app.click("Animes", role="ListItem")
    expect(first() == "Akatsuki Signal", "the titles in order")
    order("Última actividad")
    latest = first()
    expect(latest != "Akatsuki Signal", "the latest first")
    app.click("Lista")
    expect(first() == latest, "the same order in the list")
    expect(app.js("app.settings.value('library/view')") == "list", "the list kept")
    order("Título")
    app.click("Portadas")
    expect(first() == "Akatsuki Signal", "the titles again")

    # The model hears of a change a moment after it is made.
    starred = "app.library.selection(['fuyu-no-denwa', 'garasu-no-mori']).favorite"

    app.click(like="Fuyu no Denwa", in_=WORKS, right=True)
    app.choose("Seleccionar")
    app.click(like="Garasu no Mori", in_=WORKS)
    expect(app.sees("2 animes", in_=CHOSEN), "two chosen")
    app.click("Añadir a favoritos", in_=CHOSEN)
    app.wait(starred)
    app.click("Deshacer")
    app.wait(f"!{starred}")

    total = app.js("app.library.total")
    app.click("Más opciones", in_=CHOSEN)
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar")
    app.wait(f"app.library.total === {total - 2}")
    expect(not app.sees(in_=CHOSEN), "nothing chosen of what left")
    app.click("Deshacer")
    app.wait(f"app.library.total === {total}")

    # A row whole at the top, for the click not to move it into view.
    app.js("positionViewAtIndex(Math.floor(count / 2), 0)", **WORKS)
    app.settle()
    place = at(app, WORKS)
    title = app.js("itemAt(leftMargin + 10, contentY + 200).text", **WORKS)
    app.click(like=title, in_=WORKS)
    expect(app.sees(like=title, name="pageTitle"), f"the page of {title}")
    app.key("Alt+Left")
    back = at(app, WORKS)
    expect(back == place, f"the works where they were, at {place}, not {back}")


@flow("franchise")
def franchise(app):
    """A franchise: into one of its works and back, one out of it and in again."""
    title, works = "Hoshikuzu Ferry", rows_of("Animes de la franquicia")
    app.click(title, role="ListItem")
    expect(app.sees(title, name="pageTitle") and app.sees("Continuar ep. 5"), "what is next in it")
    app.click(like="El último muelle", in_=works)
    expect(app.sees(like="El último muelle", name="pageTitle"), "the page of the work")
    app.key("Alt+Left")
    expect(app.sees(title, name="pageTitle"), "the franchise again")
    at = app.js("[currentIndex, currentItem.activeFocus]", **works)
    expect(at[0] > 0 and at[1], f"the keyboard on the one that was opened, not {at}")
    app.click(like="El último muelle", in_=works, right=True)
    app.choose("Quitar de la franquicia")
    expect(app.js("count", **works) == 3, "three left in it")
    app.click("Más opciones")
    app.choose("Añadir anime…")
    app.js(f"currentIndex = indexOfValue('{slugify('Hoshikuzu Ferry: El último muelle')}')",
           id="FranchiseMenu.choices")  # fmt: skip
    app.click("Añadir", role="Button")
    expect(app.js("count", **works) == 4, "it back in its place")


@flow("franchise-news")
def franchise_news(app):
    """A franchise says how many new episodes it has, as an anime does: those of its works, in the list and
    on its poster; and nothing with none."""
    news = {"Hibari Station": 3, "Ō": 1, "Fuyu no Denwa": 0}
    for title, works, told in (("Con dos", ("Hibari Station", "Ō"), "4 episodios nuevos"),
                               ("Con uno", ("Ō", "Fuyu no Denwa"), "1 episodio nuevo"),
                               ("Con ninguno", ("Fuyu no Denwa", "Garasu no Mori"), "")):  # fmt: skip
        app.js(f"app.library.createFranchise('{title}', {json.dumps([slugify(work) for work in works])})")
        app.settle()
        app.js(f"positionViewAtIndex(model.indexOfGroup(libraryPage.selectedGroup), ListView.Center)", **LIST)
        row = {"like": title, "type": "ItemDelegate", "in": LIST}
        notice, name = app.js("[notice, told.join(', ')]", **row)
        problem = app.js("problem", **row)
        expect(problem or notice == told, f"«{told}» in the list, not «{notice}»")
        expect(name == ", ".join(filter(None, [title, "2 animes", notice])), f"the same for who hears it, not «{name}»")
        app.click("Animes", role="ListItem")
        said = app.js("caption", like=f"{title},", type="PosterCard")
        expect(problem or said == (told or "2 animes"), f"the same on its poster, not «{said}»")
    expect(sum(news.values()) == 4, "the sum")


@flow("franchise-downloads", settings={"downloads/queueRunning": "false"}, transfers=True)
def franchise_downloads(app):
    """The poster of a work in its franchise downloads all that its button says."""
    title, works = "Minatogawa Rowing", rows_of("Animes de la franquicia")
    app.click(title, role="ListItem")
    app.hover(like="Minatogawa Rowing 2,", in_=works)
    app.press(like="Descargar restantes (6)", in_=works)
    app.until("all six", lambda: states(app, "Minatogawa Rowing 2") == dict.fromkeys(range(7, 13), "queued"))
    expect(told(app) == "6 episodios de Minatogawa Rowing 2 en cola. La cola está en pausa", f"said, not {told(app)}")


@flow("list-actions")
def list_actions(app):
    """In the list, what each work offers is whole beside its title and its figures, at any width and
    with either word of the setting."""
    app.click("Animes", role="ListItem")
    app.click("Lista")
    for starts, said in (("true", "Descargar restantes"), ("false", "Añadir restantes a descargas")):
        app.js(f"app.settings.enqueueStartsQueue = {starts}")
        for width in range(820, 1921, 100):
            app.js(f"window.width = {width}; window.height = 768")
            app.settle()
            if app.js("window.width") < width:
                break  # Windows makes no window wider than its screen, 1024 at GitHub
            app.scroll(WORKS, 0.5)
            offered = [row["box"] for row in app.find(id="LibraryTable.doer")]
            expect(offered and app.sees(like=said), f"works to bring at {width}")
            titles, figures = app.find(id="LibraryTable.name"), app.find(type="Figure")
            expect(titles and (figures or width < 1200), f"titles and figures at {width}")
            over = [(piece["labels"], width, starts) for piece in titles + figures for x, y, _, height in offered
                    if y <= piece["box"][1] < y + height and piece["box"][0] + piece["box"][2] > x + 14]  # fmt: skip
            expect(not over, f"nothing under what a work offers, not {over}")


@flow("bar-opening")
def bar_opening(app):
    """A page that opens has its header: the bar that stands in for it is neither seen nor made."""
    bar = {"type": "PinnedBar", "hidden": True}
    view = rows_of("Episodios")
    made = "actionsItem !== null"

    # A header with no height yet, and an anime that moves and is back before a frame is drawn.
    app.long_franchise("A media tarde")
    app.scroll(rows_of("Biblioteca"), 0)
    app.click("A media tarde", role="ListItem")
    expect(not app.js(made, **bar), "a franchise opened without the bar's buttons")
    app.anime("Aoi Rensa")
    app.js("contentY = contentHeight / 2; contentY = originY", **view)
    app.settle()
    expect(not app.js(made, **bar), "nor those of an anime")

    # Down the page it comes at once, with no frame to call it, and what it is about to cover is
    # known from the first one.
    app.js("contentY = contentHeight / 2", **view)
    expect(app.js("raised", **bar), "the bar up in a window that draws nothing")
    seen = app.frames("[enabled, visible, reach]", 3, **bar)
    expect(seen[0][2] == 64 and seen[0][0] and seen[2][1], f"the bar at once, not {seen}")
    app.settle()
    app.js("contentY = originY", **view)
    seen = app.frames("visible ? opacity : 0", 20, **bar)
    expect(0 < seen[1] < 1 and seen[-1] == 0, f"it fades before its own header, not {seen}")

    # From down the page to another anime: its header, with nothing over it.
    app.scroll(view, 0.5)
    app.js(f"window.openAnime('{slugify(SERIES)}')")
    seen = app.frames("visible", 20, **bar)
    expect(not any(seen), f"no bar over the next one, not {seen}")


@flow("franchise-bar")
def franchise_bar(app):
    """What to do with a long franchise stays at hand down its page, for the pointer and the keyboard."""
    bar, works = {"type": "PinnedBar"}, rows_of("Animes de la franquicia")
    title = "A media tarde"
    app.long_franchise(title)
    app.scroll(rows_of("Biblioteca"), 0)
    app.click(title, role="ListItem")
    expect(app.sees(title, name="pageTitle"), "its page")
    expect(not app.sees(title, in_=bar), "at its top, only the header")
    action = next(
        text for row in app.find(like=" ep. ", type="Button") for text in row["labels"] if "," not in text
    )
    app.scroll(works, 0.5)
    expect(app.sees(title, in_=bar), "its name in the bar")
    expect(app.sees(action, in_=bar), f"and its main action, «{action}»")

    # The keyboard: in it, and what it goes through does not stay under it.
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=action, type="Button", in_=bar)
    expect(app.focus()["framed"], "the main action of the bar with the keyboard")
    app.key("Tab")
    expect("Más opciones" in app.focus()["labels"], "then what else there is")
    app.key("Tab")
    app.js("currentIndex = count - 1", **works)
    for _ in range(2):
        app.key("Up")
        top = app.focus()["box"][1]
        foot = app.find(**bar)[0]["box"]
        expect(top >= foot[1] + foot[3], f"the poster whole under the bar, not at {top}")

    # Its menu is the franchise's; and the header comes back with the keyboard where it was. Off the
    # poster first: the tooltip of its cut title, once it is up, lies over the bar.
    app.key("Shift+Tab")
    expect("Más opciones" in app.focus()["labels"], "back to the bar")
    app.click("Más opciones", in_=bar)
    expect(app.sees("Añadir anime…", role="MenuItem"), "the menu of the franchise")
    app.key("Esc")
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=action, type="Button", in_=bar)
    app.scroll(works, 0)
    expect(not app.sees(title, in_=bar), "it goes when the header is back")
    expect(action in app.focus()["labels"], f"the same action of the header with the keyboard, not {app.focus()}")


@flow("franchise-still", transfers=True, prepare=slow_downloads)
def franchise_still(app):
    """Down the page of a franchise, what happens to its works changes them where they are."""
    works = rows_of("Animes de la franquicia")
    title, film, seen = "A media tarde", "Kinmokusei", "Jikan Yohaku"
    app.long_franchise(title)
    app.js(f"app.library.downloadWorks(['{slugify(film)}'])")
    app.until("the film on its way", lambda: "downloading" in states(app, film).values())
    app.anime(seen)
    app.click(title, role="ListItem")
    app.scroll(works)
    app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = count - 1", **works)
    app.settle()
    last = app.focus()["labels"][0]
    app.hover(like=last, type="PosterCard", in_=works)

    def place():
        """Who is under the pointer, who has the keyboard and where in the window."""
        under = [card["labels"][0] for at, card in enumerate(app.find(type="PosterCard", in_=works))
                 if app.js("hovered", type="PosterCard", in_=works, nth=at)]  # fmt: skip
        return under, app.focus()["labels"][0], app.focus()["box"]

    def said(work):
        return app.js(f"Array.from(franchise.works).find(work => work.slug === '{slugify(work)}').line",
                      type="FranchisePage")  # fmt: skip

    before = place()
    expect(at(app, works) > 0 and before[:2] == ([last], last), f"the last one with both, not {before}")
    line = said(seen)
    app.js("app.libraryAnime.markAllWatched()")
    app.until("one of them watched", lambda: said(seen) != line)
    app.settle()
    expect(place() == before, f"all as it was, {before}, not {place()}")
    line = said(film)
    app.run.gate.set()
    app.until("the film on the disk", lambda: set(states(app, film).values()) == {"completed"})
    app.until("and its poster says so", lambda: said(film) != line)
    app.settle()
    app.until("the bar of the downloads gone", lambda: not app.js("app.downloads.barVisible"))
    app.settle()
    # The end of the page is that much lower.
    expect(place()[:2] == before[:2], f"the same one with both, {before}, not {place()}")
    expect(app.js("atYEnd", **works), "still at the end")

    # One goes out and comes back: the others glide, and the keyboard stays with its own.
    slug = app.js("franchise.works[franchise.works.length - 3].slug", type="FranchisePage")
    for included in ("false", "true"):
        app.js(f"app.library.setFranchiseMember(franchise.id, '{slug}', {included})", type="FranchisePage")
        way = app.frames("currentItem.x", 40, **works)
        expect(len(set(way)) > 4, f"seen on its way, not {way}")
        app.settle()
        expect(app.focus()["labels"][0] == last, f"the keyboard on {last}, not {app.focus()}")


@flow("home-narrow")
def home_narrow(app):
    """However wide the list is, the button beside «Para descargar» leaves its title whole."""
    said, bare = set(), set()
    app.js("window.width = 960")
    for width in range(240, 481, 20):
        app.js(f"list.SplitView.preferredWidth = {width}", type="LibraryList")
        app.settle()
        cut = app.js("truncated", label="Para descargar", type="Label", in_=HOME)
        expect(not cut, f"«Para descargar» whole beside a list {width} wide")
        said.update(app.find(like="Descargar 2", type="Button", in_=HOME)[0]["labels"])
        if app.js("text", id="LibraryHome.all") == "295":
            bare.add(width)
    expect("Descargar 295 episodios" in said and "Descargar 295" in said, f"as much as fits, not {said}")

    # The longer word of the setting, which is not the number alone any sooner.
    app.js("app.settings.enqueueStartsQueue = false")
    said.clear()
    for width in range(240, 481, 20):
        app.js(f"list.SplitView.preferredWidth = {width}", type="LibraryList")
        app.settle()
        cut = app.js("truncated", label="Para descargar", type="Label", in_=HOME)
        expect(not cut, f"«Para descargar» whole beside a list {width} wide")
        text = app.js("text", id="LibraryHome.all")
        said.add(text)
        expect(text != "295" or width in bare, f"what it does said beside a list {width} wide")
    expect("Añadir 295" in said, f"as much as fits, not {said}")


def heading(app):
    """What the posters or the list say of themselves: their name and their count."""
    return app.js("title + ' ' + count", type="PageHeading", in_={"type": "LibraryGrid"})


def chosen_filter(app):
    """What the selector over the list says: its name and its count."""
    field = app.find(like="Filtrar la biblioteca: ")[0]
    said = next(text for text in field["labels"] if text.startswith("Filtrar la biblioteca: "))
    name, amount = said.removeprefix("Filtrar la biblioteca: ").rsplit(", ", 1)
    return name, int(amount.replace(".", ""))


def choose_filter(app, *entries):
    for entry in entries:
        app.click(like="Filtrar la biblioteca")
        app.click(like=entry, role="MenuItem")


@flow("archive-whole")
def archive_whole(app):
    """The Archivo shows all it has, whatever the library is narrowed to, and gives that back."""
    here = {"type": "LibraryGrid"}
    names = ["Todos", "Viendo", "En emisión", "Sin empezar", "Vistos", "Favoritos", "Para ver",
             "Ver más tarde"]  # fmt: skip

    def whole(how):
        expect(heading(app) == "Archivo 4", f"«Archivo 4» on the page, {how}, not {heading(app)}")
        expect(chosen_filter(app) == ("Archivo", 4), f"it in the selector, {how}, not {chosen_filter(app)}")
        shown = app.js("count", **WORKS)
        expect(shown == 4, f"its four posters, {how}, not {shown}")
        expect(at(app, WORKS) == 0, f"from its beginning, {how}")
        expect(app.js("count", **rows_of("Biblioteca")) == 4, f"its four rows, {how}")

    for name in names:
        for on_disk in (False, True):
            choose_filter(app, name)
            if on_disk:
                choose_filter(app, "Solo en disco")
            was = chosen_filter(app)
            choose_filter(app, "Archivo")
            whole(f"from the selector with {was}")
            kept = app.js("[app.settings.value('library/filter', 0), app.settings.value('library/onDiskOnly', false)].join()")
            expect(kept == f"{names.index(name)},{str(on_disk).lower()}", f"{was} kept for the next start, not {kept}")
            app.js("app.library.archivedOnly = false")
            app.settle()
            expect(chosen_filter(app) == was, f"{was} back, not {chosen_filter(app)}")
            app.key("Ctrl+K")
            app.type("archivo")
            app.wait("!search.searching", name="searchPanel")
            app.key("Return")
            whole(f"from Ctrl+K with {was}")
            app.click("Inicio", role="ListItem")
            expect(chosen_filter(app) == was, f"{was} back in Inicio, not {chosen_filter(app)}")
            if on_disk:
                choose_filter(app, "Solo en disco")

    # Narrowed inside, it says why it shows nothing and how to see all of it.
    choose_filter(app, "Archivo", "Solo en disco")
    expect(chosen_filter(app) == ("Archivo · En disco", 0), f"it narrowed, not {chosen_filter(app)}")
    expect(app.sees("Ningún anime del Archivo en disco", in_=here), "why there is nothing")
    app.click("Mostrar todos", in_=here)
    whole("with all of it asked for")
    choose_filter(app, "Solo en disco")
    app.click("Mostrar todos", in_=rows_of("Biblioteca"))
    whole("the same from the list")
    app.click("Densetsu no Bentō", role="ListItem")
    app.key("Alt+Left")
    whole("back from one of its works")
    app.click("Buscar en la biblioteca", role="EditableText")
    app.type("zzz")
    expect(app.sees("Sin resultados para «zzz»", in_=here), "the search that hides them, on the page")
    expect(app.sees("Nada en el Archivo coincide con «zzz»"), "and in the list")
    app.click("Borrar la búsqueda", in_=here)
    whole("without the search")
    # The tab again: the home, as from any other place of the library.
    app.page("Biblioteca")
    expect(app.sees(**HOME) and not app.js("app.library.archivedOnly"), "Inicio with the tab again")
    app.key("Alt+Left")
    whole("back from Inicio")
    app.click("Animes", role="ListItem")
    expect(not app.js("app.library.archivedOnly") and heading(app).startswith(chosen_filter(app)[0]),
           "«Animes» to leave it, with the filter it had")  # fmt: skip


@flow("filter-stays")
def filter_stays(app):
    """A filter chosen on the posters narrows them; from another page it leads to the home."""
    here = {"type": "LibraryGrid"}
    app.click("Animes", role="ListItem")
    for name in ("Viendo", "Vistos", "Todos"):
        choose_filter(app, name)
        title = "Animes" if name == "Todos" else name
        said = f"{title} {chosen_filter(app)[1]}"
        expect(app.sees(**here) and heading(app) == said, f"«{said}» on the posters")
    # Through the Archivo and back, still on them.
    choose_filter(app, "Archivo", "Viendo")
    expect(app.sees(**here) and heading(app).startswith("Viendo "), "the posters after the Archivo")
    app.anime("Lemon Soda Detectives")
    choose_filter(app, "Todos")
    expect(app.sees(**HOME), "the home from an anime")


def rises(app, bar, said):
    """The bar of all the chosen ones comes up from under the page, and leaves the same way with what
    it said. It was there before."""
    where = "[parent.y, text].join('|')"
    foot, tall = (app.js(what, hidden=True, **bar) for what in ("parent.parent.height", "height"))
    for keys, coming in (("Ctrl+A", True), ("Esc", False)):
        app.send("key", text=keys, quick=True)
        way = app.frames(where, 24, hidden=True, **bar)
        ys = [float(step.split("|")[0]) for step in way]
        expect((ys[-1] <= foot - tall) == coming, f"where it goes: {ys}")
        if app.theme != "contrast":  # with less movement it is there, or not, at once
            expect(ys == sorted(ys, reverse=coming) and len(set(ys)) >= 8, f"the bar to move, not {ys}")
            expect((ys[0] <= foot - tall) != coming, f"all of it: {ys}")
        expect(all(step.endswith(said) for step in way), f"saying {said}, not {way}")


@flow("choose-all")
def choose_all(app):
    """Ctrl+A chooses what is on view, as posters and as a list, unless a text has the keyboard."""
    app.click("Animes", role="ListItem")
    total = app.js("app.library.total")
    for view in ("Portadas", "Lista"):
        app.click(view)
        app.key("Ctrl+A")
        expect(app.sees(like=f"{total} animes", in_=CHOSEN), f"all {total} chosen in {view}")
        app.key("Esc")
        expect(not app.sees(in_=CHOSEN), "Esc to let go of them")
    app.key("Ctrl+,", "Ctrl+A", "Esc")
    expect(not app.sees(in_=CHOSEN), "nothing under Ajustes")
    app.click("Buscar en la biblioteca", role="EditableText")
    app.type("yo")
    app.key("Ctrl+A")
    expect(not app.sees(in_=CHOSEN), "Ctrl+A for the text in the search")
    app.type("aki")
    expect(app.js("app.library.search") == "aki", "the text written over")
    app.click("Inicio", role="ListItem")
    app.key("Ctrl+A")
    expect(not app.sees(in_=CHOSEN), "nothing chosen out of the posters")
    # From the bar the keyboard goes to what is next to it.
    app.js("app.library.search = ''")
    app.click("Animes", role="ListItem")
    app.click(like="Fuyu no Denwa", in_=WORKS, held="Ctrl")
    app.send("away")
    app.settle()
    hands_on(app, CHOSEN, "Seleccionar todo", "Añadir a favoritos")
    expect(app.sees(like=f"{total} animes", in_=CHOSEN), "all of them")
    app.key("Esc")
    app.click("Inicio", role="ListItem")
    # The bar rises from the foot of the page, and leaves the same way with what it said.
    app.js("app.library.search = ''")
    app.click("Animes", role="ListItem")
    rises(app, CHOSEN, f"{total} animes")


@flow("chosen")
def chosen(app):
    """The bar of the chosen ones says them as the posters show them, and downloads what is left of
    them or, asked for, the watched ones too."""
    app.js("window.width = 1366")
    app.click("Animes", role="ListItem")
    app.click(like="Hoshikuzu Ferry", in_=WORKS, right=True)
    app.choose("Seleccionar")
    expect(app.sees("1 franquicia · 4 animes", in_=CHOSEN), "a franchise and its animes")
    app.click(like="Fuyu no Denwa", in_=WORKS)
    expect(app.sees("1 franquicia · 5 animes", in_=CHOSEN), "one more anime")
    facts = app.js("facts", type="SelectionActions")
    left, more = int(facts["missing"]), facts["wholeText"]
    whole = int(re.search(r"\((\d+)\)$", more)[1])
    expect(0 < left < whole, f"some left and some watched, not {left} and {whole}")
    expect(more == f"Descargar también los vistos ({whole})", f"the watched ones too, not {more}")
    app.click("Más opciones", in_=CHOSEN)
    app.choose(more)
    expect(app.sees(f"¿Descargar {whole} episodios?"), "it asked first")
    app.click("Cancelar")
    app.click(f"Descargar restantes ({left})", type="Button", in_=CHOSEN)
    expect(app.sees(like="Las descargas están desactivadas"), "asked for, where nothing downloads")
    expect(app.sees("1 franquicia · 5 animes", in_=CHOSEN), "still chosen")
    app.key("Esc")
    app.click(like="Garasu no Mori", in_=WORKS, right=True)
    app.choose("Seleccionar")
    expect(app.sees("1 anime", in_=CHOSEN), "one anime")
    app.click(like="Hoshikuzu Ferry", in_=WORKS, right=True)
    app.choose("Seleccionar")
    app.click(like="Hoshikuzu Ferry", in_=WORKS, right=True)
    app.choose("Quitar de la selección")
    expect(app.sees("1 anime", in_=CHOSEN), "and let go of by the same menu")
    expect(not app.sees(like="Descargar", in_=CHOSEN), "nothing to download in one all seen")


@flow("corner")
def corner(app):
    """The corner of a poster and of a row chooses it, and Esc lets go of it, with no other press."""
    app.click("Animes", role="ListItem")
    for view in ("Portadas", "Lista"):
        app.click(view)
        app.press("Seleccionar Fuyu no Denwa", in_=WORKS)
        expect(app.sees("1 anime", in_=CHOSEN), f"one chosen by its corner in {view}")
        app.key("Esc")
        expect(not app.sees(in_=CHOSEN), f"Esc to let go of it in {view}")
        app.press(like="Fuyu no Denwa", role="Button" if view == "Portadas" else "ListItem", in_=WORKS,
                  held="Ctrl")  # fmt: skip
        expect(app.sees("1 anime", in_=CHOSEN), f"one chosen with Ctrl in {view}")
        app.key("Space")
        expect(not app.sees(in_=CHOSEN), f"the space bar to let go of the same one in {view}")

    # In Portadas a franchise is always chosen as one atomic unit, with its corner alone and zero
    # spine badges; volumes stay closed while selecting, and partial selection from Lista promotes cleanly.
    app.click("Portadas")
    title = "Hoshikuzu Ferry"
    card = {"like": f"{title},", "type": "PosterCard"}

    def badges():
        return app.js("Array.from(fan.above.children)"
                      ".filter(mark => mark.visible && mark.begins !== undefined && mark.seen !== undefined).length",
                      **card)  # fmt: skip

    app.hover(title, in_=WORKS)  # into view, in a low window
    app.send("away")
    app.settle()
    app.press(f"Seleccionar {title}", in_=WORKS)
    app.send("away")
    app.settle()
    expect(app.sees("1 franquicia · 4 animes", in_=CHOSEN), "whole franchise chosen by its corner")
    expect(app.js("selected && !partly && !fan.open", **card) and badges() == 0,
           f"only its folded corner, not {badges()} badges")  # fmt: skip
    # Hovering and clicking on the spines side while selecting keeps spines closed and toggles the whole franchise.
    x, y, width, _ = app.find(**card, in_=WORKS)[0]["box"]
    app.step(at=[x + width * 0.92, y + width * 0.8], ms=300)
    app.settle()
    expect(app.js("!fan.open && fan.unfold === 0", **card) and badges() == 0,
           "volumes stay closed with zero badges while selecting")  # fmt: skip
    app.step(button="down")
    app.step(button="up")
    app.settle()
    expect(not app.sees(in_=CHOSEN), "clicking anywhere on the franchise while selecting toggles it off whole")
    # Partial selection created in Lista shows partly on the corner in Portadas and clicking promotes to whole.
    app.click("Lista")
    place = app.js("Array.from({ length: count }, (_, row) => itemAtIndex(row)?.text ?? '')"
                   f".indexOf('{title}')", **WORKS)  # fmt: skip
    app.js(f"positionViewAtIndex({place}, ListView.Center)", **WORKS)
    app.settle()
    app.press_again(f"Expandir {title}", in_=WORKS)
    app.settle()
    app.press("Seleccionar Segunda travesía", in_=WORKS)
    expect(app.sees("1 anime", in_=CHOSEN), "one work chosen in Lista")
    app.click("Portadas")
    expect(app.js("partly && !selected && !fan.open", **card) and badges() == 0,
           "partly shown on its single corner in Portadas")  # fmt: skip
    app.click(like=title, in_=WORKS)
    expect(app.sees("1 franquicia · 4 animes", in_=CHOSEN) and app.js("selected && !partly", **card),
           "clicking a partly chosen franchise in Portadas selects it whole")  # fmt: skip
    app.key("Esc")


@flow("franchise-posters")
def franchise_posters(app):
    """A franchise shows its works as Tomos under the pointer or the keyboard: each opens on click when
    not selecting, while selecting treats the franchise as one atomic unit; Apariencia keeps only Tema."""
    app.long_franchise("A media tarde")
    title = "A media tarde"
    card = {"like": title, "type": "PosterCard"}

    # Apariencia keeps only Tema (3 SampleChoice tiles, no franchise poster mode selector).
    app.key("Ctrl+,")
    app.js("openAt('appearance')", name="settingsDialog")
    app.settle()
    expect(app.sees("Oscuro", type="SampleChoice") and app.sees("Claro", type="SampleChoice"),
           "Tema options shown in Apariencia")  # fmt: skip
    expect(len(app.find(type="SampleChoice")) == 3 and not app.sees("Portadas de las franquicias"),
           "only Tema selector remains in Apariencia")  # fmt: skip
    app.key("Esc")

    app.click("Animes", role="ListItem")
    works = app.js("inside.map(work => work.slug)", label=title, type="PosterCard")

    app.hover(title, in_=WORKS)
    app.wait("open", type="FranchiseStack", nth=0)
    x, y, width, _ = app.find(**card, in_=WORKS)[0]["box"]
    app.step(at=[x + width * 0.5, y + width], ms=300)
    expect(app.js("fan.pointed", **card) == -1, "the poster is all its own")
    seen = app.js("fan.shown", **card)
    expect(seen == 6, f"six Tomos spines shown, not {seen}")
    for number in range(1, seen + 1):
        rest_on(app, title)
        app.step(at=work_place(app, title, number), ms=300)
        ahead = app.js("fan.pointed", **card)
        expect(ahead == number - 1, f"the work pointed at, {number}, not {ahead + 1}")
    order = [seen - 1]
    last, _ = work_place(app, title, seen)
    for left in range(0, int(width / 2), 5):
        app.step(at=[last - left, y + width])
        now = app.js("fan.pointed", **card)
        order += [now] if now != order[-1] else []
    back = list(range(seen - 1, -1, -1))
    expect(order in (back, [*back, -1]), f"one after another back to the poster, not {order}")

    # Ctrl+click on an open spine selects the whole franchise atomically (never a single spine).
    rest_on(app, title)
    app.step(at=work_place(app, title, 2), ms=300)
    app.step(button="down", held="Ctrl")
    app.step(button="up", held="Ctrl")
    app.settle()
    expect(app.sees("1 franquicia · 24 animes", in_=CHOSEN), "whole franchise chosen with Ctrl on a spine")
    expect(app.js("selected && !partly && !fan.open", **card), "whole selected and spines closed")
    # While selecting, hovering and clicking anywhere on the franchise toggles the whole franchise cleanly.
    app.step(at=[x + width * 0.9, y + width], ms=300)
    app.settle()
    expect(app.js("!fan.open && fan.unfold === 0", **card), "spines do not open while selecting")
    app.step(button="down")
    app.step(button="up")
    app.settle()
    expect(not app.sees(in_=CHOSEN), "clicking while selecting clears the whole franchise")

    # Right-clicking a Tomos spine opens its WorkMenu without «Seleccionar» (whole-franchise selection only).
    app.send("away")
    app.settle()
    rest_on(app, title)
    app.step(at=work_place(app, title, 2), ms=300)
    app.step(button="right-down")
    app.step(button="right-up")
    app.settle()
    expect(app.sees("Ver ficha", role="MenuItem") and app.sees("Quitar de la franquicia", role="MenuItem"),
           "right-clicking a Tomos spine opens that work's menu")  # fmt: skip
    expect(not app.sees("Seleccionar", role="MenuItem") and not app.sees("Quitar de la selección", role="MenuItem"),
           "spine WorkMenu in Portadas omits selection")  # fmt: skip
    app.key("Esc")
    expect(not app.sees("Ver ficha", role="MenuItem"), "Esc closes spine WorkMenu")

    # Standalone cards in Portadas and individual franchise rows in Lista still offer «Seleccionar».
    standalone = app.js(
        "Array.from({ length: count }, (_, i) => itemAtIndex(i)).find(c => c && !c.isGroup).text",
        **WORKS,
    )
    app.click(like=standalone, in_=WORKS, right=True)
    expect(app.sees("Ver ficha", role="MenuItem") and app.sees("Seleccionar", role="MenuItem"),
           f"standalone card ({standalone}) WorkMenu in Portadas keeps selection")  # fmt: skip
    app.key("Esc")
    app.click("Lista")
    app.press_again(f"Expandir {title}", in_=WORKS)
    app.settle()
    child = app.js("itemAtIndex(1).text", **WORKS)
    app.click(like=child, in_=WORKS, right=True)
    expect(app.sees("Ver ficha", role="MenuItem") and app.sees("Seleccionar", role="MenuItem"),
           "expanded franchise row WorkMenu in Lista keeps selection")  # fmt: skip
    app.key("Esc")
    app.click("Portadas")
    app.js("toStart()", **WORKS)
    app.settle()

    # Direct click on a spine opens that anime; clicking the poster opens the franchise page.
    app.send("away")
    app.settle()
    rest_on(app, title)
    app.step(at=work_place(app, title, 2), ms=300)
    app.step(button="down")
    app.step(button="up")
    app.settle()
    expect(app.js("libraryPage.selected") == works[1], "the third work by the pointer")
    app.key("Alt+Left")
    app.click(like=title, in_=WORKS)
    expect(app.sees(title, name="pageTitle"), "the franchise by its own poster")
    app.key("Alt+Left")

    app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = 0", **WORKS)
    app.key("Right", "Left", "Ctrl+Right", "Ctrl+Right")
    expect(", 3 de 24" in app.focus()["labels"][0], f"the third by the keyboard, not {app.focus()}")
    app.key("Esc")
    expect(app.focus()["labels"][0].startswith(title), "Esc back to the franchise")

    # Opening a spine's WorkMenu with keyboard Menu survives past 200 ms, omits «Seleccionar»,
    # and restores focus cleanly to the franchise card on Esc.
    app.key("Ctrl+Right")
    expect(", 2 de 24" in app.focus()["labels"][0], f"second work focused before Menu, not {app.focus()}")
    app.key("Menu")
    app.step(ms=250)
    app.settle()
    expect(app.sees("Ver ficha", role="MenuItem") and app.sees("Quitar de la franquicia", role="MenuItem"),
           "keyboard spine WorkMenu stays open past 200 ms")  # fmt: skip
    expect(not app.sees("Seleccionar", role="MenuItem") and not app.sees("Quitar de la selección", role="MenuItem"),
           "keyboard spine WorkMenu omits selection")  # fmt: skip
    app.key("Esc")
    expect(not app.sees("Ver ficha", role="MenuItem"), "Esc closes keyboard spine WorkMenu")
    expect(app.focus()["labels"][0].startswith(title),
           f"Esc restores keyboard focus to franchise card, not {app.focus()}")  # fmt: skip
    app.key("Menu")
    expect(app.sees("Ver franquicia", role="MenuItem") and app.sees("Seleccionar", role="MenuItem"),
           "franchise card Menu still offers whole-franchise selection")  # fmt: skip
    app.key("Esc")

    app.key("Ctrl+Right", "Return")
    expect(app.js("libraryPage.selected") == works[0], "the second work with Intro")
    app.key("Alt+Left")

    # With something chosen Intro chooses, as on the card, where the keyboard was inside too.
    app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = 0", **WORKS)
    app.key("Right", "Left", "Ctrl+Right", "Space")
    expect(app.sees("1 franquicia · 24 animes", in_=CHOSEN), "the franchise by the space bar")
    app.key("Return")
    expect(not app.sees(in_=CHOSEN), "let go of with Intro")
    expect(app.sees(like=title, in_=WORKS), "nothing opened by it")


def rest_on(app, title):
    """The pointer on the poster of a franchise, until it opens."""
    x, y, width, _ = app.find(like=title, type="PosterCard", in_=WORKS)[0]["box"]
    app.step(at=[x + 40, y + width])
    app.wait("fan.open", like=title, type="PosterCard")


def work_place(app, title, number):
    """Where in the window so many a work behind the poster of a franchise is seen, or will be once open."""
    x, y, width, _ = app.find(like=title, type="PosterCard", in_=WORKS)[0]["box"]
    before = number - 1
    begins, seen = app.js(f"fan.unfold > 0 ? [fan.beginsAt({before}), {number} < fan.shown ? fan.beginsAt({number}) - fan.beginsAt({before}) : fan.strip]"
                          f" : [fan.edge + fan.strip * {before}, fan.strip]", like=title, type="PosterCard")
    return [x + begins + seen * 0.3, y + width]


@flow("franchise-drawn")
def franchise_drawn(app):
    """A hand that trembles between two Tomos borders changes nothing, and volumes always stay inside
    their card and gap across window sizes without overlapping neighbours."""
    app.click("Animes", role="ListItem")

    def resize(width):
        app.js(f"window.width = {width}")
        if not WINDOWS:  # which makes none wider than its screen
            app.wait(f"window.width === {width}")
        app.settle()
        return app.js("columns", **WORKS)

    fewer, columns = resize(820), resize(1366)
    expect(fewer < columns, f"more of them in a wider window, not {fewer} and {columns}")
    first = 0
    for number in range(1, columns + 1):
        end = first + (5 if number in (fewer, columns) else 2)
        app.js(f"app.library.createFranchise('A {number}', app.library.allWorks().slice({first}, {end}))")
        first = end
    app.settle()

    def card(number):
        return {"like": f"A {number}", "type": "PosterCard"}

    def come(number):
        app.send("away")
        app.settle()
        rest_on(app, f"A {number}")

    def trembles(number, place):
        said = []
        for frame in range(24):
            app.step(at=[place[0] + (2 if frame % 2 else -2), place[1]], ms=16)
            said.append(app.js("[fan.pointed, fan.inside]", **card(number)))
        return sum(one != other for one, other in itertools.pairwise(said))

    for number, shift in ((fewer, 0), (columns, 1.5)):
        for border in (0, 1, 2):
            come(number)
            app.step(at=work_place(app, f"A {number}", border + 1), ms=100)
            app.wait("fan.unfold === 1", **card(number))
            app.settle()
            x, y, width, _ = app.find(**card(number), in_=WORKS)[0]["box"]
            begins = x + app.js(f"{border} ? fan.beginsAt({border}) : fan.frontWidth", **card(number))
            app.step(at=[begins + 3, y + width * 0.9], ms=300)
            changes = trembles(number, [begins + shift, y + (25 if border == 0 else width * 0.9)])
            expect(changes <= 2, f"{changes} changes in a hand that trembles at {border}, {number}")

    def fits(number, width):
        x, _, card_w, _ = app.find(**card(number), in_=WORKS)[0]["box"]
        start, end = app.js("[fan.beginsAt(0), fan.end]", **card(number))
        expect(x + start >= x and x + end <= width and end < card_w + 20,
               f"Tomos stays inside card + gap and window, not {x + start}..{x + end} in {width}")  # fmt: skip

    for keyboard in (False, True):
        for number, width in ((fewer, 820), (columns, 1150)):
            come(number)
            if keyboard:
                app.send("away")
                app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = 0", **WORKS)
                app.key(*["Right"] * (number - 1), "Ctrl+Right")
            else:
                app.step(at=work_place(app, f"A {number}", 2), ms=100)
            app.wait("fan.unfold === 1", **card(number))
            for size in (width, 1366):
                resize(size)
                fits(number, size)
            app.key("Esc")


@flow("franchise-name")
def franchise_name(app):
    """The name that does not fit is said whole: that of the work the hand is on, not of one it came by."""
    title = "A media tarde"
    app.click("Animes", role="ListItem")
    works = app.js("app.library.allWorks()")
    long = next(at for at, work in enumerate(works) if len(work) > 60)
    app.js(f"app.library.createFranchise('{title}', {json.dumps(works[long - 2:long + 4])})")
    app.settle()
    card = {"like": title, "type": "PosterCard"}
    rest_on(app, title)
    names = app.js("fan.works.map(work => work.title)", **card)
    last = next(at for at, name in enumerate(names) if len(name) > 60)
    for number in range(1, last + 2):
        app.step(at=work_place(app, title, number), ms=16)
        app.js("ToolTip.toolTip.text", **card)
    app.wait("ToolTip.toolTip.visible", **card)
    said, name = app.js("[ToolTip.toolTip.text, ToolTip.text]", **card)
    expect(said == name and len(name) > 60, f"the name of the one under the hand, {name}, not {said}")


@flow("franchise-hand")
def franchise_hand(app):
    """A hand that goes to the corner of a franchise finds it where it was, one that goes to the next
    poster gets that one, and one that crosses the row opens none."""
    title = "A media tarde"
    app.long_franchise(title)
    app.click("Animes", role="ListItem")
    opened = {"like": title, "type": "PosterCard"}
    app.settle()
    x, y, width, _ = app.find(**opened, in_=WORKS)[0]["box"]
    left, top, side, _ = app.find(f"Seleccionar {title}", in_=WORKS)[0]["box"]
    corner = [left + side / 2, top + side / 2]
    for speed in (300, 2500):
        app.step(at=[x + 30, y + width * 1.6])
        app.glide([x + 30, y + width * 1.6], [x + 40, y + width], corner, speed=speed)
        app.step(button="down")
        app.step(button="up")
        app.settle()
        expect(app.sees("1 franquicia · 24 animes", in_=CHOSEN), f"chosen at {speed} px/s")
        app.key("Esc")

    middle = y + width * 0.8
    app.step(at=[x + 40, middle], ms=300)
    app.wait("fan.open", **opened)
    beside = x + width + 20  # the gap between two posters
    app.glide([x + 40, middle], [beside + 10, middle], speed=900)
    expect(app.js("fan.pointed", **opened) == -1, "no work under the next poster")
    beyond = next(one for one in app.find(type="PosterCard", in_=WORKS) if one["box"][:2] == [beside, y])
    expect(app.js("hovered", label=beyond["labels"][0], type="PosterCard"), "the next one has it")
    app.send("away")
    app.wait("!fan.open", **opened)
    app.settle()
    for time in ("first", "second"):
        app.glide([x - 60, middle], [x + width - 10, middle], speed=2500)
        expect(not app.js("fan.open", **opened), f"nothing opened in passing, the {time} time")
        app.send("away")
        app.settle()
    for speed in (300, 900):
        app.glide([x - 60, middle], [x + width - 10, middle], speed=speed)
        expect(not app.js("fan.open", **opened), f"nothing opened in passing at {speed} px/s")
        app.send("away")
        app.settle()

    # The last to move opens, the pointer or the keyboard.
    app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = 0", **WORKS)
    app.key("Right", "Left")
    app.wait("fan.open", **opened)
    app.step(at=[beside + 40, middle], ms=300)
    app.wait("!fan.open", **opened)
    expect(not app.js("fan.open", **opened), "closed by a pointer elsewhere")
    app.send("away")


@flow("franchise-edge")
def franchise_edge(app):
    """In the last column, Tomos volumes stay inside their card and gap without covering the previous
    poster's badge, and both the corner and the neighbour poster stay directly reachable."""
    app.click("Animes", role="ListItem")
    columns = app.js("columns", **WORKS)
    title, neighbour = f"A {columns}", f"A {columns - 1}"
    fresh = app.js("Array.from({ length: count }, (_, at) => itemAtIndex(at)).find(card => card?.fresh).works[0]", **WORKS)
    works = [work for work in app.js("app.library.allWorks()") if work != fresh]
    works.insert((columns - 2) * 2, fresh)
    for number in range(1, columns + 1):
        first = (number - 1) * 2
        end = first + (5 if number == columns else 2)
        app.js(f"app.library.createFranchise('A {number}', {json.dumps(works[first:end])})")
    app.settle()
    expect(app.js("fresh", like=neighbour, type="PosterCard"), "a new episode in the poster before it")
    card = {"like": title, "type": "PosterCard"}
    x, y, width, _ = app.find(**card, in_=WORKS)[0]["box"]
    before = app.find(like=neighbour, type="PosterCard", in_=WORKS)[0]["box"]
    expect(before[1] == y and x + width + before[2] > app.js("window.width"), "the last of its row")
    middle = y + width * 0.9

    # Opening and unfolding Tomos in the last column never touches the previous poster or its badge.
    badge = {"type": "NewBadge", "in": {"like": neighbour, "type": "PosterCard"}}
    rest_on(app, title)
    for number in (1, 2, 3):
        app.step(at=work_place(app, title, number), ms=100)
        app.wait("fan.unfold === 1", **card)
        expect(app.js("fan.pointed", **card) == number - 1, f"volume {number} pointed at in last column")
        expect(app.js("opacity", **badge) == 1, f"neighbour badge stays untouched on volume {number}")
    expect(x + app.js("fan.end", **card) < app.js("window.width"), "all volumes stay inside the window")

    # Its corner is reachable from the unfolded shelf, and moving left reaches the neighbour cleanly.
    left, top, side, _ = app.find(f"Seleccionar {title}", in_=WORKS)[0]["box"]
    app.glide(work_place(app, title, 3), [left + side / 2, top + side / 2], speed=600)
    app.step(button="down")
    app.step(button="up")
    app.settle()
    expect(app.sees("1 franquicia · 5 animes", in_=CHOSEN), "chosen whole by its corner")
    app.key("Esc")
    rest_on(app, title)
    app.glide(work_place(app, title, 1), [before[0] + 40, middle], speed=900)
    app.settle()
    expect(app.js("hovered", like=neighbour, type="PosterCard"), "neighbour receives the pointer")
    app.send("away")

    # Keyboard Ctrl+Right unfolds cleanly in the last column too.
    app.js("forceActiveFocus(Qt.TabFocusReason); currentIndex = 0", **WORKS)
    app.key(*["Right"] * (columns - 1), "Ctrl+Right")
    app.wait("fan.unfold === 1", **card)
    expect(app.js("fan.pointed", **card) == 0, "first volume focused with keyboard in last column")


@flow("way-back")
def way_back(app):
    """A franchise says where it was opened from and leads back there, to the same place; what is
    empty by then is passed over."""
    title = "Hoshikuzu Ferry"
    works = rows_of("Animes de la franquicia")

    def link(name):
        expect(app.sees(f"Volver a {name}", role="Button"), f"«‹ {name}» on {title}")

    def from_animes():
        app.click("Animes", role="ListItem")
        app.scroll(WORKS, 0.3)
        app.click(like=title, role="Button", in_=WORKS)
        expect(app.sees(title, name="pageTitle"), "its page")

    app.click("Animes", role="ListItem")
    app.scroll(WORKS, 0.3)
    app.hover(like=title, role="Button", in_=WORKS)  # whole on view, as a press brings it
    left = at(app, WORKS)
    expect(left > 0, "the posters scrolled")
    from_animes()
    link("Animes")
    app.click("Volver a Animes", role="Button")
    expect(app.sees(**WORKS) and at(app, WORKS) == left, "the posters where they were")
    # From an anime too, and its page says the franchise.
    app.click(like=title, role="Button", in_=WORKS)
    app.scroll(works)
    down = at(app, works)
    app.click(like="Tercera travesía", in_=works)
    link(title)
    app.click(f"Volver a {title}", role="Button")
    expect(at(app, works) == down, f"the franchise where it was, at {down}, not {at(app, works)}")
    link("Animes")
    app.click("Inicio", role="ListItem")
    app.click(title, role="ListItem")
    link("Inicio")
    app.page("Catálogo")
    app.page("Biblioteca")
    link("Catálogo")

    # Gone to the Archivo, it is not a place to go back to.
    from_animes()
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar")
    app.wait("!libraryPage.selectedGroup")
    app.key("Alt+Left")
    expect(not app.sees(like="no tiene animes todavía"), "no empty franchise")
    expect(app.sees(**WORKS), "the posters before it")
    app.key("Alt+Right")
    expect(app.js("!libraryPage.selectedGroup && !libraryPage.showGrid"), "and forward past it")
    app.key("Alt+Left")
    app.click("Deshacer")
    app.wait("app.library.total > 50")
    app.key("Alt+Right")
    expect(app.sees(title, name="pageTitle"), "it there again once it is back")


@flow("library-menus")
def library_menus(app):
    """The menu of a work whose downloads failed, its franchise from any page, and the one menu of a
    franchise wherever it is."""

    def entries():
        found = app.find(role="MenuItem")
        return [row["labels"][0] for row in sorted(found, key=lambda row: row["box"][1])]

    def library():
        with sqlite3.connect(f"{(app.profile / 'library.sqlite3').as_uri()}?mode=ro", uri=True) as db:
            tables = [row[0] for row in db.execute("SELECT name FROM sqlite_master WHERE type = 'table'")]
            found = {name: sorted(map(repr, db.execute(f'SELECT * FROM "{name}"'))) for name in tables}
        db.close()
        return found

    def row(title):
        """The menu of a row of the list, brought on view."""
        app.js(f"window.openAnime('{slugify(title)}')")
        app.settle()
        app.click(like=title, role="ListItem", right=True)

    row("Wasuremono Center")
    expect("Reintentar" in entries(), f"«Reintentar» for what failed, not {entries()}")
    app.key("Esc")
    row("Lemon Soda Detectives")
    expect("Reintentar" not in entries(), "nothing to try again without a failure")
    app.key("Esc")

    # Out of its franchise from the schedule, and undone to the last row.
    before = library()
    app.page("Horario")
    airing = {"name": "schedulePage"}
    app.click(like="Hoshikuzu Ferry: Tercera travesía, episodio", role="Button", in_=airing, right=True)
    app.choose("Quitar de la franquicia")
    expect(app.sees("Quitado de la franquicia"), "it said")
    changed = [name for name, rows in library().items() if rows != before[name]]
    expect(changed == ["franchise_member"], f"only that written, not {changed}")
    app.click("Deshacer")
    app.until("everything as it was", lambda: library() == before)
    # And into a new one.
    app.click(like="Kuroshio Delivery, episodio", role="Button", in_=airing, right=True)
    app.choose("Crear franquicia…")
    app.type("Los repartos")
    app.key("Return")
    expect(app.sees("Los repartos", name="pageTitle"), "its page")
    app.key("Alt+Left")
    expect(app.js("tabs.currentIndex") == 2, "and the schedule before it")
    app.page("Biblioteca")

    common = ["Añadir a favoritos", "Añadir a Ver más tarde", "Añadir anime…", "Copiar título",
              "Quitar de la biblioteca…"]  # fmt: skip
    title = "Amefuri Techō"
    app.scroll(rows_of("Biblioteca"), 0)
    app.click(title, role="ListItem", right=True)
    goes_on = entries()[0]
    expect(entries() == [goes_on, "Ver franquicia", *common], f"in the list, not {entries()}")
    expect(goes_on in ("Continuar", "Ver") or " ep. " in goes_on, f"first what it goes on with, not {goes_on}")
    app.choose("Añadir anime…")
    app.js("currentIndex = indexOfValue('kinmokusei')", id="FranchiseMenu.choices")
    app.click("Añadir", role="Button")
    app.click("Animes", role="ListItem")
    app.click(like=title, role="Button", in_=WORKS, right=True)
    expect(entries() == [goes_on, "Ver franquicia", *common[:3], "Seleccionar", *common[3:]],
           f"on the posters, not {entries()}")  # fmt: skip
    app.choose("Ver franquicia")
    expect(app.js("count", **rows_of("Animes de la franquicia")) == 4, "the one just added in it")
    app.click("Más opciones")
    expect(entries() == common, f"on its page, not {entries()}")
    app.key("Esc")
    # From the list, taken out while something else is on view: that stays.
    app.anime("Aoi Rensa")
    app.click(title, role="ListItem", right=True)
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar")
    expect(app.sees("Aoi Rensa", name="pageTitle"), "the page on view still there")
    expect(not app.sees(title, role="ListItem"), "the franchise out of the list")
    app.click("Deshacer")
    app.until("it back", lambda: app.sees(title, role="ListItem"))


@flow("archive-everything")
def archive_everything(app):
    """The whole library to the Archivo and back: every row of the home goes and comes, with nothing
    said in the log."""
    app.click("Inicio", role="ListItem")
    for _ in range(2):
        app.js("app.library.archive(app.library.allWorks(), true)")
        app.until("nothing left", lambda: app.js("app.library.total") == 0)
        expect(app.sees("Tu biblioteca está vacía"), "where to begin")
        app.click("Deshacer")
        app.until("all of it back", lambda: app.js("app.library.total") > 50)
        expect(app.sees(like="Para ver"), "the home as it was")


def film_among_the_latest(run, profile):
    """A film the library does not have, first among the episodes added last."""
    get = run.answers.get

    def answer(path, query):
        found = get(path, query)
        if path == "home":
            film = run.answers.library.by_slug["kippu-wa-ichimai"]
            found["data"]["recentEpisodes"].insert(
                0, {"anime": run.answers.summary(film), "episode": run.answers.episode(film, 1)}
            )
        return found

    run.answers.get = answer


@flow("film-menu", variant="empty", prepare=film_among_the_latest)
def film_menu(app):
    """A film out of the library is downloaded whole: its menu does not number it."""
    app.until("the episodes added last", lambda: app.sees("Episodios recientes"))
    app.scroll(HOME)
    app.click("Kippu wa Ichimai", role="Button", right=True)
    entries = [text for row in app.find(role="MenuItem") for text in row["labels"][:1]]
    expect("Descargar" in entries and "Descargar ep. 1" not in entries, f"«Descargar», not {entries}")


@flow("work-menu")
def work_menu(app):
    """A right click on a work: the same menu in the catalogue and in the schedule."""
    schedule = {"name": "schedulePage"}

    def entries():
        found = app.find(role="MenuItem")
        return [row["labels"][0] for row in sorted(found, key=lambda row: row["box"][1])]

    def ask():
        app.click(like="Asagao no Rakugo, episodio", role="Button", in_=schedule, right=True)

    new = ["Ver ficha", "Descargar ep. 10", "Añadir a la biblioteca", "Añadir a Ver más tarde", "Copiar título",
           "Copiar enlace"]  # fmt: skip
    app.page("Catálogo")
    app.click("Asagao no Rakugo", role="Button", nth=0, right=True)
    expect(entries() == new, f"what can be done with a new work, not {entries()}")
    app.key("Esc")
    app.page("Horario")
    ask()
    expect(entries() == new, f"the same menu in the schedule, not {entries()}")
    app.choose("Añadir a la biblioteca")
    app.until("it says so", lambda: app.sees("Añadido a la biblioteca"))
    ask()
    app.choose("Quitar de la biblioteca…")
    app.click("Archivar")
    ask()
    expect("Restaurar a la biblioteca" in entries(), "the way back from the archive")
    app.choose("Ver ficha")
    expect(app.sees("Asagao no Rakugo", name="pageTitle"), "the page of the work")


# ---- Settings, news and leaving


@flow("preferences")
def preferences(app):
    def setting(name):
        return app.js(f"app.settings.{name}")

    app.key("Ctrl+,")
    app.click("Reproducción")
    app.until("the default player is offered",
              lambda: app.sees("VLC es tu reproductor predeterminado"))  # fmt: skip
    app.click("Usar VLC")
    app.until("it is the one in use", lambda: setting("player") == "vlc")
    expect(not app.sees("VLC es tu reproductor predeterminado"), "the offer gone once answered")
    expect(app.focus()["labels"][0] == "Reproductor", "the keyboard on the setting")

    anime4k = "Mejora de imagen (Anime4K)"
    expect(not app.sees(anime4k), "Anime4K in AnimeHub's mpv alone")
    app.js("app.settings.player = 'mpv'")
    app.settle()
    expect(app.sees("Usa más la tarjeta gráfica"
                    + (" y el vídeo tarda más en abrirse" if WINDOWS else "")), "what Anime4K costs")
    expect(setting("anime4k") == "off", "Anime4K off until it is chosen")
    app.click(anime4k, type="SettingChoice")
    app.settle()
    app.click("Calidad", type="ItemDelegate")
    app.until("the one chosen", lambda: setting("anime4k") == "quality")
    app.key("Up")
    app.until("the keyboard changes it too", lambda: setting("anime4k") == "fast")
    app.js("app.settings.userMpvConfig = true")
    app.settle()
    expect(app.sees(anime4k) == WINDOWS, "nothing of it with one's own mpv settings (Linux)")
    app.js("app.settings.userMpvConfig = false")
    app.js("app.settings.player = 'vlc'")
    app.settle()

    app.click("Descargas", type="ItemDelegate")
    expect(app.sees("Necesitan JDownloader"), "why two servers cannot be used, in sight")
    app.click("Pixeldrain", type="CheckBox")
    app.until("one server less", lambda: "PIXELDRAIN" in app.js("app.settings.providerSwitches"
              ".filter(entry => !entry.checked).map(entry => entry.key).join()"))  # fmt: skip
    app.key("Space")
    app.until("back with the keyboard, still on its box", lambda: "PIXELDRAIN" not in app.js(
        "app.settings.providerSwitches.filter(entry => !entry.checked).map(entry => entry.key).join()"))
    height = app.js("height", id="DownloadsSettingsPage.adding")
    app.click("Al añadir descargas", type="SettingChoice")
    app.click("Dejar para más tarde", type="ItemDelegate")
    app.until("for later", lambda: not app.js("app.settings.enqueueStartsQueue"))
    app.settle()
    expect(app.js("height", id="DownloadsSettingsPage.adding") == height, "the page still")

    app.click("General", type="ItemDelegate")
    expect(not app.sees("Descargas completadas"), "no kinds of them with the notices off")
    app.click("Notificaciones", role="CheckBox")
    app.click("Descargas completadas", role="CheckBox")
    expect((setting("notifyEpisodes"), setting("notifyDownloads")) == (True, False), "one kind alone")

    app.send("update", text="available")
    app.click("Acerca de")
    app.click(like="Ver las novedades")
    app.settle()
    expect(app.sees("Versión 1.1.0, Nueva"), "the version that waits, first among the news")
    app.key("Esc", "Esc")
    expect(not app.sees(name="settingsDialog"), "Esc to close Novedades and then Ajustes")


@flow("playback-manual")
def playback_manual(app):
    """Undetected supported players in Reproducción: group header skipped by keyboard and clicks,
    single amber warning on the executable row, strict mismatch validation, manual link, missing
    saved file recovery, and reset back to auto-detection or missing."""
    def make_exec(name):
        folder = app.profile / "players"
        folder.mkdir(exist_ok=True)
        path = folder / name
        path.write_text("#!/bin/sh\n", encoding="utf-8")
        if not WINDOWS:
            path.chmod(0o755)
        return path

    target_key, target_name = ("mpc-hc", "MPC-HC") if WINDOWS else ("celluloid", "Celluloid")
    auto_key, auto_name = ("potplayer", "PotPlayer") if WINDOWS else ("vlc", "VLC")
    choose_btn = "Elegir .exe…" if WINDOWS else "Elegir…"
    change_btn = "Cambiar .exe…" if WINDOWS else "Cambiar…"

    target_exec = make_exec("mpc-hc64.exe" if WINDOWS else "celluloid")
    other_exec = make_exec("vlc.exe" if WINDOWS else "vlc")
    auto_custom_exec = make_exec("PotPlayerMini64.exe" if WINDOWS else "vlc")
    bad_exec = make_exec("notepad.exe" if WINDOWS else "notepad")

    settings_page(app, "Reproducción")
    expect(not app.sees(like="Ejecutable de "), "no executable row for mpv")

    # Dropdown lists Compatibles (no detectados) with undetected players below it.
    app.click("Reproductor", type="SettingChoice")
    expect(app.sees("Compatibles (no detectados)"), "the undetected section header")
    expect(app.sees(like=f"{target_name}. No detectado · indicar ejecutable"),
           "the undetected player under the header")  # fmt: skip

    # Clicking the non-selectable header does nothing and keeps the current selection.
    app.press("Compatibles (no detectados)")
    expect(app.js("app.settings.player") == "mpv", "clicking header never selects it")
    app.key("Esc")

    # Keyboard navigation skips the header cleanly (both popup closed and popup open).
    app.js("app.settings.player = 'system'")
    app.settle()
    expect(not app.sees(like="Ejecutable de "), "no executable row for system player")
    app.js("forceActiveFocus(Qt.TabFocusReason)", label="Reproductor", type="SettingChoice")
    app.key("Down")
    expect(app.js("app.settings.player") == target_key,
           f"Down from system skips header to {target_key}, got {app.js('app.settings.player')}")
    app.key("Up")
    expect(app.js("app.settings.player") == "system", "Up skips header back to system")

    # Popup open: Down skips header onto the first undetected player, Up skips back, Return picks.
    app.click("Reproductor", type="SettingChoice")
    app.key("Down")
    expect(app.js("highlightedIndex", label="Reproductor", type="SettingChoice")
           == app.js("players.findIndex(p => p.key === '" + target_key + "')",
                     type="PlaybackSettingsPage"),
           "Down inside open popup skips header")  # fmt: skip
    app.key("Up")
    expect(app.js("highlightedIndex", label="Reproductor", type="SettingChoice")
           == app.js("players.findIndex(p => p.key === 'system')",
                     type="PlaybackSettingsPage"),
           "Up inside open popup skips header")  # fmt: skip
    app.key("Down", "Return")
    app.until("undetected player chosen and preserved",
              lambda: app.js("app.settings.player") == target_key)  # fmt: skip

    # Amber warning appears ONCE on Ejecutable de <player>, NOT duplicated on Reproductor row.
    expect(app.sees("Guarda el minuto y sigue con los siguientes episodios"),
           "Reproductor row keeps capability text")  # fmt: skip
    expect(app.sees(f"Ejecutable de {target_name}"), "executable row heading")
    expect(app.sees("No detectado · elige su ejecutable para usarlo"), "missing executable detail")
    expect(app.sees(choose_btn, role="Button"), "primary choose button")
    expect(not app.sees("Restablecer", role="Button"), "no reset button before manual path")

    # Mismatch error via real button click + injected picker.
    app.send("pick-player", path=str(other_exec))
    app.click(choose_btn, role="Button")
    expect(app.sees(f"Ese ejecutable corresponde a VLC, no a {target_name}."),
           "exact player mismatch inline error")  # fmt: skip
    expect(app.js("app.settings.playerExecutable.state") == "missing", "still unlinked after mismatch")

    # Unrecognized executable error.
    app.send("pick-player", path=str(bad_exec))
    app.click(choose_btn, role="Button")
    expect(app.sees(f"Ese archivo no corresponde a {target_name}."), "unrecognized file error")

    # Valid executable accepted and persisted.
    app.send("pick-player", path=str(target_exec))
    app.click(choose_btn, role="Button")
    app.until("manual path active", lambda: app.js("app.settings.playerExecutable.state") == "manual")
    expect(not app.sees(f"Ese archivo no corresponde a {target_name}."), "error cleared on valid pick")
    expect(app.sees(like="Ruta manual · "), "manual path detail")
    expect(app.sees(change_btn, role="Button"), "button changes to Cambiar")
    expect(app.sees("Restablecer", role="Button"), "Restablecer appears")

    # Invalid pick after valid link shows error without overwriting saved path.
    app.send("pick-player", path=str(bad_exec))
    app.click(change_btn, role="Button")
    expect(app.sees(f"Ese archivo no corresponde a {target_name}."), "error shown over existing manual")
    expect(app.js("app.settings.playerExecutable.state") == "manual", "valid saved path preserved")

    # Missing saved file (e.g. deleted / unplugged) shows amber warning with Elegir + Restablecer.
    target_exec.unlink()
    app.js("app.settings.refreshPlayers()")
    app.until("manual-missing detected",
              lambda: app.js("app.settings.playerExecutable.state") == "manual-missing")  # fmt: skip
    expect(app.sees(like="No se encuentra el ejecutable guardado · "), "missing saved file warning")
    expect(app.sees(choose_btn, role="Button") and app.sees("Restablecer", role="Button"),
           "both choose and reset available when saved file is gone")  # fmt: skip

    # Reset clears manual path and restores missing state.
    app.click("Restablecer", role="Button")
    app.until("back to missing", lambda: app.js("app.settings.playerExecutable.state") == "missing")
    expect(not app.sees("Restablecer", role="Button"), "Restablecer hidden after reset")

    # Auto-detected external player: shows detected path, accepts manual override, resets to auto.
    app.js(f"app.settings.player = '{auto_key}'")
    app.settle()
    expect(app.sees(f"Ejecutable de {auto_name}"), "executable row for auto-detected player")
    expect(app.sees(like="Detectado automáticamente · "), "auto-detected detail")
    expect(app.sees(change_btn, role="Button") and not app.sees("Restablecer", role="Button"),
           "Cambiar only for auto-detected")  # fmt: skip
    app.send("pick-player", path=str(auto_custom_exec))
    app.click(change_btn, role="Button")
    app.until("auto player overridden manually",
              lambda: app.js("app.settings.playerExecutable.state") == "manual")  # fmt: skip
    app.click("Restablecer", role="Button")
    app.until("auto detection restored after reset",
              lambda: app.js("app.settings.playerExecutable.state") == "auto")  # fmt: skip
    expect(app.sees(like="Detectado automáticamente · "), "auto path shown again")


def settings_page(app, name):
    app.key("Ctrl+,")
    app.click(name, in_=rows_of("Categorías"))
    app.settle()


def on(app):
    return next(iter(app.focus()["labels"]), "")


@flow("changelog")
def changelog(app):
    """Novedades from the first version to the last and back, by the wheel, the keyboard and the
    list, reading which one is marked."""
    page, listed = {"name": "changelogNotes"}, {"name": "changelogList"}

    def marked():
        return app.js("currentIndex", **listed)

    def place():
        return app.js("contentY - originY", **page)

    def headings():
        """The versions whose number is on view, by their place in the page."""
        top = app.find(**page)[0]["box"]
        found = [(row["box"][1] - top[1], row["labels"][0]) for row in app.find(role="Heading", in_=page)]
        return [name for at, name in sorted(found) if -4 <= at < top[3] - 20]

    def read(count):
        """Novedades of an app with that many versions, whose numbers it returns."""
        history = versions(count)
        app.send("versions", rows=history)
        # Counted as it opens: between two commands the app makes more, in its spare time.
        made = app.js("dialog.open(); Array.prototype.filter.call(contentItem.children, item => item.row)"
                      ".map(item => item.y < contentY + height)", hidden=True, **page)  # fmt: skip
        expect(made and all(made), f"only those on view made to open it, and not {made}")
        app.settle()
        expect(app.js("count", **page) == count, "every version")
        return [row["version"] for row in history]

    names, count = read(6), 6
    expect(marked() == 0 and headings()[0] == names[0], "the newest first")

    # The wheel, down to the end and up again: each one is marked in its turn, and it never bounces.
    for step, order in ((-240, list(range(count))), (240, list(range(count))[::-1])):
        seen, edge, last = [marked()], [], None
        while last != place():
            expect(last is None or (place() - last) * step < 0, "the bar always the way of the wheel")
            last = place()
            app.wheel(name="changelogNotes", y=step)
            for turn in app.frames("[contentY - originY, end - contentY].join()", 12, **page):
                edge.append(min(map(float, turn.split(","))))
            if marked() != seen[-1]:
                seen.append(marked())
            on_view = headings()
            if on_view and step < 0 and last != place():
                expect(marked() >= names.index(on_view[0]) - 1, f"{names[marked()]} marked over {on_view}")
        expect(seen == order, f"each version marked in its turn, not {seen}")
        expect(min(edge) > -0.01, f"no bounce, not {min(edge)}")

    # The list: a near one slides, a far one is there, and what was asked for is what is marked.
    app.key("Esc")
    names, count = read(30), 30
    app.press_again(like=f"Versión {names[1]}", in_=listed)
    way = app.frames("contentY - originY", 45, **page)
    slid(way, 0, app.js("itemAtIndex(1).y - originY", **page), 4 * max(way), "the next version")
    expect(marked() == 1 and headings()[0] == names[1], "the next one, marked and on top")
    for index in (14, 15, 2, count - 1, count - 2, count - 3, 0):
        app.js(f"positionViewAtIndex({index}, ListView.Contain)", **listed)
        app.click(like=f"Versión {names[index]}", in_=listed)
        expect(marked() == index and names[index] in headings(), f"{names[index]} asked for, marked and on view")
    app.key("Home")
    app.settle()

    # The keyboard: ↓ goes from version to version, AvPág reads on, and Tab reaches the link.
    app.js("forceActiveFocus(Qt.TabFocusReason)", **listed)
    app.click(like=f"Versión {names[0]}", in_=listed)
    app.key("Down", "Down")
    expect(marked() == 2 and headings()[0] == names[2], "↓ twice, the third")
    app.key("PgDown", "PgDown", "PgDown")
    expect(marked() > 2, "AvPág marks what is read")
    app.key("End")
    expect(marked() == count - 1, "Fin, the first one of all")
    app.click(like=f"Versión {names[-2]}", in_=listed)
    app.key("End")
    expect(marked() == count - 1, "and again from one that ends where it does")
    links = app.find("Ver todos los cambios", in_=page)
    expect(links, "what changed, at the foot of a version")
    app.key("Tab", "Tab")
    expect("Ver todos los cambios" in app.focus()["labels"], f"Tab to the link, not {app.focus()}")
    expect(marked() == count - 1, "and the page where it was")


@flow("disk-bar")
def disk_bar(app):
    """In a narrower window the parts of the disk are within its bar from the first frame."""
    settings_page(app, "Almacenamiento")
    app.until("it is read", lambda: app.js("known && own > 0", type="DiskBar"))
    # The first one is still to lay out.
    over = app.frames("(window.width = 820, children[0].width - width)", 20, type="DiskBar")[1:]
    expect(max(over) < 1, f"never past it, not {over}")


@flow("storage", prepare=true_sizes)
def storage(app):
    """What is watched goes to the bin only after its question, and comes back."""
    rows = {"name": "storageList"}

    def gone():
        return not files(app, "Yoru no Zakkaya")

    settings_page(app, "Almacenamiento")
    app.until("it is read", lambda: app.js("app.storage.loaded"))
    expect(app.js("app.storage.recoverableCount") > 0, "watched episodes on disk")
    # One, with the keyboard: Delete asks, Esc leaves everything as it was.
    app.js("currentIndex = 1; positionViewAtIndex(1, 0); currentItem.forceActiveFocus(Qt.TabFocusReason)",
           **rows)  # fmt: skip
    app.key("Up")
    app.click(like="Yoru no Zakkaya,", role="CheckBox", in_=rows)
    expect(app.js("app.storage.selectedCount") == 1, "it chosen")
    # Two actions of the same kind, and one of them the page's.
    blue = {"every": app.js("highlighted", label="Mover a la Papelera…", type="Button"),
            "chosen": app.js("highlighted", label="Mover seleccionados a la Papelera…", type="Button")}  # fmt: skip
    expect(blue == {"every": False, "chosen": True}, f"only that of what is chosen in blue: {blue}")
    app.key("Delete")
    expect(app.sees("Mover a la Papelera", type="Button"), "the question")
    app.key("Esc")
    expect(not gone() and app.js("app.storage.selectedCount") == 1, "nothing touched by Esc")
    app.key("Esc")
    expect(app.js("app.storage.selectedCount") == 0 and app.sees(name="settingsDialog"),
           "Esc to leave the selection before Ajustes")  # fmt: skip
    expect(app.js("highlighted", label="Mover a la Papelera…", type="Button"), "the page's own in blue again")
    bar = {"id": "StoragePage.foot", "hidden": True}
    expect(app.js("page.storage.selectAll(true); enabled", **bar) is True, "a bar for all of them")
    expect(app.js("page.storage.selectAll(false); enabled", **bar) is False, "no clicks in it while it goes")
    app.settle()
    expect(not app.sees(**{"id": "StoragePage.foot"}), "and it gone")
    before = app.js("app.storage.totalText")
    app.key("Space")
    app.click("Mover seleccionados a la Papelera…")
    app.key("Return")
    app.until("they are in the bin", gone)
    app.until("it can be undone", lambda: app.js("app.storage.undoText") != "")
    expect(app.js("app.storage.totalText") != before, "the total to say so")
    app.click("Deshacer", type="Button", in_=rows)
    app.until("they are back", lambda: len(files(app, "Yoru no Zakkaya")) == 2)
    app.until("the same figures", lambda: app.js("app.storage.totalText") == before)

    # Ctrl+Z here: the page says what came back, and the window nothing on top of it.
    def videos():
        return len(list((app.profile / "downloads").glob("*/*.mp4")))

    def clean(title):
        had, total = videos(), app.js("app.storage.totalText")
        app.js("app.storage.selectAll(false)")
        app.settle()
        app.click(like=f"{title},", role="CheckBox", in_=rows)
        app.click("Mover seleccionados a la Papelera…")
        app.key("Return")
        app.until("two in the bin", lambda: videos() == had - 2)
        app.until("and read again", lambda: app.js("app.storage.totalText") != total)

    clean("Yoru no Zakkaya")
    app.key("Ctrl+z")
    app.until("back with Ctrl+Z", lambda: len(files(app, "Yoru no Zakkaya")) == 2)
    app.until("told once", lambda: len(app.find("2 episodios recuperados", type="Toast")) == 1)
    expect(len(app.find(type="Toast")) == 1, "and nothing else")
    app.until("the same figures again", lambda: app.js("app.storage.totalText") == before)
    # From another category it is told once too, by the window.
    clean("Yoru no Zakkaya")
    app.click("General", in_=rows_of("Categorías"))
    app.key("Ctrl+z")
    app.until("back from there", lambda: len(files(app, "Yoru no Zakkaya")) == 2)
    app.until("told there", lambda: app.sees("2 episodios recuperados", type="Toast"))
    expect(len(app.find(type="Toast")) == 1, "once")
    app.click("Almacenamiento", in_=rows_of("Categorías"))
    app.until("the same figures there", lambda: app.js("app.storage.totalText") == before)
    # Taken back with its button, the one before is not it, though it says the same.
    clean("El cartógrafo de las islas que nadie recuerda y la brújula que señala siempre a las mareas")
    left = videos()
    said = app.js("app.storage.undoText")
    clean("Yoru no Zakkaya")
    expect(app.js("app.storage.undoText") == said, "the same said of both")
    app.click("Deshacer", type="Button", in_=rows)
    app.until("back with the button", lambda: len(files(app, "Yoru no Zakkaya")) == 2)
    app.until("the other to take back", lambda: app.js("app.storage.undoText") == said)
    app.key("Ctrl+z")
    app.settle()
    expect(not app.js("app.storage.busy") and videos() == left, "the other one still in the bin")


def with_years(*years):
    """For `prepare`: the years the catalogue has."""
    def prepare(run, _):
        run.answers.years = list(years)
    return prepare


@flow("browse-one-year", prepare=with_years(2026))
def browse_one_year(app):
    """A catalogue of one year has none to choose, and no filter on."""
    app.page("Catálogo")
    app.until("its years", lambda: app.js("app.catalog.firstYear") == 2026)
    expect(app.sees("Año: Cualquier año"), "no year on its field")
    expect(not app.sees("Quitar filtros"), "nothing to take away")


@flow("tooltip-under-dialog")
def tooltip_under_dialog(app):
    """What a button says goes away with a dialog opened by the keyboard, or never comes."""
    button = {"like": "Ajustes", "type": "ToolButton"}
    said = "ToolTip.toolTip.visible"
    app.hover(**button)
    app.wait(f"{said} && ToolTip.toolTip.text.startsWith('Ajustes')", **button)
    app.key("Ctrl+,")
    expect(app.sees("Apariencia", type="ItemDelegate"), "Ajustes open")
    expect(not app.js(said, **button), "nothing of it over Ajustes")
    app.key("Esc")
    app.send("away")
    app.hover(**button)
    app.key("Ctrl+,")
    time.sleep(1)  # its delay goes by
    app.settle()
    expect(not app.js(said, **button), "nor once its time comes")
    expect(app.js("text", **button) == "Ajustes · Novedades", "with something to say")
    app.js("app.updater.markReleaseNotesSeen()")
    time.sleep(1)
    app.settle()
    expect(app.js("text", **button) == "Ajustes (Ctrl+,)", "it says something else now")
    expect(not app.js(said, **button), "nor when that changes under Ajustes")

    # In the dialog itself they are said as ever, and come back below once it closes.
    close = {"label": "Cerrar ajustes", "type": "ToolButton"}
    app.hover(**close)
    app.wait(said, **close)
    app.js("changelog().open()")
    app.settle()
    expect(not app.js(said, **close), "but for another dialog over it")
    app.key("Esc")
    app.key("Esc")
    app.send("away")
    app.hover(**button)
    app.wait(said, **button)


@flow("storage-choice")
def storage_choice(app):
    """Only what has something to move is chosen, one by one or all of them."""
    rows = {"name": "storageList"}
    settings_page(app, "Almacenamiento")
    app.until("it is read", lambda: app.js("app.storage.loaded"))
    every, some = app.js("app.storage.count"), app.js("app.storage.selectableCount")
    expect(0 < some < every, "some with watched episodes and some without")
    # The first without any, by the keyboard and by the pointer.
    plain = app.js("{ let at = 0; while (at < count) { positionViewAtIndex(at, 0); forceLayout();"
                   " if (!itemAtIndex(at).selectable) break; ++at } currentIndex = at;"
                   " currentItem.forceActiveFocus(Qt.TabFocusReason); currentItem.title }", **rows)  # fmt: skip
    app.key("Space")
    app.click(like=f"{plain},", role="ListItem", in_=rows)
    expect(app.js("app.storage.selectedCount") == 0, "nothing chosen")
    app.js("toStart()", **rows)
    app.click("Seleccionar todos los animes con episodios vistos")
    expect(app.js("app.storage.selectedCount") == some, "all that have something to move")
    expect(app.sees(like=f"{some} seleccionados · "), "with what they take")
    app.click("Seleccionar todos los animes con episodios vistos")
    expect(app.js("app.storage.selectedCount") == 0, "none again")


@flow("storage-lost", prepare=lose_videos)
def storage_lost(app):
    """The files are in another folder: found from the page that misses them, and undone."""
    settings_page(app, "Almacenamiento")
    app.until("nothing on disk", lambda: app.sees("Buscar tus episodios en este equipo…"))
    expect(app.sees("Reintentar", type="Button"), "or trying again")
    app.js(f"searchDialog.search('{(app.profile / 'gone').as_uri()}')", name="storageList")
    app.until("what is there", lambda: on(app).startswith("Enlazar "))
    app.key("Return")
    app.until("the animes are back", lambda: app.js("app.storage.count") > 0)
    app.until("the search is over", lambda: not app.js("searchDialog.visible", name="storageList"))
    app.click("Deshacer", type="Button")
    app.until("as they were", lambda: app.js("app.storage.count") == 0)

    # Linked again, it is offered until something is done with an anime that was not there.
    app.js(f"searchDialog.search('{(app.profile / 'gone').as_uri()}')", name="storageList")
    app.until("what is there", lambda: on(app).startswith("Enlazar "))
    app.key("Return")
    app.until("it can be undone", lambda: app.sees("Deshacer", type="Button"))
    app.js("app.library.addWork('asagao-no-rakugo', 'Asagao no Rakugo', '')")
    app.until("no more", lambda: not app.sees("Deshacer", type="Button"))
    app.until("the videos stay", lambda: app.js("app.storage.count") > 0)
    settings_page(app, "Biblioteca")
    expect(app.sees("Buscar en este equipo…"), "where it was offered too")
    expect(not app.sees("Deshacer", type="Button"), "nor there")


@flow("storage-away", transfers=True, prepare=take_outer_disk)
def storage_away(app):
    """The folder of the downloads is there, and all the videos are on a disk that is not."""
    settings_page(app, "Almacenamiento")
    app.until("whose they are", lambda: app.sees(like="en un disco que no está conectado"))
    expect(app.sees("Comprueba que su disco está conectado."), "why there is nothing")
    expect(app.sees("Buscar tus episodios en este equipo…"), "another way")
    (app.profile / "Disco fuera").rename(app.profile / "Disco")
    app.click("Reintentar", type="Button")
    app.until("they are back", lambda: app.js("app.storage.count") > 0)


@flow("backup", prepare=lambda run, profile: move_videos(profile, "Inu to Densha"))
def backup(app):
    section = {"name": "backupSection"}
    saved = app.profile / "Mi copia.ahbackup"
    settings_page(app, "Biblioteca")
    app.until("it says what is missing", lambda: app.js("app.backup.missingEpisodes") == 12)
    app.js(f"searchIn('{(app.profile / 'Otro disco').as_uri()}')", **section)
    app.until("what is there", lambda: on(app) == "Enlazar 11 episodios")
    expect(app.sees("No están") and app.sees("No reconocidos"), "what is not there, and whose")
    app.key("Return")
    app.until("they are linked", lambda: app.js("app.backup.linkedText") != "")
    app.until("the keyboard is on what takes it back", lambda: on(app) == "Deshacer")
    app.until("one left", lambda: app.js("app.backup.missingEpisodes") == 1)
    app.key("Return")
    app.until("they are not any more", lambda: app.js("app.backup.missingEpisodes") == 12)
    app.click("Descartar el aviso")
    expect(not app.sees(like="ya no están en su carpeta"), "nothing more about them")
    app.js(f"searchIn('{(app.profile / 'nada').as_uri()}')", **section)
    app.until("the folder is not there", lambda: app.sees(like="La carpeta no existe"))
    expect(app.sees("Elegir otra carpeta…"), "the way on")
    app.key("Esc")

    app.js(f"saveIn('{saved.as_uri()}')", **section)
    app.until("it is saved", saved.exists)
    app.until("and said", lambda: app.sees(like="Copia guardada en"))
    library = "SELECT COUNT(*) FROM anime WHERE in_library = 1"
    works = count(app, library) + 1
    app.js("app.library.addWork('asagao-no-rakugo', 'Asagao no Rakugo', '')")
    app.until("one more", lambda: count(app, library) == works)
    app.click("Restaurar…")
    expect(app.sees("Todavía no hay copias en este equipo."), "none of its own yet")
    app.js(f"restoreFrom('{(app.profile / 'settings.ini').as_uri()}')", **section)
    app.until("that it is none", lambda: app.sees(like="no es una copia de seguridad"))
    app.js(f"restoreFrom('{saved.as_uri()}')", **section)
    app.until("what it holds", lambda: app.sees("¿Restaurar esta copia?"))
    expect(app.sees("Ahora"), "what it replaces")
    app.click("Elegir otra copia")
    expect(app.sees("Elegir un archivo…"), "back to choosing")
    app.js(f"restoreFrom('{saved.as_uri()}')", **section)
    app.until("what it holds", lambda: app.sees("¿Restaurar esta copia?"))
    with contextlib.suppress(Failure):  # it leaves before it answers
        app.key("Return")
    app.restarts()
    app.until("it says what it restored", lambda: app.sees(like="Biblioteca restaurada:"))
    expect(count(app, library) == works - 1, "the library of the copy")
    # What there was is a copy too: the way back.
    settings_page(app, "Biblioteca")
    app.click("Restaurar…")
    app.click(like="Antes de restaurar", role="ListItem")
    app.until("what it holds", lambda: app.sees("¿Restaurar esta copia?"))
    with contextlib.suppress(Failure):
        app.key("Return")
    app.restarts()
    app.until("it is as it was", lambda: count(app, library) == works)


@flow("anilist", prepare=connect_anilist)
def anilist(app):
    server = app.run.anilist

    def state(name):
        names = ("SignedOut", "SigningIn", "Expired", "Off", "Working", "Review", "Waiting", "Synced")
        return app.js("app.anilist.state") == names.index(name)

    def sign_in():
        address = "Dirección en la que se quedó el navegador"
        app.click("Iniciar sesión")
        app.js("patience = 0", name="anilistPage")
        app.until("the way without the browser", lambda: app.sees(address))
        app.click(address)
        app.type(RETURN)
        app.key("Return")

    settings_page(app, "AniList")
    expect(state("SignedOut"), "no session")
    app.click("Iniciar sesión")
    expect(state("SigningIn") and on(app) == "Cancelar", "the keyboard on the way back")
    app.key("Return")
    expect(state("SignedOut"), "the sign-in cancelled")

    sign_in()
    app.until("the changes are ready", lambda: state("Review"), 60)
    expect(not server.saved, "nothing written before the person says so")
    app.click("Ver los cambios…")
    app.key("Esc")
    expect(not server.saved and state("Review"), "nothing written by Esc")
    server.refuse = {"Rakuda to Tsuki"}
    app.click("Ver los cambios…")
    app.key("Return")
    app.until("they are written", lambda: state("Synced"), 60)
    expect(server.saved and app.sees(like="rechazado por AniList: Rakuda to Tsuki"), "the one refused")
    server.refuse = set()
    app.click("Reintentar")
    app.until("it takes it", lambda: any(title == "Rakuda to Tsuki" for title, *_ in server.saved))

    app.click("Confirmar, animes en AniList")
    app.click(like="Aoi Rensa,", role="ListItem")
    app.click(like="Aoi Rensa,", role="ListItem", in_={"name": "answersList"}, nth=0)
    app.until("one left to confirm", lambda: app.js("app.anilist.doubtfulCount") == 1)
    app.click(like="Kumo no Shita no Tennis,", role="ListItem")
    app.click("No vincular")
    app.until("none left", lambda: app.js("app.anilist.doubtfulCount") == 0)
    app.key("Esc")

    title, through = next(iter(AHEAD.items()))
    seen = f"SELECT COUNT(*) FROM episode WHERE slug = '{slugify(title)}' AND state = 2"
    app.until("it is at rest", lambda: state("Synced") or state("Review"), 60)
    app.click("Comprobar si hay progreso que traer de AniList")
    app.until("what is there", lambda: app.sees("Traer"))
    app.key("Return")
    app.until("it is here", lambda: count(app, seen) == through)
    expect(on(app).startswith("Comprobar"), "the keyboard where it was")
    app.click("Deshacer")
    app.until("it is not any more", lambda: count(app, seen) == 1)

    server.expired = True
    app.click("Comprobar si hay progreso que traer de AniList")
    app.until("the session ended", lambda: state("Expired"))
    server.expired = False
    sign_in()
    app.until("it goes on", lambda: state("Synced") or state("Review"), 60)
    server.down = True
    app.click("Comprobar si hay progreso que traer de AniList")
    app.until("why not", lambda: not app.js("app.anilist.checkingIncoming")
              and app.sees("No se pudo leer tu lista de AniList"))  # fmt: skip
    server.down = False
    app.click("Cerrar sesión")
    if app.sees("¿Cerrar la sesión de AniList?"):
        app.click("Cerrar sesión", in_={"type": "ConfirmDialog"}, role="Button")
    app.until("it is out", lambda: state("SignedOut"))


@flow("anilist-none")
def anilist_none(app):
    app.key("Ctrl+,")
    expect(not app.sees("AniList"), "no page without its identifier")
    app.key("Esc", "Ctrl+K")
    app.type("anilist")
    expect(not app.sees("AniList", in_=RESULTS), "nor an action that opens it")


@flow("quit", transfers=True, prepare=slow_downloads)
def leave(app):
    app.js(f"app.library.downloadPendingOf('{slugify(FIRST)}')")
    app.until("it transfers", lambda: "downloading" in states(app, FIRST).values())
    app.until("the tray says it", lambda: app.js("app.activity").startswith("Descargando "))
    app.js("app.requestQuit()")
    app.settle()
    expect(app.sees("¿Salir de AnimeHub?"), "a question before leaving")
    expect(app.sees(like="al volver a abrir AnimeHub"), "what happens to the downloads")
    app.key("Esc")
    expect(not app.sees("¿Salir de AnimeHub?"), "Esc to stay")
    settings_page(app, "Descargas")
    app.key("Ctrl+Q")
    app.settle()
    expect(app.sees("¿Salir de AnimeHub?"), "the same question over Ajustes")
    app.key("Esc")
    app.settle()
    expect(not app.sees("¿Salir de AnimeHub?") and app.sees("Ajustes", role="Heading"), "Esc to stay in Ajustes")
    app.key("Esc")
    app.key("Ctrl+Q")
    app.settle()
    with contextlib.suppress(Failure):  # it leaves before it answers
        app.click("Salir")
    expect(app.process.wait(20) == 0, "AnimeHub to leave")


@flow("dialogs", transfers=True, prepare=slow_downloads)
def dialogs(app):
    """The buttons of a dialog go in one order: the main one, the others and the way out, which Esc
    takes too; what cannot be undone, and a step back, apart at the left. Enter works the main one from
    where the keyboard is when it opens."""

    def buttons_of_it():
        rows = app.find(role="Button", in_={"type": "DialogFoot"})
        return [(row["labels"][0], row["box"]) for row in sorted(rows, key=lambda row: row["box"][0])]

    def foot():
        """Those at its right edge, which touch each other, as they are read."""
        return [name for name, _ in buttons_of_it() if name not in apart()]

    def apart():
        """The one that touches no other."""
        return [name for (name, box), (_, after) in itertools.pairwise(buttons_of_it())
                if after[0] - (box[0] + box[2]) > 24][:1]  # fmt: skip

    def asks(*buttons):
        app.settle()
        expect(foot() == list(buttons), f"{buttons}, and it was {foot()}")

    def esc():
        app.key("Esc")
        app.settle()
        expect(foot() == [], "Esc to close it")

    title = "Origami Senki"
    app.anime(title)
    for number in ("Esc", "23"):
        app.click("Más opciones")
        app.choose("Descargar un rango…")
        asks("Descargar", "Cancelar")
        if number == "Esc":
            esc()
            expect(states(app, title) == {}, "nothing asked for")
        else:  # a number written and not yet given
            app.key("Ctrl+A")
            app.type(number)
            app.key("Return")
            app.until("23 and 24 in the queue", lambda: sorted(states(app, title)) == [23, 24])
            expect(foot() == [], "the dialog closed")

    app.js("app.closeDecisionNeeded()")
    asks("Seguir en la bandeja", "Salir", "Cancelar")
    esc()
    app.anime("Aoi Rensa")
    app.click("Más opciones")
    app.choose("Quitar de la biblioteca…")
    asks("Archivar", "Cancelar")
    expect(apart() == ["Eliminar"], f"what cannot be undone by itself, not {apart()}")
    esc()

    # In every step of the assistant the buttons are in the same place, and Atrás apart.
    places = set()
    for step in range(3):
        app.js(f"{{ begin({step}, false); step = {step} }}", name="jdSetup", hidden=True)
        asks("Reintentar" if step == 2 else "Siguiente", "Cancelar")
        expect(apart() == ["Atrás"] * (step > 0), "a way back from the second step on, apart")
        way_out = app.find("Cancelar", role="Button")[0]["box"]
        places.add(way_out[0])
        esc()
    expect(len(places) == 1, f"one place for the way out: {places}")

    app.scroll(rows_of("Biblioteca"), 0)
    app.click("Amefuri Techō", role="ListItem", right=True)
    app.choose("Añadir anime…")
    asks("Añadir", "Cancelar")
    app.js("currentIndex = indexOfValue('kinmokusei')", id="FranchiseMenu.choices")
    app.key("Return")
    asks()
    app.click("Amefuri Techō", role="ListItem", right=True)
    app.choose("Ver franquicia")
    app.until("the anime added", lambda: app.js("count", **rows_of("Animes de la franquicia")) == 4)


@contextlib.contextmanager
def taken(library):
    """The library as another AnimeHub has it, with its lock (src/core/platform/file_lock.h)."""
    with open(library / "animehub.lock", "a+b") as lock:
        if WINDOWS:
            import msvcrt

            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


@flow("library-taken")
def library_taken(app):
    folder = app.profile / "taken"
    folder.mkdir()
    with taken(folder):
        process, log = start(
            app.exe, folder, SIZE, 1, "http://127.0.0.1:9/api/v1/", "2026-01-01T00:00:00Z",
            "--smoke-screenshot", str(folder / "shot.png"),
        )  # fmt: skip
        with log:
            expect(process.wait(60) == 6, "the start to leave the library to who has it")
        left = {file.name for file in folder.iterdir()} - {"animehub.lock", "app.log", "shot.png.log"}
        expect(not left, f"nothing of the profile written, not {left}")


# ---- What was watched

HISTORY = rows_of("Historial")
# The last line in hand, and whole on view.
LAST = "currentIndex === count - 1 && currentItem?.y + currentItem?.height <= contentY + height"


def pane(app, tab):
    app.click(tab, role="PageTab")
    app.wait("!app.stats.loading && !app.yearInReview.loading")


@flow("history")
def history(app):
    def lines():
        """What each line on view is about, from above."""
        return app.js("Array.from({ length: count }, (_, row) => itemAtIndex(row))"
                      ".filter(row => row?.y + row?.height > contentY && row.y < contentY + height)"
                      ".map(row => row.title + ' ' + row.what).join('\\n')", **HISTORY).split("\n")  # fmt: skip

    def top():
        return app.js("itemAt(width / 2, contentY + 60)?.slug + ' ' + contentY", **HISTORY)

    def first_on_view():
        row = app.js("indexAt(width / 2, contentY + 60)", **HISTORY)
        return app.js(f"itemAtIndex({row}).title + itemAtIndex({row}).text"
                      f" + Math.round(itemAtIndex({row}).y - contentY)", **HISTORY)  # fmt: skip

    def in_list(row, what):
        app.until(f"the keyboard at {what}",
                  lambda: app.js("activeFocus && currentIndex", **HISTORY) == row)  # fmt: skip

    app.anime(SERIES)
    app.click("Historial", role="ListItem")

    # Walked with the keyboard, it brings more.
    app.key("Tab", "Tab")
    while not app.js("activeFocus", **HISTORY):
        app.key("Tab")
    for _ in range(12):
        app.key("PgDown")

    # What arrives above moves nothing of what is read.
    whole = app.js("app.history.count")
    expect(whole > 50, f"more lines as they are walked, not only {whole}")
    seen = first_on_view()
    app.js("app.libraryAnime.markWatched(7)")
    app.until("the mark is in the history", lambda: app.js("app.history.count") == whole + 1)
    app.settle()  # the list lays out what the model has said
    expect(first_on_view() == seen, f"{seen} where it was, not {first_on_view()}")

    # There and back, with the keyboard, to the same line at the same height.
    before = top()
    line = app.js("currentItem.title + currentItem.text", **HISTORY)
    title = app.js("currentItem.title", **HISTORY)
    app.key("Return")
    expect(app.sees(title, name="pageTitle"), f"the page of {title}")
    app.click("Volver a Historial")
    expect(top() == before, f"the line it was opened from, {before}, not {top()}")
    app.key("Alt+Right", "Alt+Left")
    expect(top() == before, "the same with Alt+←")
    held = app.js("currentItem.title + currentItem.text", **HISTORY)
    expect(held == line, f"{line} still in hand, not {held}")

    # The last one of all, and the first.
    oldest = app.run.library.viewings()[0]
    app.key("End")
    app.until("End to go to the oldest", lambda: app.js(f"{LAST} && currentItem.slug", **HISTORY)
              == oldest[0])  # fmt: skip
    app.key("Home")
    expect(app.js("currentIndex", **HISTORY) == 0, "Home to go to the newest")

    # The newest first.
    app.js("positionViewAtBeginning()", **HISTORY)
    expect("7" in lines()[0] and SERIES in lines()[0], f"it at the top, not {lines()[0]}")

    # Out, one or all, and back.
    app.click(like=SERIES, role="ListItem", in_=HISTORY, right=True)
    app.choose("Quitar del historial")
    app.until("the line goes", lambda: SERIES not in lines()[0])
    in_list(0, "the line removed from its menu")
    app.click("Deshacer")
    app.until("Deshacer brings it back, in sight", lambda: SERIES in lines()[0])
    in_list(0, "the one that came back")
    app.key("Down", "Down")
    app.key("Delete")
    in_list(2, "the one removed with Supr")
    app.click("Deshacer")
    in_list(2, "the one that came back")
    app.hover(like=SERIES, role="ListItem", in_=HISTORY)
    app.click("Quitar del historial", role="Button", in_=HISTORY, nth=0)
    app.until("the line goes with its ✕", lambda: SERIES not in lines()[0])
    in_list(0, "the one of the ✕")
    app.click("Deshacer")
    app.until("back again", lambda: SERIES in lines()[0])
    whole = app.js("app.history.count")
    app.click("Borrar historial")
    expect("Cancelar" in app.focus()["labels"], f"the keyboard on the way back, not on {app.focus()}")
    app.key("Return")
    expect(not app.sees(type="ConfirmDialog"), "Enter to take it")
    expect(app.js("app.history.count") == whole, "nothing gone at Cancelar")
    app.click("Borrar historial")
    app.click("Borrar historial", in_={"type": "ConfirmDialog"}, role="Button")
    app.until("the history is empty", lambda: app.js("app.history.empty"))
    expect(not app.sees("Borrar historial"), "nothing left to clear")
    app.click("Deshacer")
    app.until("and all of it back", lambda: app.js("app.history.count") >= 50)
    expect(SERIES in lines()[0], "from its beginning")


@flow("history-empty", variant="empty")
def history_empty(app):
    """With nothing watched, its three parts say so in the same place."""
    for height in (720, 600):
        app.js(f"window.height = {height}")
        app.settle()
        tops = {}
        for part in ("history", "statistics", "year"):
            app.js(f"libraryPage.openHistory('{part}')")
            app.until(f"{part} is read", lambda: app.sees(type="EmptyState"))
            tops[part] = app.find(role="Heading", in_={"type": "EmptyState"})[0]["box"][1]
        expect(len(set(tops.values())) == 1, f"the three titles at one height, not {tops}")


@flow("history-long", variant="many")
def history_long(app):
    """End, on twenty thousand lines of which it has read a few, goes to the last one of all."""
    slug, number, *_ = app.run.library.viewings()[0]
    app.click("Historial", role="ListItem")
    while not app.js("activeFocus", **HISTORY):
        app.key("Tab")
    app.key("End")
    app.until("the oldest line of all", lambda: app.js(
        f"{LAST} && currentItem.slug + ' ' + currentItem.episode", **HISTORY) == f"{slug} {number}")
    expect(app.js("count", **HISTORY) > 10_000, "all of them to be there")
    app.key("PgUp", "Home")
    expect(app.js("atYBeginning && currentIndex", **HISTORY) == 0, "Home to go back to the first")


@flow("statistics")
def statistics(app):
    def title():
        return app.js("app.stats.periodText")

    def reading():
        app.wait("!app.stats.loading")

    app.click("Historial", role="ListItem")
    app.press_again("Estadísticas", role="PageTab")
    # Each bar is drawn as long as it is: none longer on its way.
    genres = app.frames("Math.max(0, ...children[1].children.filter(line => line.genre).map(line => line.children[1].width))",
                        45, type="GenreBars", hidden=True)  # fmt: skip
    expect(genres[-1] > 0 and max(genres) == genres[-1], f"the bars of the genres never over their length, not {genres}")
    pane(app, "Estadísticas")
    week = title()
    app.click("Anterior")
    reading()
    expect(title() != week, "another week")
    app.click("Siguiente")
    reading()
    expect(title() == week, f"{week} again, not {title()}")
    expect(not app.js("app.stats.hasNext"), "nothing after this week")

    app.click("Año")
    reading()
    bars = {"type": "TimeBars"}
    app.js("forceActiveFocus(Qt.TabFocusReason)", **bars)
    app.key("Home", "Right")
    expect(app.js("shown", **bars) == 1, "the second bar in hand")
    expect(app.js("told(bars[1])", **bars).startswith("Febrero"), "February's figures")
    app.key("End")
    expect(app.js("bars[shown].current", **bars), "to come no further than this month")

    work = app.find(type="PosterCard")[0]["labels"][0]
    app.click(work, type="PosterCard")
    app.click("Volver a Historial")
    expect(app.js("app.stats.active") and title() == "2026", "the statistics of the year again")


@flow("year")
def year(app):
    app.click("Historial", role="ListItem")
    offered = app.js("app.yearInReview.offered")
    expect(offered == 2025, f"in March, the year that ended and not {offered}")
    pane(app, "Resumen de 2025")
    expect(app.sees("2025 en anime"), "its title")
    app.click(name="yearChoice")
    app.key("Home", "Return")
    app.wait("!app.yearInReview.loading")
    chosen = app.js("app.yearInReview.year")
    expect(chosen != 2025, "the other year")
    expect(app.sees(f"Resumen de {chosen}", role="PageTab"), "its tab to say it")

    app.click(name="shareYear")
    dialog = {"name": "yearImageDialog"}
    app.wait("view.imageReady", **dialog)
    # It opens in the look of the app: the other one is asked for, or the picture may be the same.
    first, light = app.js("String(view.imageUrl)", **dialog), app.js("light", **dialog)
    app.click("Oscuro" if light else "Claro")
    app.until("the other look is drawn", lambda: app.js("view.imageReady", **dialog)
              and app.js("String(view.imageUrl)", **dialog) != first)  # fmt: skip
    # What is said of it covers none of what the dialog has.
    app.js("app.message('Imagen copiada', false)")
    app.settle()
    told = app.find(type="Toast")[0]["box"]
    for name in ("Copiar imagen", "Guardar imagen", "Claro", "Oscuro"):
        x, y, w, h = app.find(name, in_=dialog)[0]["box"]
        apart = told[0] + told[2] <= x or x + w <= told[0] or told[1] + told[3] <= y or y + h <= told[1]
        expect(apart, f"the notice, {told}, off {name}, {[x, y, w, h]}")
    app.key("Esc")
    expect(not app.sees(**dialog), "Esc to close the image")
    expect(app.focus()["name"] == "shareYear", "the keyboard back in Compartir")


# ---- Everything, with Ctrl+K

PANEL = {"name": "searchPanel"}
RESULTS = {"name": "searchResults"}


def in_hand(app, when):
    """The title of the row that is lit, which is the one Return opens, and is on view."""
    # At once: an answer of the catalogue may come between two questions.
    lit, opens = json.loads(app.js(
        "JSON.stringify([Array.from({ length: count }, (_, row) => itemAtIndex(row))"
        ".filter(row => row?.highlighted).map(row => row.title).join(' | '),"
        " count ? itemAtIndex(root.search.current)?.title ?? 'one not in sight' : ''])",
        **RESULTS))  # fmt: skip
    expect(lit == opens, f"the row that opens lit, {opens}, not «{lit}», at {when}")
    return lit


def answered(app, when):
    app.wait("!search.searching", **PANEL)
    app.settle()
    return in_hand(app, when)


def where(app):
    """The place on view, by what the window would say of it."""
    if app.sees(name="settingsDialog"):
        chosen = app.js("currentIndex", **rows_of("Categorías"))
        return "Ajustes, " + app.js(f"window.settings().categories[{chosen}].key")
    tab = app.js("tabs.currentIndex")
    if tab == 1:
        genre = app.js("app.catalog.genre")
        return "an anime of the catalogue" if app.js("catalogPage.depth") > 1 else f"Catálogo{genre and ', ' + genre}"
    if tab:
        return ("Horario", "Descargas")[tab - 2]
    if app.js("Boolean(libraryPage.selectedGroup)"):
        return "a franchise"
    place = app.js("JSON.stringify(libraryPage.location())")
    kept = app.js("[app.library.archivedOnly, app.library.filter, app.library.search,"
                  " app.library.onDiskOnly].join()")  # fmt: skip
    return f"{place} {kept}"


IN_THE_PAGE = """(() => {
    const page = tabs.currentIndex === 0 ? libraryPage.besideItem()
                 : [null, catalogPlace, schedulePlace, downloadsPlace][tabs.currentIndex].item
    let item = activeFocusItem
    while (item && item !== page)
        item = item.parent
    return item !== null && page !== null
})()"""


@flow("everywhere-places", prepare=connect_anilist)
def everywhere_places(app):
    """Every page and filter Ctrl+K offers, from every page: it ends where its name says."""

    def library(grid=False, history="", archive=False, chosen=0):
        place = (f'{{"slug":"","group":0,"grid":{str(grid).lower()},"history":"{history}","playlist":false,'
                 f'"archive":{str(archive).lower()}}}')  # fmt: skip
        return f"{place} {str(archive).lower()},{chosen},,false"

    # What is typed for each, and where it ends.
    ends = {
        "biblioteca": library(),
        "mis animes": library(),
        "catalogo": "Catálogo",
        "horario": "Horario",
        "descargas": "Descargas",
        "historial": library(history="history"),
        "estadisticas": library(history="statistics"),
        "resumen del": library(history="year"),
        "viendo": library(grid=True, chosen=1),
        "en emision": library(grid=True, chosen=2),
        "sin empezar": library(grid=True, chosen=3),
        "vistos": library(grid=True, chosen=4),
        "favoritos": library(grid=True, chosen=5),
        "solo en disco": library(grid=True).replace(",,false", ",,true"),
        "drama": "Catálogo, drama",
        "hoshikuzu ferry": "a franchise",
        "para ver": library(grid=True, chosen=6),
        "ver mas tarde": library(grid=True, chosen=7),
        "archivo": library(archive=True),
    }

    def narrowed():
        app.js("app.library.filter = 5; app.library.onDiskOnly = true; app.library.search = 'yo'")

    places = {
        "home": lambda: None,
        "the posters": lambda: app.click("Animes", role="ListItem"),
        "the list, narrowed": narrowed,
        "the Archivo": lambda: app.js("app.library.archivedOnly = true"),
        "an anime": lambda: app.anime(SERIES),
        "a franchise": lambda: app.click("Hoshikuzu Ferry", role="ListItem"),
        "the history": lambda: app.js("libraryPage.openHistory('history')"),
        "the statistics": lambda: app.js("libraryPage.openHistory('statistics')"),
        "the year": lambda: app.js("libraryPage.openHistory('year')"),
        "the catalogue": lambda: app.page("Catálogo"),
        "an anime of the catalogue": lambda: app.js("window.openAnime('asagao-no-rakugo')"),
        "the schedule": lambda: app.page("Horario"),
        "the downloads": lambda: app.page("Descargas"),
    }

    def go(text):
        app.key("Ctrl+K")
        app.type(text)
        name = in_hand(app, f"«{text}»")
        app.key("Return")
        return name

    wrong = []
    for place, enter in places.items():
        for text, end in ends.items():
            app.js("catalogPage?.home(); tabs.currentIndex = 0; libraryPage.select('');"
                   " app.library.archivedOnly = false; app.library.search = '';"
                   " app.library.onDiskOnly = false; app.library.filter = 0; app.catalog.genre = ''")  # fmt: skip
            enter()
            name = go(text)
            found = where(app)
            # A page leaves the list beside it as it was; only Biblioteca takes it out of the Archivo.
            record = text in ("historial", "estadisticas", "resumen del")
            if place == "the list, narrowed" and (record or text in ("biblioteca", "mis animes")) or (
                place == "the Archivo" and record
            ):
                found, end = found.split(" ")[0], end.split(" ")[0]
                if place == "the Archivo":
                    end = end.replace('"archive":false', '"archive":true')
            if found != end:
                wrong.append(f"{name} from {place}: {found}, not {end}")
            # And the keyboard goes there too: not to a tab, nor to the list beside the page.
            stop = app.focus()
            if not stop or not stop["shown"] or stop["type"] == "PageTab" or not app.js(IN_THE_PAGE):
                wrong.append(f"{name} from {place}: the keyboard on {stop}")
    expect(not wrong, "each to end in its place:\n" + "\n".join(wrong))
    app.js("app.library.archivedOnly = false; app.library.filter = 7")
    app.js("app.library.archivedOnly = true")  # as its own entry of the menu does
    app.settle()
    expect(app.sees("Densetsu no Bentō", role="ListItem"), "the Archivo whole after a filter")

    # Estadísticas on the period it is asked for by, today's, whichever it was left on.
    for text, period in ("este mes", 1), ("este ano", 2), ("esta semana", 0):
        go(text)
        seen = app.js("[Number(app.stats.period), app.stats.hasNext, app.stats.periodText]")
        expect(seen[:2] == [period, False], f"«{text}» on its period, not {seen}")
        app.js("app.stats.previous()")
        app.settle()
        go(text)
        again = app.js("[Number(app.stats.period), app.stats.hasNext, app.stats.periodText]")
        expect(again == seen, f"«{text}» again on the same, not {again}")

    for text, section in {
        "almacenamiento": "storage", "ajustes": "general", "ajustes de reproduccion": "playback",
        "ajustes de la biblioteca": "library", "apariencia": "appearance",
        "ajustes de descargas": "downloads", "ajustes de red": "network",
        "anilist": "anilist",
        "dispositivos": "linked-devices", "acerca": "about",
    }.items():  # fmt: skip
        if not app.js(f"window.settings().categories.some(category => category.key === '{section}')"):
            continue  # Almacenamiento comes apart
        for enter in (places["an anime of the catalogue"], places["the Archivo"]):
            enter()
            name = go(text)
            expect(where(app) == f"Ajustes, {section}", f"{name} to open {section}, not {where(app)}")
            app.key("Esc")


@flow("everywhere-queue", transfers=True, prepare=slow_downloads)
def everywhere_queue(app):
    """The queue paused and resumed with Ctrl+K: the row says what it does and the notice, that."""

    def told(notice):
        # At once: the notice leaves by itself, and with a queue at work nothing settles for long.
        app.js("toast.hide()")
        app.wait("!toast.visible")
        app.send("key", text="Return", quick=True)
        app.wait("toast.visible")
        expect(app.sees(notice, type="Toast"), f"«{notice}» and not {app.find(type='Toast')}")

    queue_three(app)
    for asked, name, notice, running in (
        ("cola", "Pausar cola", "Cola en pausa", False),
        ("cola", "Reanudar cola", "Cola reanudada", True),
        ("pausar", "Pausar cola", "Cola en pausa", False),
    ):
        app.key("Ctrl+K")
        app.type(asked)
        expect(in_hand(app, asked) == name, f"{name}, not {in_hand(app, asked)}")
        told(notice)
        expect(app.js("app.downloads.queueRunning") == running, "the queue to do it")

    # It changes with the list open: the row says it.
    app.key("Ctrl+K")
    app.type("cola")
    app.js("app.downloads.toggleQueueRunning()")
    expect(in_hand(app, "resumed meanwhile") == "Pausar cola", "the row to follow the queue")
    told("Cola en pausa")
    expect(not app.js("app.downloads.queueRunning"), "it paused")


@flow("everywhere-size")
def everywhere_size(app):
    """The panel is as tall as what it finds, its top edge always in the same place, and only the
    row in hand says what it does."""

    def box(text):
        app.key("Ctrl+A")
        app.type(text)
        app.wait("!search.searching", **PANEL)
        app.settle()
        return [int(part) for part in app.js("[x, y, width, height].join()", **PANEL).split(",")]

    app.key("Ctrl+K")
    whole, few, none = box("ho"), box("kinmokusei"), box("qwxyz")
    expect(whole[1] == few[1] == none[1], f"the same top edge: {whole}, {few}, {none}")
    expect(max(none[3], few[3]) < whole[3] <= 560, f"as tall as what there is: {none}, {few}, {whole}")
    foot = box("kinmokusei")[3]
    last = app.js("itemAtIndex(count - 1).y + itemAtIndex(count - 1).height - contentY + y", **RESULTS)
    expect(0 <= foot - last <= 12, f"its foot right under the last row, at {last}, not at {foot}")
    lit = app.js("Array.from({ length: count }, (_, row) => itemAtIndex(row))"
                 ".filter(row => row && row.contentItem.children[3].opacity > 0).length", **RESULTS)  # fmt: skip
    expect(lit == 1, f"what it does on one row, not on {lit}")
    box("hoshikuzu")
    both = app.js("Array.from({ length: count }, (_, row) => itemAtIndex(row)).filter(row => row"
                  " && row.contentItem.children[0].visible === row.contentItem.children[1].visible).length", **RESULTS)  # fmt: skip
    expect(both == 0, "a poster or a symbol on every row, never both")
    # What is under a short one is not of it, though its list is as tall as the tallest.
    x, y, width, height = box("kinmokusei")
    expect(app.js("height", **RESULTS) > height and app.js("contentItem.clip", **PANEL), "its list cut at its foot")
    app.step(at=[x + width / 2, y + height + 60], ms=200)
    app.step(button="down")
    app.step(button="up")
    app.settle()
    expect(not app.sees(**PANEL), "a press under it to close it")


@flow("everywhere")
def everywhere(app):
    panel = PANEL

    def found(text):
        app.key("Ctrl+A")
        app.type(text)
        app.wait("!search.searching", **panel)
        rows = app.find(role="ListItem", in_=rows_of("Resultados"))
        return [row["labels"][0] for row in sorted(rows, key=lambda row: row["box"][1])]

    app.key("Ctrl+2", "Tab", "Tab")
    held = app.focus()["labels"]
    app.key("Ctrl+K")
    expect(app.focus()["name"] == "searchField", "to write at once")
    app.key("Esc")
    expect(not app.sees(**panel) and app.focus()["labels"] == held, f"{held} in hand again")
    app.click(name="searchButton")
    expect(app.sees(**panel), "the same with the mouse")
    app.key("Ctrl+K")
    expect(not app.sees(**panel), "Ctrl+K to close it too")

    app.key("Ctrl+K")
    rows = found("lemon")
    expect(rows[0] == SERIES, f"the work first, not {rows}")
    app.key("Return")
    expect(app.sees(SERIES, name="pageTitle"), "its page")
    app.key("Alt+Left")
    expect(app.js("tabs.currentIndex") == 1, "and back to where it was opened")

    app.key("Ctrl+K")
    found("ho")
    count = app.js("search.count", **panel)
    app.key("End")
    expect(app.js("search.current", **panel) == count - 1, "End to go to the last")
    app.key("Down")
    app.key("Home")
    expect(app.js("search.current", **panel) == 0, "Home to go to the first")

    expect("Estadísticas" in found("estadisticas")[0], "a page by its name, without its accent")
    app.key("Return")
    expect(app.js("libraryPage.showHistory && libraryPage.historyTab") == "statistics", "that page")
    app.key("Ctrl+K")
    found("apariencia")
    app.key("Return")
    expect(app.sees(name="settingsDialog"), "a section of the settings")
    app.key("Esc")

    app.key("Ctrl+K")
    expect(not found("qwxyz"), "nothing by that name")
    app.key("Return")
    expect(app.js("tabs.currentIndex") == 1 and not app.sees(**panel), "the catalogue to look for it")


# ---- The keyboard


@flow("keyboard", prepare=connect_anilist)
def keyboard(app):
    """Tab goes round every page and every kind of dialog: each stop is on screen and shows that
    it has the keyboard, and the round ends where it began."""
    width, height = map(int, SIZE.split("x"))

    def key_of(stop):
        return stop["type"], stop["id"], *stop["labels"], *stop["box"][:1]

    def tab(place, key="Tab"):
        app.send("key", text=key, quick=True)
        stop = app.focus()
        expect(stop, f"the keyboard somewhere in {place}")
        what = f"{place}: {stop['type']} {stop['labels'][:1]}"
        expect(stop["shown"] and stop["enabled"], f"{what} to answer")
        x, y, w, h = stop["box"]
        expect(-1 <= x + w / 2 <= width + 1 and -1 <= y + h / 2 <= height + 1, f"{what} in sight")
        expect(stop["framed"], f"{what} framed")
        return stop

    def round_of(place, least):
        stops = [tab(place)]
        for _ in range(200):
            stop = tab(place)
            if key_of(stop) == key_of(stops[0]):
                break
            stops.append(stop)
        else:
            raise Failure(f"Tab never comes back in {place}")
        expect(len(stops) >= least, f"at least {least} stops in {place}, not {len(stops)}")
        return stops

    def episodes(stops):
        """The episodes whose stops are among these, in the order they are gone through."""
        said = [text.split(",")[0] for stop in stops for text in stop["labels"][-1:]
                if text.startswith("Episodio ")]  # fmt: skip
        return [int(text.split()[1]) for text in dict.fromkeys(said)]

    for number, page in enumerate(("Biblioteca", "Catálogo", "Horario", "Descargas"), 1):
        app.key(f"Ctrl+{number}")
        round_of(page, 8)
    app.key("Ctrl+1")
    for part, least in (("history", 9), ("statistics", 14), ("year", 14)):
        app.js(f"libraryPage.openHistory('{part}')")
        app.wait("!app.stats.loading && !app.yearInReview.loading")
        round_of(f"Historial, {part}", least)
    app.js("app.upNext.append('lemon-soda-detectives', [3]); app.upNext.append('lemon-soda-detectives', [5])")
    round_of("Inicio, con la lista de reproducción", 12)
    app.js("libraryPage.openPlaylist()")
    round_of(PLAYLIST, 12)
    app.js("app.upNext.clear(); window.doneForGood()")  # its «Deshacer» would go in the middle of a round
    round_of(f"{PLAYLIST}, vacía", 8)
    app.key("Esc")
    # A franchise, whose header is in the grid of its works: the same round every time, both ways.
    app.js("window.openFranchise(app.library.groupAt([...Array(app.library.rowCount()).keys()]"
           ".find(row => app.library.groupAt(row))))")
    app.settle()
    for card in range(2):
        stops = round_of("la franquicia", 15)
        labels = [stop["labels"][-1] for stop in stops]
        for what in ("Volver a", "Más opciones"):
            expect(any(what in label for label in labels), f"«{what}» in the round of the franchise: {labels}")
        expect(sum(stop["type"] == "Control" for stop in stops) == 1, f"its title in the round: {labels}")
        expect(sum(stop["type"] == "PosterCard" for stop in stops) == 1, f"its works, as one stop: {labels}")
        keys = [key_of(stop) for stop in stops]
        at = 0
        for key, step in (("Tab", 1), ("Shift+Tab", -1)):
            for number in range(60 if card == 0 else len(keys)):
                at += step
                stop = tab("la franquicia", key)
                expect(key_of(stop) == keys[at % len(keys)], f"{number + 1} {key}: {keys[at % len(keys)]}, not {stop}")
        # From another of its works, which is their stop from then on.
        while app.focus()["type"] != "PosterCard":
            tab("la franquicia")
        place = app.js("currentIndex", **rows_of("Animes de la franquicia"))
        expect(place == card, f"the work the arrows were at, not {place}")
        app.key("Right")
        expect(app.js("currentIndex", **rows_of("Animes de la franquicia")) == card + 1, "→ to the next one")
        expect(app.focus()["type"] == "PosterCard", f"with the keyboard, not {app.focus()}")
    app.click("Animes", role="ListItem")
    for view in ("Portadas", "Lista"):
        app.click(view)
        first, again = ([key_of(stop) for stop in round_of(f"Animes, {view}", 14)] for _ in range(2))
        expect(sorted(map(str, first)) == sorted(map(str, again)), f"the same round again in {view}")
        expect(any("Ordenar por" in key for key in again), f"what is over the works in the round of {view}: {again}")
    app.anime(SERIES)
    app.click("Mostrar el visto")
    order = episodes(round_of("la ficha", 12))
    expect(order == list(range(1, 13)), f"the episodes in order, not {order}")
    # From the middle, once scrolled there and up a little: the rows above were made after those
    # below them.
    app.scroll(rows_of("Episodios"))
    app.scroll(rows_of("Episodios"), 0.5)
    app.click(like="Episodio 9,")
    back = episodes([tab("la ficha", "Shift+Tab") for _ in range(26)])
    expect(back == list(range(8, 0, -1)), f"up the episodes, not {back}")

    # What leaves the view lets go of the keyboard: Return changes nothing unseen.
    def on(label):
        return label in (app.focus() or {"labels": []})["labels"]

    app.click("Inicio", role="ListItem")
    app.anime(SERIES)
    for _ in range(40):
        if on("Añadir a favoritos"):
            break
        app.key("Tab")
    expect(on("Añadir a favoritos"), "the favourite with the keyboard")
    app.key("Ctrl+3")
    expect(on("Horario"), f"the tab of the page there with the keyboard, not {app.focus()}")
    app.key("Return", "Alt+Left")
    expect(on("Añadir a favoritos"), f"the favourite as it was, not {app.focus()}")
    app.key("Alt+Left")
    expect(app.sees(like="Para ver"), "Inicio one place back")
    expect(app.focus()["shown"], f"the keyboard in sight in Inicio, not {app.focus()}")

    app.key("Ctrl+,")
    for category in ("Apariencia", "Biblioteca", "Reproducción", "Descargas", "Almacenamiento",
                     "Red", "AniList", "Dispositivos vinculados", "Acerca de", "General"):  # fmt: skip
        app.click(category, in_=rows_of("Categorías"))
        # AniList without a session: the categories, its button and the one that closes.
        round_of(f"Ajustes, {category}", 3 if category == "AniList" else 4)
    app.click("Biblioteca", in_=rows_of("Categorías"))
    expect(any(str(tab("Ajustes")["labels"][:1]).startswith("['Más información")
               for _ in range(10)), "an ⓘ among the first stops of Biblioteca")  # fmt: skip
    app.key("Esc")
    expect(not app.sees(name="settingsDialog"), "Esc to close Ajustes from the ⓘ of a row")


@flow("menus")
def menus(app):
    """The library's column, its menus and a dialog, without the mouse."""

    def on():
        return next(iter(app.focus()["labels"]), "")

    def steps(key, until, what):
        for _ in range(20):
            if until():
                return
            app.key(key)
        raise Failure(f"{what} never had the keyboard")

    steps("Tab", lambda: on() == "Todos", "the filter")
    app.key("Return")
    app.key("Down", "Down", "Down", "Return")
    expect(on() == "Viendo", f"the third filter chosen and the keyboard back on it, not {on()}")
    app.key("Return", "Down", "Return")
    expect(on() == "Todos", "the first filter again")

    steps("Tab", lambda: app.focus()["role"] == "ListItem", "a row")
    # A franchise unfolds with nothing open: the keyboard stays on its row.
    rows, title = rows_of("Biblioteca"), on()
    group = app.js("[...Array(count).keys()].find(row => model.groupAt(row))", **rows)
    for _ in range(2):
        app.js(f"model.toggleGroup(model.groupAt({group}))", **rows)
        app.settle()
        row = app.js("currentItem?.title ?? ''", **rows)
        expect(row == on() == title, f"the keyboard still on {title}, not {row}")
    app.key("Down", "Down")
    title = on()
    expect(app.sees(title, name="pageTitle"), f"the arrows to open {title}")
    app.key("Menu")
    app.until("the row's menu opens", lambda: app.sees("Crear franquicia…", role="MenuItem"))
    app.key("Esc")
    expect(on() == title, "Esc to give the keyboard back to the row")
    app.key("Menu")
    steps("Down", lambda: on() == "Crear franquicia…", "the entry to group it")
    app.key("Return")
    expect(app.sees(name="createFranchiseTitle"), "the dialog the menu opens")
    app.type("Una saga")
    app.key("Return")
    expect(app.sees("Una saga", role="ListItem"), "the franchise in the list")


LIST = rows_of("Biblioteca")


def searched_and_cleared(app, titles):
    """The list is searched, a result opened and the search cleared: the row that is open goes back among
    the others, the list stays where it was and the keyboard, in the search."""

    def rows():
        return app.js("Array.from(contentItem.children).filter(row => row.visible && row.title !== undefined)"
                      ".map(row => ({ place: row.index, y: row.y, title: row.title }))", **LIST)  # fmt: skip

    def in_their_places(when):
        seen = sorted(rows(), key=lambda row: row["place"])
        wrong = [row for row in seen if row["y"] != seen[0]["y"] + (row["place"] - seen[0]["place"]) * 38]
        expect(len(seen) > 0 and not wrong, f"each row in its place {when}, not {wrong} among {seen[:2]}")

    for title in titles:
        app.click("Buscar en la biblioteca", role="EditableText")
        app.type(title)
        in_their_places(f"with «{title}» searched")
        app.click(title, role="ListItem", in_=LIST)
        app.click("Limpiar búsqueda", in_={"type": "LibraryList"})
        app.until("all of them again", lambda: app.js("model.search === '' && count > 20", **LIST))
        in_their_places(f"with «{title}» open and no search")
        expect(app.js("contentY - originY", **LIST) <= 2, f"the list at its top, with «{title}» open")
        expect(app.js("currentItem?.title", **LIST) == title, f"«{title}» the row in hand")
        expect("Buscar en la biblioteca" in app.focus()["labels"], f"the keyboard in the search, not {app.focus()}")

    # Down the list, a change of the library moves nothing, with the open row above what is on view.
    app.js("libraryPage.select(app.library.slugAt(0) || app.library.slugAt(1))")
    app.scroll(LIST, 0.6)
    app.js("forceActiveFocus(Qt.TabFocusReason)", **LIST)
    app.scroll(LIST, 0.6)
    place, had = app.js("contentY", **LIST), app.focus()["labels"]
    app.js("app.library.order = 1 - app.library.order")
    app.settle()
    in_their_places("in another order")
    app.js("app.library.order = 1 - app.library.order")
    app.settle()
    in_their_places("in the first order again")
    expect(app.js("contentY", **LIST) == place, f"the list at {place}, not {app.js('contentY', **LIST)}")
    expect(app.focus()["labels"] == had, f"the keyboard on {had}, not {app.focus()['labels']}")

    # With nothing open, the row the keyboard was on.
    app.click("Inicio", role="ListItem")
    app.scroll(LIST, 0.4)
    app.js("currentIndex = -1; forceActiveFocus(Qt.TabFocusReason)", **LIST)
    expect(app.js("currentIndex", **LIST) > 0, "a row in hand and nothing open")
    app.click("Buscar en la biblioteca", role="EditableText")
    app.type(app.js("currentItem.title", **LIST))
    app.click("Limpiar búsqueda", in_={"type": "LibraryList"})
    app.until("all of them again", lambda: app.js("model.search === '' && count > 20", **LIST))
    in_their_places("with nothing open and no search")


@flow("list-search")
def list_search(app):
    works = ("Akatsuki Signal", "Nagisa no Orchestra", "Hibari Station", "Umi no Mieru Zashiki")
    group, inside = "Hoshikuzu Ferry", "Segunda travesía"  # as the list names it, under its franchise
    searched_and_cleared(app, (*works, group))
    app.js("app.library.expandAll()")
    app.settle()
    searched_and_cleared(app, (group, inside, works[1]))


@flow("list-search-long", variant="many")
def list_search_long(app):
    # At its beginning, in the middle and at its end.
    titles = app.js("[0.01, 0.3, 0.6, 0.99].map(part => { let row = Math.floor(count * part);"
                    " while (!model.slugAt(row)) --row; return app.libraryAnime.titleOf(model.slugAt(row)) })", **LIST)  # fmt: skip
    searched_and_cleared(app, titles)


def strip_featured_backdrop(_run, profile):
    """The featured work has only a poster, with no wide backdrop."""
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute("UPDATE anime SET backdrop_url = '' WHERE slug = 'o'")
    db.close()


def unread_release_notes(_run, profile):
    """An upgrade from 0.7.1 with 1.0.0 release notes still unread."""
    (profile / "update-state.json").write_text(
        json.dumps({"schemaVersion": 1, "lastSeenReleaseVersion": "0.7.1"}),
        encoding="utf-8",
    )


def assert_offline_notice_above_featured(app, poster_only=False):
    top_bar = app.js("Tokens.topBarHeight")
    notice = app.find(type="OfflineNotice", in_=HOME)
    featured = app.find(type="FeaturedCard", in_=HOME)
    expect(notice and featured, f"both OfflineNotice and FeaturedCard on view: {notice}, {featured}")
    notice_box, featured_box = notice[0]["box"], featured[0]["box"]
    expect(notice_box[1] >= top_bar, f"OfflineNotice clear of top tabs ({top_bar}): {notice_box}")
    expect(
        notice_box[1] + notice_box[3] < featured_box[1],
        f"OfflineNotice strictly above FeaturedCard: notice={notice_box}, featured={featured_box}",
    )
    if poster_only:
        expect(app.js("pictured", type="FeaturedCard", in_=HOME), "poster shown beside title")
        gap = featured_box[1] - (notice_box[1] + notice_box[3])
        expect(12 <= gap <= 32, f"tight gap between notice and poster hero, not {gap}")
        expect(featured_box[3] >= 180, f"poster height whole in FeaturedCard, not {featured_box[3]}")


@flow("home-offline", variant="offline")
def home_offline(app):
    """When offline, the notice sits above the featured anime, clear of the top tabs."""
    assert_offline_notice_above_featured(app, poster_only=False)


@flow("home-poster-offline", variant="offline", prepare=strip_featured_backdrop)
def home_poster_offline(app):
    """Without a wide backdrop, the offline notice sits right above the poster hero with no blank void."""
    assert_offline_notice_above_featured(app, poster_only=True)


@flow("home-poster", prepare=strip_featured_backdrop)
def home_poster(app):
    """Without a wide backdrop, the poster hero starts right below the top bar, level with the agenda."""
    top_bar = app.js("Tokens.topBarHeight")
    featured = app.find(type="FeaturedCard", in_=HOME)
    expect(featured, "FeaturedCard on view")
    featured_box = featured[0]["box"]
    expect(app.js("pictured", type="FeaturedCard", in_=HOME), "poster shown beside title")
    expect(
        top_bar + 16 <= featured_box[1] <= top_bar + 32,
        f"poster hero tight below top bar ({top_bar}), not y={featured_box[1]}",
    )
    expect(featured_box[3] >= 180, f"poster height whole in FeaturedCard, not {featured_box[3]}")


def few_ready_home(_run, profile):
    """Only three works on disk: one featured and two in «Para ver» (WideTile)."""
    keep = ("o", "hoshikuzu-ferry-segunda-travesia", "inu-to-densha")
    with contextlib.closing(sqlite3.connect(profile / "library.sqlite3")) as db, db:
        db.execute(
            f"DELETE FROM episode_file WHERE slug NOT IN ({', '.join('?' * len(keep))})",
            keep,
        )


@flow("home-paraver")
def home_paraver(app):
    """«Para ver» uses vertical PosterCard with PlayDisc at rest, EdgeProgress, context menu, and
    series-level «Continuar ep. X» across Home, AnimePage, and Downloads."""
    # Featured hero (Ō: watched 1-8, ep 9 on disk at 0:00) says «Continuar ep. 9».
    expect(app.sees("Continuar ep. 9", role="Button", in_={"type": "FeaturedCard", "in": HOME}),
           "FeaturedCard button says Continuar ep. 9 for started series")

    ready = rows_of("Para ver")
    posters = app.find(type="PosterCard", in_=ready)
    episodes = app.find(type="EpisodeCard", in_=ready)
    expect(len(posters) >= 4 and not episodes,
           f"Para ver renders PosterCard only (got {len(posters)} PosterCard, {len(episodes)} EpisodeCard)")
    first_box = posters[0]["box"]
    expect(first_box[3] > first_box[2], f"vertical poster aspect ratio in Para ver, not {first_box}")
    expect(app.js("String(posterUrl) !== '' && quickAction === 'play' && quickAtRest === true",
                  type="PosterCard", in_=ready, nth=0),
           "PosterCard in Para ver has posterUrl, play quickAction, and quickAtRest")
    expect(app.js("quickName === 'Continuar ep. 10'", like="Hibari Station,", type="PosterCard", in_=ready),
           "started series in Para ver exposes Continuar ep. 10")
    expect(app.sees(type="PlayDisc", in_={"like": "Hibari Station,", "type": "PosterCard", "in": ready}),
           "centered PlayDisc visible at rest on Para ver PosterCard")
    expect(app.sees(type="EdgeProgress", in_={"like": "El cartógrafo", "type": "PosterCard", "in": ready}),
           "EdgeProgress visible on mid-episode card in Para ver")
    expect(app.js("brief !== ''", like="El cartógrafo", type="PosterCard", in_=ready),
           "mid-episode card in Para ver supplies brief caption fallback")

    # Right-click context menu preserves WorkMenu with «Continuar ep. 10».
    app.click(like="Hibari Station, Ep.", role="Button", in_=ready, right=True)
    expect(app.sees("Continuar ep. 10", role="MenuItem"), "WorkMenu offers Continuar ep. 10")
    app.key("Esc")

    # AnimePage: started series on next unwatched ep -> Continuar ep. 10; unstarted -> Ver ep. 1.
    app.anime("Hibari Station")
    expect(app.sees("Continuar ep. 10", role="Button"), "AnimePage primary button says Continuar ep. 10")
    app.anime("Inu to Densha")
    expect(app.sees("Ver ep. 1", role="Button"), "AnimePage primary button says Ver ep. 1 for unstarted series")

    # Downloads Completadas: started series -> Continuar ep. 8; unstarted -> Ver ep. 1; single movie -> Ver.
    app.page("Descargas")
    done = series_of("Completadas")
    expect(app.sees("Continuar ep. 8, Kuroshio Delivery", role="Button", in_=done),
           "Downloads row says Continuar ep. 8 for started series")
    expect(app.sees("Ver ep. 1, Inu to Densha", role="Button", in_=done),
           "Downloads row says Ver ep. 1 for unstarted series")
    expect(app.sees("Ver, Hoshikuzu Ferry: El último muelle", role="Button", in_=done),
           "Downloads row says Ver without episode number for single-episode movie")


@flow("home-few", prepare=few_ready_home)
def home_few(app):
    """With 1-2 items in «Para ver», WideTile uses poster: true, EdgeProgress, and series-level CTA."""
    expect(app.sees("Continuar ep. 9", role="Button", in_={"type": "FeaturedCard", "in": HOME}),
           "FeaturedCard says Continuar ep. 9")
    shelf_box = {"label": "Para ver", "type": "Shelf"}
    expect(app.js("tiled === true", **shelf_box), "Para ver switches to WideTile for 2 items")
    tiles = app.find(type="WideTile", in_=shelf_box)
    expect(len(tiles) == 2, f"two WideTiles in Para ver, not {len(tiles)}")
    for idx in range(2):
        expect(app.js("poster === true && String(pictureUrl) !== '' && quickAction === 'play'",
                      type="WideTile", in_=shelf_box, nth=idx),
               f"WideTile #{idx} uses poster: true and poster pictureUrl")
    expect(app.sees(type="EdgeProgress", in_={"like": "Hoshikuzu Ferry: Segunda travesía,", "type": "WideTile", "in": shelf_box}),
           "EdgeProgress visible on mid-episode WideTile")
    expect(app.sees("Continuar ep. 5, Hoshikuzu Ferry: Segunda travesía", role="Button", in_=shelf_box),
           "started WideTile button says Continuar ep. 5")
    expect(app.sees("Ver ep. 1, Inu to Densha", role="Button", in_=shelf_box),
           "unstarted WideTile button says Ver ep. 1")
    app.click(like="Inu to Densha,", type="WideTile", in_=shelf_box, right=True)
    expect(app.sees("Ver ep. 1", role="MenuItem"), "WideTile context menu opens with Ver ep. 1")
    app.key("Esc")


def verify_unread_changelog_clear(app, how, contrast=False):
    if contrast:
        app.send("contrast")
        expect(app.js("Tokens.reducedMotion") and app.js("Tokens.fast") == 0, "reduced motion active")
    gear = {"like": "Ajustes", "type": "ToolButton"}
    expect(app.js("app.updater.hasUnreadReleaseNotes"), "unread release notes on startup")
    expect(app.js("text", **gear) == "Ajustes · Novedades", "blue dot and tooltip on Settings gear")

    app.key("Ctrl+,")
    expect(app.sees("Acerca de, novedades sin leer", in_=rows_of("Categorías")), "blue dot on Acerca de")
    app.click("Acerca de, novedades sin leer", in_=rows_of("Categorías"))
    app.settle()
    expect(app.sees(name="aboutUnreadIndicator"), "unread beacon on Novedades row")
    expect(app.sees("Sin leer", in_={"name": "aboutReleaseNotesRow"}), "Sin leer label on Novedades row")

    app.click(like="Ver las novedades")
    app.settle()
    expect(app.js("changelog().opened"), "Novedades dialog opened")
    expect(app.js("app.updater.hasUnreadReleaseNotes"), "unread badge stays while reading")

    if how == "button":
        app.click(name="changelogCloseButton")
    elif how == "esc":
        app.key("Esc")
    elif how == "outside":
        app.step(at=[10, 10], ms=50)
        app.step(button="down", ms=20)
        app.step(button="up", ms=200)
        app.settle()

    app.until("unread release notes cleared", lambda: not app.js("app.updater.hasUnreadReleaseNotes"))
    expect(app.js("app.updater.unreadReleaseBadge") == "", "badge text cleared")
    expect(not app.sees(name="aboutUnreadIndicator"), "Novedades row unread beacon cleared")
    expect(not app.sees("Acerca de, novedades sin leer", in_=rows_of("Categorías")), "Acerca de dot cleared")
    expect(app.js("text", **gear) == "Ajustes (Ctrl+,)", "Settings gear dot cleared")
    persisted = json.loads((app.profile / "update-state.json").read_text(encoding="utf-8"))
    expect(
        persisted.get("lastSeenReleaseVersion") == "1.0.0",
        f"update-state.json persisted 1.0.0, not {persisted.get('lastSeenReleaseVersion')!r}",
    )


@flow("changelog-unread", prepare=unread_release_notes)
def changelog_unread(app):
    """Unread trail from Settings gear to Acerca de to Novedades clears completely on Cerrar."""
    verify_unread_changelog_clear(app, "button")


@flow("changelog-unread-esc", prepare=unread_release_notes)
def changelog_unread_esc(app):
    """Closing Novedades with Esc under contrast/reduced motion clears every unread indicator."""
    verify_unread_changelog_clear(app, "esc", contrast=True)


@flow("changelog-unread-outside", prepare=unread_release_notes)
def changelog_unread_outside(app):
    """Closing Novedades by clicking outside under contrast/reduced motion clears every indicator."""
    verify_unread_changelog_clear(app, "outside", contrast=True)


def catalog_return_download(_run, profile):
    """A non-library anime waiting in Descargas so opening it crosses into Catálogo."""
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


def open_mizu_from_downloads(app):
    app.page("Descargas")
    app.click(like="Mizu no Kioku,", role="Button", in_=series_of("A continuación"), right=True)
    app.choose("Ver ficha")
    app.until(
        "Mizu no Kioku opened from Descargas",
        lambda: app.sees("Mizu no Kioku", name="pageTitle") and app.js("tabs.currentIndex === 1"),
    )


@flow("catalog-return", prepare=catalog_return_download)
def catalog_return(app):
    """Opening a non-library anime from another tab shows [ < Origin | Ir al catálogo ], clicking
    Catálogo from another tab returns to the catalog grid, history traversal stays intact, and
    in-catalog browsing is preserved."""
    bar = {"name": "catalogBackBar"}

    # 1. Cross-tab from Descargas: dual bar visible, «Ir al catálogo» pops to the catalog grid.
    open_mizu_from_downloads(app)
    expect(app.js("catalogPage.depth === 2 && catalogPage.externalEntry"), "opened as cross-tab catalog anime")
    expect(app.sees("Volver a Descargas", role="Button", in_=bar), "left button returns to Descargas")
    expect(app.sees("Ir al catálogo", role="Button", in_=bar), "right button goes to the catalog grid")
    expect(not app.sees("Volver a Catálogo", role="Button"), "no redundant single Catálogo back link")
    app.press_again("Ir al catálogo", role="Button", in_=bar)
    if app.theme != "contrast":
        expect(app.js("catalogPage.busy"), "in-tab «Ir al catálogo» keeps animated pop transition")
    app.until(
        "on catalog grid",
        lambda: app.js("tabs.currentIndex === 1 && catalogPage.depth === 1 && !catalogPage.busy"),
    )
    expect(not app.js("catalogPage.externalEntry"), "externalEntry cleared on catalog home")
    expect(app.sees("Episodios recientes"), "catalog browse grid shown")
    grid_focus = app.focus()
    expect(
        grid_focus is not None
        and grid_focus["shown"]
        and grid_focus["role"] != "NoRole"
        and grid_focus["id"] != "CatalogPage.browse",
        f"mouse click on Ir al catálogo keeps valid focus on catalog grid: {grid_focus}",
    )

    # Alt+← restores the anime with its dual bar, externalEntry flag, and valid focus intact.
    app.key("Alt+Left")
    expect(app.sees("Mizu no Kioku", name="pageTitle"), "Alt+← returns to Mizu no Kioku")
    expect(app.js("catalogPage.depth === 2 && catalogPage.externalEntry"), "externalEntry restored by history")
    expect(
        app.sees("Volver a Descargas", role="Button", in_=bar)
        and app.sees("Ir al catálogo", role="Button", in_=bar),
        "dual bar restored on history back",
    )
    back_focus = app.focus()
    expect(
        back_focus is not None
        and back_focus["shown"]
        and back_focus["role"] != "NoRole"
        and back_focus["id"] != "CatalogPage.browse"
        and "Mizu no Kioku" in back_focus["labels"],
        f"Alt+← after mouse click on Ir al catálogo lands focus on Mizu no Kioku: {back_focus}",
    )

    # 2. Cross-tab from Horario: dual bar shows Horario + Ir al catálogo; both buttons work.
    app.page("Horario")
    app.click(like="Asagao no Rakugo, episodio", role="Button", in_={"name": "schedulePage"})
    app.until("Asagao opened from Horario", lambda: app.sees("Asagao no Rakugo", name="pageTitle"))
    expect(app.js("tabs.currentIndex === 1 && catalogPage.externalEntry"), "cross-tab from Horario")
    expect(
        app.sees("Volver a Horario", role="Button", in_=bar)
        and app.sees("Ir al catálogo", role="Button", in_=bar),
        "dual bar shows Horario and Ir al catálogo",
    )
    app.click("Volver a Horario", role="Button", in_=bar)
    expect(app.js("tabs.currentIndex === 2"), "left button returns to Horario")
    app.key("Alt+Right")
    expect(app.sees("Asagao no Rakugo", name="pageTitle") and app.js("catalogPage.externalEntry"), "Alt+→ restores it")
    app.click("Ir al catálogo", role="Button", in_=bar)
    app.until("grid from Horario cross-tab", lambda: app.js("catalogPage.depth === 1"))

    # 3. Smart re-entry: clicking Catálogo tab (or Ctrl+2) from another tab pops a cross-tab anime
    # immediately with zero crossfade frames of the discarded AnimePage.
    open_mizu_from_downloads(app)
    app.page("Descargas")
    expect(app.js("catalogPage.depth === 2 && catalogPage.externalEntry"), "cross-tab anime still open in background")
    app.press_again("Catálogo", role="PageTab")
    expect(
        app.js(
            "tabs.currentIndex === 1 && catalogPage.depth === 1 && !catalogPage.busy"
            " && catalogPage.currentItem.opacity === 1"
        ),
        "smart re-entry pops immediately without crossfade transition",
    )
    expect(
        all(not busy for busy in app.frames("catalogPage.busy", 8)),
        "zero crossfade frames after tab-switch smart re-entry",
    )
    app.settle()
    expect(not app.js("catalogPage.externalEntry") and app.sees("Episodios recientes"), "clean catalog grid on tab click")

    # Cross-tab Alt+→ from Descargas to Catálogo grid also skips the pop crossfade flash.
    app.key("Alt+Left")
    expect(
        app.js("tabs.currentIndex === 3 && catalogPage.depth === 2 && catalogPage.externalEntry"),
        "Alt+← returns to Descargas with cross-tab anime restored in background",
    )
    app.send("key", text="Alt+Right", quick=True)
    expect(
        app.js(
            "tabs.currentIndex === 1 && catalogPage.depth === 1 && !catalogPage.busy"
            " && catalogPage.currentItem.opacity === 1"
        ),
        "cross-tab Alt+→ from Descargas to Catálogo grid pops immediately with zero flash",
    )
    expect(
        all(not busy for busy in app.frames("catalogPage.busy", 8)),
        "zero crossfade frames after cross-tab Alt+→ to Catálogo grid",
    )
    app.settle()
    expect(not app.js("catalogPage.externalEntry") and app.sees("Episodios recientes"), "clean catalog grid on Alt+→")

    open_mizu_from_downloads(app)
    app.page("Biblioteca")
    app.send("key", text="Ctrl+2", quick=True)
    expect(
        app.js(
            "tabs.currentIndex === 1 && catalogPage.depth === 1 && !catalogPage.busy"
            " && catalogPage.currentItem.opacity === 1"
        ),
        "Ctrl+2 smart re-entry pops immediately without crossfade transition",
    )
    expect(
        all(not busy for busy in app.frames("catalogPage.busy", 8)),
        "zero crossfade frames after Ctrl+2 smart re-entry",
    )
    app.settle()
    expect(not app.js("catalogPage.externalEntry"), "Ctrl+2 clears cross-tab anime")

    # 4. History traversal (Alt+← / Alt+→) is NEVER overridden by smart re-entry.
    open_mizu_from_downloads(app)
    app.key("Alt+Left")
    expect(app.js("tabs.currentIndex === 3"), "Alt+← goes back to Descargas")
    app.key("Alt+Right")
    expect(
        app.js("tabs.currentIndex === 1 && catalogPage.depth === 2 && catalogPage.externalEntry")
        and app.sees("Mizu no Kioku", name="pageTitle"),
        "Alt+→ returns to Mizu no Kioku",
    )
    app.page("Descargas")  # leave Mizu open in Catálogo background
    app.key("Alt+Left")
    expect(
        app.js("tabs.currentIndex === 1 && catalogPage.depth === 2 && catalogPage.externalEntry")
        and app.sees("Mizu no Kioku", name="pageTitle"),
        "Alt+← from Descargas tab returns to Mizu no Kioku without smart re-entry popping it",
    )

    # 5. In-catalog browsing keeps single «< Catálogo» and is preserved across tab switches.
    app.click("Ir al catálogo", role="Button", in_=bar)
    app.until("back on catalog grid", lambda: app.js("catalogPage.depth === 1"))
    app.click("Asagao no Rakugo", role="Button", nth=0)
    app.until("Asagao opened from catalog grid", lambda: app.sees("Asagao no Rakugo", name="pageTitle"))
    expect(app.js("catalogPage.depth === 2 && !catalogPage.externalEntry"), "in-catalog entry marked false")
    expect(app.sees("Volver a Catálogo", role="Button"), "single < Catálogo back link for in-catalog browsing")
    expect(not app.sees("Ir al catálogo", role="Button") and not app.sees(**bar), "no dual bar when origin is Catálogo")

    # In-tab Alt+← back to the catalog grid keeps its animated pop transition.
    app.send("key", text="Alt+Left", quick=True)
    if app.theme != "contrast":
        expect(app.js("catalogPage.busy"), "in-tab Alt+← to Catálogo grid keeps animated pop transition")
    app.until("in-tab Alt+← settled on catalog grid", lambda: app.js("catalogPage.depth === 1 && !catalogPage.busy"))
    app.key("Alt+Right")
    app.until("Alt+→ returns to Asagao", lambda: app.sees("Asagao no Rakugo", name="pageTitle"))

    app.page("Descargas")
    app.page("Catálogo")
    expect(
        app.js("tabs.currentIndex === 1 && catalogPage.depth === 2 && !catalogPage.externalEntry")
        and app.sees("Asagao no Rakugo", name="pageTitle"),
        "in-catalog anime preserved after glancing at Descargas",
    )
    expect(
        app.sees("Volver a Descargas", role="Button", in_=bar)
        and app.sees("Ir al catálogo", role="Button", in_=bar),
        "returning from Descargas keeps truthful < Descargas alongside Ir al catálogo",
    )
    # Re-clicking the active Catálogo tab still pops to the grid.
    app.page("Catálogo")
    app.until("re-clicking active Catálogo tab pops to grid", lambda: app.js("catalogPage.depth === 1"))

    # 6. Related anime navigation preserves whether browsing started in Catálogo or from outside.
    app.click("Asagao no Rakugo", role="Button", nth=0)
    app.until("in-catalog Asagao", lambda: app.sees("Asagao no Rakugo", name="pageTitle"))
    app.js("page.openAnime('shio-no-machi-baseball')", **rows_of("Episodios"))
    app.until("related anime in catalog", lambda: app.sees("Shio no Machi Baseball", name="pageTitle"))
    expect(app.js("!catalogPage.externalEntry"), "related anime from in-catalog stays non-external")
    expect(
        app.sees("Volver a Asagao no Rakugo", role="Button", in_=bar)
        and app.sees("Ir al catálogo", role="Button", in_=bar),
        "related anime in catalog shows previous anime + Ir al catálogo",
    )
    app.page("Descargas")
    app.page("Catálogo")
    expect(app.sees("Shio no Machi Baseball", name="pageTitle"), "related in-catalog anime preserved on tab return")

    open_mizu_from_downloads(app)
    app.js("page.openAnime('shio-no-machi-baseball')", **rows_of("Episodios"))
    app.until("related from cross-tab", lambda: app.sees("Shio no Machi Baseball", name="pageTitle"))
    expect(app.js("catalogPage.externalEntry"), "related anime from cross-tab stays external")
    app.page("Descargas")
    app.page("Catálogo")
    app.until("cross-tab related anime pops on tab re-entry", lambda: app.js("catalogPage.depth === 1"))

    # 7. Ctrl+K from another tab marks external; from inside Catálogo grid stays non-external.
    app.page("Biblioteca")
    app.key("Ctrl+K")
    app.type("mizu no kioku")
    answered(app, "Ctrl+K from Biblioteca")
    app.key("Return")
    app.until("Mizu from Ctrl+K", lambda: app.sees("Mizu no Kioku", name="pageTitle"))
    expect(app.js("catalogPage.externalEntry"), "Ctrl+K from Biblioteca is cross-tab")
    expect(
        app.sees("Volver a Inicio", role="Button", in_=bar)
        and app.sees("Ir al catálogo", role="Button", in_=bar),
        "dual bar shows Inicio + Ir al catálogo",
    )
    app.page("Biblioteca")
    app.page("Catálogo")
    app.until("Ctrl+K cross-tab pops on re-entry", lambda: app.js("catalogPage.depth === 1"))

    app.key("Ctrl+K")
    app.type("mizu no kioku")
    answered(app, "Ctrl+K from Catálogo")
    app.key("Return")
    app.until("Mizu from Ctrl+K inside Catálogo", lambda: app.sees("Mizu no Kioku", name="pageTitle"))
    expect(app.js("!catalogPage.externalEntry"), "Ctrl+K on Catálogo grid stays non-external")
    expect(app.sees("Volver a Catálogo", role="Button") and not app.sees(**bar), "single < Catálogo from grid Ctrl+K")

    # 8. Library anime opened from Descargas stays on Biblioteca with single BackLink.
    app.page("Descargas")
    app.click(like="Tatami to Uchūsen,", role="Button", in_=series_of("A continuación"), right=True)
    app.choose("Ver ficha")
    app.until("library anime opened", lambda: app.sees("Tatami to Uchūsen", name="pageTitle"))
    expect(app.js("tabs.currentIndex === 0"), "library anime opens in Biblioteca")
    expect(app.sees("Volver a Descargas", role="Button") and not app.sees("Ir al catálogo"), "single BackLink in Library")


@flow("catalog-return-layout", prepare=catalog_return_download)
def catalog_return_layout(app):
    """At minimum width (820x700), the dual back bar elides long origin names cleanly without
    overflowing AnimeHero, keeps «Ir al catálogo» uncut, and maintains keyboard Tab order."""
    long_title = "El cartógrafo de las islas que nadie recuerda y la brújula que señala siempre a las mareas"
    bar = {"name": "catalogBackBar"}
    app.js("window.width = 820; window.height = 700")
    app.settle()

    # Open a library anime with a very long title, then cross into Catálogo.
    app.anime(long_title)
    app.anime("Mizu no Kioku")
    app.until("Mizu with long origin", lambda: app.sees("Mizu no Kioku", name="pageTitle") and app.sees(**bar))

    hero_box = app.find(type="AnimeHero")[0]["box"]
    bar_box = app.find(**bar)[0]["box"]
    origin_box = app.find(f"Volver a {long_title}", role="Button", in_=bar)[0]["box"]
    catalog_box = app.find("Ir al catálogo", role="Button", in_=bar)[0]["box"]
    poster_box = app.find(type="Picture", in_={"type": "AnimeHero"})[0]["box"]

    expect(bar_box[0] >= hero_box[0] - 1, f"bar left aligned with hero: bar={bar_box}, hero={hero_box}")
    expect(
        bar_box[0] + bar_box[2] <= hero_box[0] + hero_box[2] + 1,
        f"bar stays inside narrow hero width: bar={bar_box}, hero={hero_box}",
    )
    expect(
        origin_box[0] + origin_box[2] <= catalog_box[0] + 1,
        f"origin and catalog buttons do not overlap: origin={origin_box}, catalog={catalog_box}",
    )
    expect(
        bar_box[1] + bar_box[3] <= poster_box[1] + 1,
        f"bar stays clear above poster: bar={bar_box}, poster={poster_box}",
    )
    expect(origin_box[2] <= 341, f"long origin capped cleanly at 340px, not {origin_box[2]}")
    expect(
        not app.js("contentItem.cut", label="Ir al catálogo", role="Button", in_=bar),
        "«Ir al catálogo» text stays uncut at 820x700",
    )

    # Keyboard Tab order: <origin> -> Ir al catálogo -> pageTitle, and Return on Ir al catálogo pops cleanly.
    app.js("forceActiveFocus(Qt.TabFocusReason)", label=f"Volver a {long_title}", role="Button", in_=bar)
    first = app.focus()
    expect(f"Volver a {long_title}" in first["labels"] and first["framed"], f"origin focused and framed: {first}")
    app.key("Tab")
    second = app.focus()
    expect("Ir al catálogo" in second["labels"] and second["framed"], f"Tab goes to Ir al catálogo: {second}")
    app.key("Tab")
    third = app.focus()
    expect("Mizu no Kioku" in third["labels"] and third["framed"], f"Tab goes to page title next: {third}")
    app.key("Shift+Tab")
    expect("Ir al catálogo" in app.focus()["labels"], "Shift+Tab returns to Ir al catálogo")
    app.key("Return")
    app.until(
        "Return on Ir al catálogo opens catalog grid",
        lambda: app.js("catalogPage.depth === 1 && !catalogPage.busy"),
    )
    after = app.focus()
    expect(
        after is not None
        and after["shown"]
        and after["framed"]
        and after["role"] != "NoRole"
        and after["id"] != "CatalogPage.browse",
        f"visible framed interactive control holds focus after Return on Ir al catálogo: {after}",
    )

    # Alt+← back to Mizu no Kioku after Return on Ir al catálogo restores framed focus on a real control.
    app.key("Alt+Left")
    app.until(
        "Alt+← after Return restores Mizu no Kioku",
        lambda: app.sees("Mizu no Kioku", name="pageTitle") and app.js("catalogPage.depth === 2 && !catalogPage.busy"),
    )
    returned = app.focus()
    expect(
        returned is not None
        and returned["shown"]
        and returned["framed"]
        and returned["role"] != "NoRole"
        and returned["id"] != "CatalogPage.browse"
        and "Mizu no Kioku" in returned["labels"],
        f"Alt+← after Return on Ir al catálogo focuses framed Mizu no Kioku control, not hidden browse: {returned}",
    )

    # Mouse click on Ir al catálogo -> Alt+← also lands cleanly with valid focus (never CatalogPage.browse).
    app.click("Ir al catálogo", role="Button", in_=bar)
    app.until(
        "mouse click on Ir al catálogo opens catalog grid",
        lambda: app.js("catalogPage.depth === 1 && !catalogPage.busy"),
    )
    after_click = app.focus()
    expect(
        after_click is not None
        and after_click["shown"]
        and after_click["role"] != "NoRole"
        and after_click["id"] != "CatalogPage.browse",
        f"mouse click on Ir al catálogo keeps valid focus on grid: {after_click}",
    )
    app.key("Alt+Left")
    app.until(
        "Alt+← after mouse click restores Mizu no Kioku",
        lambda: app.sees("Mizu no Kioku", name="pageTitle") and app.js("catalogPage.depth === 2 && !catalogPage.busy"),
    )
    returned_mouse = app.focus()
    expect(
        returned_mouse is not None
        and returned_mouse["shown"]
        and returned_mouse["role"] != "NoRole"
        and returned_mouse["id"] != "CatalogPage.browse"
        and "Mizu no Kioku" in returned_mouse["labels"],
        f"Alt+← after mouse click on Ir al catálogo restores valid focus on Mizu no Kioku: {returned_mouse}",
    )
    app.key("Tab")
    tabbed = app.focus()
    expect(
        tabbed is not None
        and tabbed["shown"]
        and tabbed["framed"]
        and tabbed["role"] != "NoRole"
        and tabbed["id"] != "CatalogPage.browse",
        f"Tab after mouse click -> Alt+← moves cleanly onto framed control: {tabbed}",
    )


@flow("hero-copy-poster")
def hero_copy_poster(app):
    """AnimeHero and FranchisePage show balanced posters with >= 20 px clearance under the back
    control and a discreet copyTitleButton beside the last title line that works by pointer and
    keyboard without overflowing its container."""
    long_title = "El cartógrafo de las islas que nadie recuerda y la brújula que señala siempre a las mareas"
    long_franchise_title = "Archivo completo de las islas que nadie recuerda y la brújula que señala siempre a las mareas"
    copy_btn = {"name": "copyTitleButton"}

    def hide_toast():
        if app.sees(type="Toast"):
            app.js("hide()", type="Toast")

    def expect_box_size(box, width, height, label):
        expect(
            abs(box[2] - width) <= 1 and abs(box[3] - height) <= 1,
            f"{label} size {width}x{height}, not {box[2]:.1f}x{box[3]:.1f}",
        )

    def expect_copy_inside(container_box, label):
        found = app.find(**copy_btn)
        expect(len(found) == 1 and found[0]["shown"], f"{label} copyTitleButton shown, not {found}")
        box = found[0]["box"]
        expect_box_size(box, 32, 32, f"{label} copyTitleButton")
        expect(
            box[0] >= container_box[0] - 1 and box[0] + box[2] <= container_box[0] + container_box[2] + 1,
            f"{label} copyTitleButton stays inside container: btn={box}, container={container_box}",
        )
        return box

    # 1. AnimePage roomy (1366x768) — 1-line title, poster 196x278, >= 20 px clearance, click copy.
    app.js("window.width = 1366; window.height = 768")
    app.settle()
    app.anime("Hoshikuzu Ferry")
    hero_box = app.find(type="AnimeHero")[0]["box"]
    poster_box = app.find(type="Picture", in_={"type": "AnimeHero"})[0]["box"]
    back_box = app.find(type="BackLink", in_={"type": "AnimeHero"})[0]["box"]
    expect_box_size(poster_box, 196, 278, "roomy AnimePage poster")
    clearance = poster_box[1] - (back_box[1] + back_box[3])
    expect(clearance >= 19.5, f"AnimePage back clearance >= 20 px, got {clearance:.1f}")
    btn_box = expect_copy_inside(hero_box, "roomy AnimePage 1-line")
    title_box = app.find(name="pageTitle")[0]["box"]
    expect(btn_box[0] > title_box[0], f"copyTitleButton right of title: btn={btn_box}, title={title_box}")
    expect(not app.js("copiedJustNow", type="AnimeHero"), "copiedJustNow starts false")

    app.click(**copy_btn)
    app.until("toast confirms title copied", lambda: app.sees("Título copiado", type="Toast"))
    expect(app.send("clipboard") == "Hoshikuzu Ferry", f"clipboard has exact title, not {app.send('clipboard')!r}")
    expect(app.js("copiedJustNow", type="AnimeHero"), "copiedJustNow turns true on click")
    expect(
        "e73e" in str(app.js("icon.source", **copy_btn)),
        f"icon switches to check on copy, not {app.js('icon.source', **copy_btn)}",
    )
    expect(
        abs(app.js("opacity", **copy_btn) - 1.0) < 0.02,
        f"copy button full opacity while copied, not {app.js('opacity', **copy_btn)}",
    )

    # 2. Navigating to another anime resets copiedJustNow immediately; 2-line elided title + keyboard activation.
    app.anime(long_title)
    expect(not app.js("copiedJustNow", type="AnimeHero"), "slug change resets copiedJustNow immediately")
    expect(
        "e8c8" in str(app.js("icon.source", **copy_btn)),
        f"icon returns to copy on slug change, not {app.js('icon.source', **copy_btn)}",
    )
    long_hero_box = app.find(type="AnimeHero")[0]["box"]
    long_title_box = app.find(name="pageTitle")[0]["box"]
    long_btn_box = expect_copy_inside(long_hero_box, "roomy AnimePage 2-line")
    expect(
        long_btn_box[1] > long_title_box[1] + 20,
        f"2-line title places copyTitleButton on line 2: btn={long_btn_box}, title={long_title_box}",
    )
    app.js("forceActiveFocus(Qt.TabFocusReason)", name="pageTitle")
    app.key("Tab")
    focused = app.focus()
    expect(
        focused is not None and focused["name"] == "copyTitleButton" and focused["framed"],
        f"Tab from pageTitle focuses framed copyTitleButton, not {focused}",
    )
    hide_toast()
    app.key("Return")
    app.until("Return on copyTitleButton shows toast", lambda: app.sees("Título copiado", type="Toast"))
    expect(
        app.send("clipboard") == long_title,
        f"keyboard copy copies full untruncated title, not {app.send('clipboard')!r}",
    )
    expect(app.js("copiedJustNow", type="AnimeHero"), "keyboard copy activates copiedJustNow")
    app.key("Tab")
    after_copy = app.focus()
    expect(
        after_copy is not None and after_copy["shown"] and after_copy["name"] != "copyTitleButton",
        f"Tab moves cleanly past copyTitleButton to next hero control, not {after_copy}",
    )
    # «⋯» menu still keeps «Copiar título».
    app.click("Más opciones")
    expect(app.sees("Copiar título", role="MenuItem"), "AnimeActions overflow menu still keeps Copiar título")
    app.key("Esc")

    # 3. Catalog dual back bar at roomy 1366x768 keeps >= 20 px clearance above 196x278 poster.
    app.anime("Mizu no Kioku")
    app.until(
        "catalog anime with dual back bar",
        lambda: app.sees("Mizu no Kioku", name="pageTitle") and app.sees(name="catalogBackBar"),
    )
    bar_box = app.find(name="catalogBackBar")[0]["box"]
    cat_poster_box = app.find(type="Picture", in_={"type": "AnimeHero"})[0]["box"]
    expect_box_size(cat_poster_box, 196, 278, "roomy Catalog AnimePage poster")
    bar_clearance = cat_poster_box[1] - (bar_box[1] + bar_box[3])
    expect(bar_clearance >= 19.5, f"catalogBackBar clearance >= 20 px, got {bar_clearance:.1f}")
    expect_copy_inside(app.find(type="AnimeHero")[0]["box"], "Catalog AnimePage")

    # 4. Narrow AnimePage (820x700) — compact poster 120x170, >= 20 px clearance, no overflow on 2-line title.
    app.page("Biblioteca")
    app.js("window.width = 820; window.height = 700")
    app.settle()
    app.anime(long_title)
    narrow_hero_box = app.find(type="AnimeHero")[0]["box"]
    narrow_poster_box = app.find(type="Picture", in_={"type": "AnimeHero"})[0]["box"]
    narrow_back_box = app.find(type="BackLink", in_={"type": "AnimeHero"})[0]["box"]
    expect_box_size(narrow_poster_box, 120, 170, "narrow AnimePage poster")
    narrow_clearance = narrow_poster_box[1] - (narrow_back_box[1] + narrow_back_box[3])
    expect(narrow_clearance >= 19.5, f"narrow AnimePage back clearance >= 20 px, got {narrow_clearance:.1f}")
    expect_copy_inside(narrow_hero_box, "narrow AnimePage 2-line")

    # 5. FranchisePage roomy (1366x768) — poster 164x233, >= 20 px clearance, pointer & keyboard copy + reset.
    app.js("window.width = 1366; window.height = 768")
    app.settle()
    app.scroll(rows_of("Biblioteca"), 0)
    app.click("Hoshikuzu Ferry", role="ListItem")
    app.until("Hoshikuzu Ferry franchise opened", lambda: app.sees("Hoshikuzu Ferry", name="pageTitle"))
    fr_head = {"name": "franchiseHead"}
    fr_head_box = app.find(**fr_head)[0]["box"]
    fr_poster_box = app.find(type="Picture", in_=fr_head)[0]["box"]
    fr_back_box = app.find(type="BackLink", in_=fr_head)[0]["box"]
    expect_box_size(fr_poster_box, 164, 233, "roomy FranchisePage poster")
    fr_clearance = fr_poster_box[1] - (fr_back_box[1] + fr_back_box[3])
    expect(fr_clearance >= 19.5, f"roomy FranchisePage back clearance >= 20 px, got {fr_clearance:.1f}")
    expect_copy_inside(fr_head_box, "roomy FranchisePage")

    hide_toast()
    app.click(**copy_btn)
    app.until("FranchisePage copy shows toast", lambda: app.sees("Título copiado", type="Toast"))
    expect(app.send("clipboard") == "Hoshikuzu Ferry", f"franchise clipboard mismatch: {app.send('clipboard')!r}")
    expect(app.js("copiedJustNow", **fr_head), "FranchisePage copiedJustNow turns true")

    # Switching franchise resets copiedJustNow immediately; keyboard activation copies new franchise title.
    app.scroll(rows_of("Biblioteca"), 0.4)
    app.click("Minatogawa Rowing", role="ListItem")
    app.until("Minatogawa Rowing franchise opened", lambda: app.sees("Minatogawa Rowing", name="pageTitle"))
    expect(not app.js("copiedJustNow", **fr_head), "franchise change resets copiedJustNow immediately")
    hide_toast()
    app.js("forceActiveFocus(Qt.TabFocusReason)", name="pageTitle")
    app.key("Tab")
    fr_focused = app.focus()
    expect(
        fr_focused is not None and fr_focused["name"] == "copyTitleButton" and fr_focused["framed"],
        f"Tab from FranchisePage title focuses framed copyTitleButton, not {fr_focused}",
    )
    app.key("Space")
    app.until("Space on FranchisePage copyTitleButton shows toast", lambda: app.sees("Título copiado", type="Toast"))
    expect(app.send("clipboard") == "Minatogawa Rowing", f"keyboard franchise clipboard: {app.send('clipboard')!r}")
    app.key("Tab")
    fr_next = app.focus()
    expect(
        fr_next is not None and fr_next["shown"] and fr_next["name"] != "copyTitleButton",
        f"Tab past FranchisePage copyTitleButton moves cleanly, not {fr_next}",
    )
    # FranchiseMenu «⋯» still keeps «Copiar título».
    app.click("Más opciones")
    expect(app.sees("Copiar título", role="MenuItem"), "FranchiseMenu still keeps Copiar título")
    app.key("Esc")

    # 6. FranchisePage narrow (820x700) — compact poster 112x159, >= 20 px clearance, no overflow on 2-line title.
    app.long_franchise(long_franchise_title)
    app.js("window.width = 820; window.height = 700")
    app.settle()
    app.scroll(rows_of("Biblioteca"), 0)
    app.click(long_franchise_title, role="ListItem")
    app.until("long franchise opened", lambda: app.sees(long_franchise_title, name="pageTitle"))
    fr_narrow_head = app.find(**fr_head)[0]["box"]
    fr_narrow_poster = app.find(type="Picture", in_=fr_head)[0]["box"]
    fr_narrow_back = app.find(type="BackLink", in_=fr_head)[0]["box"]
    expect_box_size(fr_narrow_poster, 112, 159, "narrow FranchisePage poster")
    fr_narrow_clearance = fr_narrow_poster[1] - (fr_narrow_back[1] + fr_narrow_back[3])
    expect(fr_narrow_clearance >= 19.5, f"narrow FranchisePage back clearance >= 20 px, got {fr_narrow_clearance:.1f}")
    fr_long_btn = expect_copy_inside(fr_narrow_head, "narrow FranchisePage 2-line")
    fr_long_title = app.find(name="pageTitle")[0]["box"]
    expect(
        fr_long_btn[1] > fr_long_title[1] + 15,
        f"narrow 2-line franchise places copyTitleButton on line 2: btn={fr_long_btn}, title={fr_long_title}",
    )
    hide_toast()
    app.click(**copy_btn)
    app.until("long franchise copy shows toast", lambda: app.sees("Título copiado", type="Toast"))
    expect(app.send("clipboard") == long_franchise_title, f"long franchise clipboard: {app.send('clipboard')!r}")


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
