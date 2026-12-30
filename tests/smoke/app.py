"""AnimeHub with its hidden window, driven from here: src/app/smoke_driver.h answers."""

import contextlib
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from itertools import pairwise
from math import dist
from pathlib import Path

from fixture import slugify

WINDOWS = sys.platform == "win32"


class Failure(Exception):
    pass


def environment(exe, scale):
    """A run's own environment: nothing of this machine's language, zone or scale leaks in."""
    env = {
        **os.environ,
        "TZ": "UTC0",
        "LC_ALL": "C.UTF-8",
        "QT_ENABLE_HIGHDPI_SCALING": "0",
        "QT_SCALE_FACTOR": f"{scale:g}",
        "QT_QPA_PLATFORM": "windows" if WINDOWS else "xcb",
        "QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES": "1",
        # Qt's caches of shaders and QML go to the installed app's folder: neither is written.
        "QSG_RHI_DISABLE_DISK_CACHE": "1",
        "QML_DISK_CACHE": "aot",
    }
    for name in ("API_URL", "ANILIST_CLIENT_ID", "ANILIST_URL"):
        env.pop(f"ANIMEHUB_{name}", None)
    if WINDOWS:
        cache = (exe.parent / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
        found = re.search(r"^Qt6_DIR:PATH=(.+)/lib/cmake/Qt6$", cache, re.M)
        if not found:
            raise SystemExit(f"No Qt in {exe.parent / 'CMakeCache.txt'}")
        env["PATH"] = f"{Path(found[1]) / 'bin'};{env['PATH']}"
    else:
        env["LP_NUM_THREADS"] = "2"  # Mesa draws in software, one app per job
        # mpv reads the user's configuration on Linux: this one shows nothing and is silent.
        silent = exe.parent / "smoke-bin"
        silent.mkdir(exist_ok=True)
        wrapper = silent / "mpv"
        if not wrapper.exists() and (mpv := shutil.which("mpv")):
            draft = silent / f"mpv.{os.getpid()}.{id(env)}"
            draft.write_text(f'#!/bin/sh\nexec {mpv} --vo=null --ao=null "$@"\n')
            draft.chmod(0o755)
            draft.replace(wrapper)
        env["PATH"] = f"{silent}:{env['PATH']}"
    return env


def start(exe, profile, size, scale, api, now, *options, extra=None):
    """The app with its window hidden and its clock still; what it says goes to app.log."""
    command = [
        str(exe), "--data-dir", str(profile), "--api-base-url", api, "--smoke-hidden-native",
        "--smoke-clock", now, "--smoke-size", size, *options,
    ]  # fmt: skip
    log = open(profile / "app.log", "w+", encoding="utf-8", errors="replace")
    process = subprocess.Popen(
        command,
        env=environment(exe, scale) | (extra or {}),
        stdin=subprocess.DEVNULL,
        stdout=log,
        stderr=subprocess.STDOUT,
        creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS if WINDOWS else 0,
    )
    return process, log


THEMES = ("dark", "light", "contrast")  # the last: the system's high contrast, and no motion


def theme_options(theme):
    return ["--smoke-theme", "light" if theme == "light" else "dark"]


class App:
    def __init__(self, exe, profile, size, scale, api, now, servers=None, transfers=False,
                 theme="dark", extra=None):  # fmt: skip
        self.socket, self.again = None, False
        self.listener = socket.create_server(("127.0.0.1", 0))  # open: it may start again
        self.theme, self.exe = theme, exe
        options = ["--smoke-driver", str(self.listener.getsockname()[1]), *theme_options(theme)]
        if servers:
            options += ["--smoke-servers", servers]
        if transfers:
            options.append("--enable-profile-transfers")
        self.process, self.log = start(exe, profile, size, scale, api, now, *options, extra=extra)
        try:
            self._listen()
        except BaseException:
            self.close()
            raise

    def _listen(self, alone=False):
        self.socket = self._accept(alone)
        self.answers = self.socket.makefile("r", encoding="utf-8")
        if self.theme == "contrast":
            self.send("contrast")
        self.settle()

    def _accept(self, alone=False):
        self.listener.settimeout(0.5)
        for _ in range(240):
            try:
                connection, _ = self.listener.accept()
                connection.settimeout(120)
                return connection
            except TimeoutError:
                if self.process.poll() is not None and not alone:
                    raise Failure(f"the app left with {self.process.returncode}: {self.output()}")
        raise Failure(f"the app never started\n{self.output()[-2000:]}")

    def restarts(self):
        """The app is closing to start again by itself: the one that comes answers from here on."""
        with contextlib.suppress(OSError):
            self.answers.read()  # up to its end
        self.socket.close()
        self.process.wait(30)
        self.again = True
        self._listen(alone=True)

    def output(self):
        self.log.flush()
        self.log.seek(0)
        return self.log.read()

    def wrong(self):
        """What the interface said it could not do; a picture the server does not have is not it."""
        return sorted({
            line for line in self.output().splitlines()
            if re.search(r"\.qml:\d+|QQuick|QQml|qt\.q(ml|uick)", line)
            and "Error transferring" not in line
        })  # fmt: skip

    def close(self):
        self.listener.close()
        if self.socket:
            with contextlib.suppress(OSError):
                self.socket.shutdown(socket.SHUT_WR if self.again else socket.SHUT_RDWR)
                if self.again:  # no child of this one: its end is the end of what it says
                    self.answers.read()
            self.socket.close()
        try:
            self.process.wait(15)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.log.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def send(self, command, **fields):
        request = {"do": command, **{k: v for k, v in fields.items() if v is not None}}
        try:
            self.socket.sendall(json.dumps(request).encode() + b"\n")
            line = self.answers.readline()
        except OSError as error:
            raise Failure(f"no answer to {request}: {error}\n{self.output()[-2000:]}") from None
        if not line:
            raise Failure(f"the app left at {request}\n{self.output()[-2000:]}")
        answer = json.loads(line)
        if "error" in answer:
            raise Failure(f"{answer['error']}  <- {json.dumps(request, ensure_ascii=False)}")
        return answer["ok"]

    # What a person does. The selector's fields are those of Driver::find().
    def click(self, label=None, right=False, held=None, **on):
        """`held`: with Ctrl or Shift."""
        self.send("click", on=selector(label, on), button="right" if right else None, **{"with": held})

    def press_again(self, label=None, **on):
        """Another press before what the last one moved has come to rest."""
        self.send("click", on=selector(label, on), quick=True)

    def wheel(self, label=None, x=0, y=0, shift=False, **on):
        """120 a notch, less from a touchpad; below 0, forwards. It does not wait."""
        self.send("wheel", on=selector(label, on), x=x, y=y, shift=shift)

    def frames(self, code, count=40, **on):
        """What the JavaScript is worth in each of the next frames, 16 ms apart."""
        return self.send("frames", js=code, on=on or None, count=count)

    def hover(self, label=None, **on):
        self.send("hover", on=selector(label, on))

    def step(self, at=None, button=None, ms=10, file=None, held=None):
        """The pointer to a place of the window, down or up there, and a frame `ms` later: to see
        what moves while it moves."""
        self.send("step", at=at, button=button, ms=ms, file=file and str(file), **{"with": held})

    def glide(self, *places, speed):
        """The pointer along those places of the window, as a hand does at so many pixels a second."""
        for (x, y), (to_x, to_y) in pairwise(places):
            steps = max(1, round(dist((x, y), (to_x, to_y)) * 100 / speed))
            for i in range(1, steps + 1):
                self.step(at=[x + (to_x - x) * i / steps, y + (to_y - y) * i / steps])

    def press(self, label=None, across=0.5, held=None, **on):
        """A press where a thing is, so far across it, for whoever answers there: click() refuses what
        has something over it, though that lets the press through."""
        x, y, width, height = next(one["box"] for one in self.find(label, **on) if one["shown"])
        at = [x + width * across, y + height / 2]
        self.step(at=at, ms=200)
        self.step(button="down", held=held)
        self.step(button="up", held=held)
        self.settle()

    def drag(self, label=None, by=0, **on):
        """Takes a thing and lets it go `by` pixels further down, or up."""
        self.send("drag", on=selector(label, on), by=by)

    def page(self, name):
        """One of the tabs above: Biblioteca, Catálogo, Horario or Descargas."""
        self.click(name, role="PageTab")

    def choose(self, entry):
        """An entry of the menu that is open."""
        self.click(entry, role="MenuItem")

    def anime(self, title):
        """The page of a work of the library, as a notification opens it."""
        self.js(f"window.openAnime('{slugify(title)}')")
        self.settle()

    def long_franchise(self, title):
        """One with two dozen works, which none of the library's has: its page scrolls in any window."""
        self.js(f"app.library.createFranchise('{title}', app.library.allWorks().slice(0, 24))")
        self.settle()

    def first_files(self):
        """What «Buscar tus episodios…» of the first steps does once the folder is chosen."""
        folder = (self.profile / "Anime de antes").as_uri()
        self.js(f"Array.from(data).find(each => each.search).search('{folder}')", type="FirstSteps")
        self.until("what they are", lambda: self.sees("Añadir 3 episodios"))

    def key(self, *keys):
        for key in keys:
            self.send("key", text=key)

    def type(self, text):
        self.send("type", text=text)

    # What a person sees.
    def find(self, label=None, **on):
        return self.send("find", on=selector(label, on))

    def sees(self, label=None, **on):
        return bool(self.find(label, **on))

    def focus(self):
        return self.send("focus")

    def scroll(self, view, to=1.0):
        """The view of a page, by its selector, as the wheel would, to a part of its length: 1 is
        the end."""
        go = f"contentY = originY + Math.max(0, contentHeight - height) * {to}; "
        # Twice: how long a list is gets known on the way.
        self.js(f"movementStarted(); {go}{go}movementEnded()", **view)
        self.settle()

    # JavaScript in the scope of the window, or of the object `on` finds.
    def js(self, code, **on):
        return self.send("eval", js=code, on=on or None)

    def wait(self, code, seconds=10, **on):
        return self.send("wait", js=code, on=on or None, ms=int(seconds * 1000))

    def until(self, what, test, seconds=30):
        """Waits for what does not come at once: a file, a transfer, the player, an answer."""
        deadline = time.monotonic() + seconds
        said = []  # what the app says of it is gone long before the end
        self.settle()
        while not test():
            notice = self.js("typeof toast !== 'undefined' && toast.visible ? toast.text : ''")
            if notice and notice not in said:
                said.append(notice)
            if time.monotonic() > deadline:
                raise Failure(f"it never happened in {seconds} s: {what}\n"
                              f"notices: {said}\n{self.output()[-1500:]}")  # fmt: skip
            time.sleep(0.1)
            self.settle()

    def settle(self):
        self.send("settle")


def rows_of(name):
    """For `in_`: the list or the grid with that name."""
    return {"label": name, "list": True}


def selector(label, on):
    if "in_" in on:
        on["in"] = on.pop("in_")
    return {"label": label, **on} if label else on
