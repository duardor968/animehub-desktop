#!/usr/bin/env python3
"""Walks and photographs the whole interface of a Debug build, on Windows and Linux, with the
synthetic library of tests/smoke. No network, no window on the screen, no installed library.

  python scripts/smoke.py capture --out after --before before   # captures and sheet.html
  python scripts/smoke.py --theme light capture --out light     # dark (default), light, contrast
  python scripts/smoke.py flows [--repeat 10]                   # what each page must do
"""

import argparse
import contextlib
import os
import shutil
import subprocess
import sys
import tempfile
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests" / "smoke"))
sys.dont_write_bytecode = True

import fixture  # noqa: E402
import flows  # noqa: E402
import scenes  # noqa: E402
import sheet  # noqa: E402
from app import THEMES, WINDOWS, App, Failure, start, theme_options  # noqa: E402
from server import Server  # noqa: E402

# Physical pixels and scale. The window is laid out in the size divided by the scale.
SIZES = ["820x700", "1366x768", "1920x1080@150"]
MAX_JOBS = 12


class Stand:
    """What every run needs: the build, the server, a display and a place for the profiles."""

    def __init__(self, exe, theme):
        self.exe, self.theme = exe, theme
        self.server = Server()
        self.libraries = {}
        self.display = None

    def __enter__(self):
        if WINDOWS:
            import ctypes

            # As scripts/run.ps1: a missing DLL or a crash is an exit code, never a box.
            ctypes.windll.kernel32.SetErrorMode(0x8003)
        elif not os.environ.get("DISPLAY"):
            read, write = os.pipe()
            self.display = subprocess.Popen(
                ["Xvfb", "-displayfd", str(write), "-screen", "0", "1920x1200x24"],
                pass_fds=[write],
                stderr=subprocess.DEVNULL,
            )
            os.close(write)
            with os.fdopen(read) as line:
                os.environ["DISPLAY"] = f":{line.readline().strip()}"
        self.folder = self._folder()
        self.template = self.folder / "template"
        self.template.mkdir()
        with App(self.exe, self.template, "820x700", 1, "http://127.0.0.1:9/api/v1/", self.now()):
            pass
        return self

    def __exit__(self, *_):
        self.server.close()
        if self.display:
            self.display.terminate()
            self.display.wait()
        shutil.rmtree(self.folder, ignore_errors=True)

    @staticmethod
    def _folder():
        """The same place in every run, because Ajustes shows it; another if it is taken. On a disk:
        /tmp may be in memory, and AnimeHub does not offer to download there."""
        temporary = Path(tempfile.gettempdir() if WINDOWS else "/var/tmp").resolve()
        for number in range(1, 100):
            folder = temporary / f"animehub-smoke-{number}"
            with contextlib.suppress(FileExistsError):
                folder.mkdir()
                return folder
            if time.time() - folder.stat().st_mtime > 3600:  # left behind by a killed run
                shutil.rmtree(folder, ignore_errors=True)
                with contextlib.suppress(FileExistsError):
                    folder.mkdir()
                    return folder
        raise SystemExit("No free folder for the profiles.")

    def library(self, count=None, queue=False):
        if (count, queue) not in self.libraries:
            self.libraries[count, queue] = fixture.Library(count, queue)
        return self.libraries[count, queue]

    def now(self):
        return fixture.iso(self.library().now)

    def profile(self, name, variant="full", transfers=False, settings=None, prepare=None):
        """A folder of its own for the app: its path, its run in the server and the API it asks.
        `variant` is full, empty, one, many, queue, offline or errors; `prepare(run, profile)` arranges
        the network and the files before the app starts."""
        library = self.library({"one": 1, "many": 1000, "queue": 300}.get(variant), variant == "queue")
        run = self.server.run(name, library)
        run.broken = variant == "errors"
        profile = self.folder / name
        if variant == "empty":
            shutil.copytree(self.template, profile)
            fixture.write_settings(profile, settings or {})
        else:
            fixture.write_profile(
                self.template, profile, library, run.answers,
                downloads=not transfers, settings=settings,
            )
        api = run.api
        if variant == "offline":
            api = "http://127.0.0.1:9/api/v1/"  # the discard port: nobody listens
            fixture.cache_answer(
                profile, api, "schedule", run.answers.get("schedule", {}),
                library.now - fixture.timedelta(hours=20),
            )
        if prepare:
            prepare(run, profile)
        return profile, run, api

    @contextlib.contextmanager
    def app(self, name, size, transfers=False, **needs):
        """The app on a profile of its own, driven from here."""
        profile, run, api = self.profile(name, transfers=transfers, **needs)
        pixels, _, percent = size.partition("@")
        scale = int(percent or 100) / 100
        window = "x".join(str(round(int(side) / scale)) for side in pixels.split("x"))
        with App(self.exe, profile, window, scale, api, self.now(), run.base, transfers, self.theme,
                 run.environment) as app:
            app.run, app.profile = run, profile
            yield app
            if wrong := app.wrong():
                raise Failure("the interface complains:\n" + "\n".join(wrong))

    def app_flow(self, name, flow, shot, **needs):
        """A flow of the app's own, whole; returns what went wrong, if anything did."""
        profile, _, api = self.profile(name, **needs)
        size = "1100x720"
        Path(f"{shot}.log").unlink(missing_ok=True)  # the app adds to what an earlier run left
        process, log = start(
            self.exe, profile, size, 1, api, self.now(),
            "--smoke-flow", flow, "--smoke-screenshot", str(shot), *theme_options(self.theme),
        )  # fmt: skip
        with log:
            try:
                code = process.wait(100)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                code = "nothing in 100 s"
        said = Path(f"{shot}.log").read_text(encoding="utf-8", errors="replace")
        if code == 0 and "Flow PASS" in said and "Flow FAIL" not in said:
            return None
        return f"it left with {code}\n{said[-2000:]}"


def in_parallel(jobs, work, count):
    """Runs work(*job) for every job and returns what each gave, in order."""
    with ThreadPoolExecutor(count) as pool:
        return [each.result() for each in [pool.submit(work, *job) for job in jobs]]


def capture(stand, options):
    out = options.out.resolve()
    for folder in (*options.sizes, "failed"):
        shutil.rmtree(out / folder, ignore_errors=True)
    popups, changed, problems = {}, [], []

    def walk(size, group):
        shots = scenes.Shots(
            out / size, options.only, options.before and options.before / size
        )
        try:
            for app in scenes.walk(stand, size, group, shots):
                for name, opened in app.send("popups").items():
                    popups[name] = popups.get(name, False) or opened
        except Failure as failure:
            problems.append(f"{size} {group.__name__} after {shots.last}: {failure}")
        except Exception:  # of the walk itself: the other ones go on
            problems.append(f"{size} {group.__name__} after {shots.last}: {traceback.format_exc()}")
        changed.extend(shots.changed)
        return shots.taken

    groups = [g for g in scenes.GROUPS if not options.only or scenes.wanted(g, options.only)]
    taken = in_parallel(
        [
            (size, group)
            for group in groups
            for size in (options.sizes[-1:] if group.once else options.sizes)
        ],
        walk,
        options.jobs,
    )
    print(f"{sum(taken)} captures in {out}")
    closed = sorted(name for name, opened in popups.items() if not opened)
    if closed and not options.only:
        print("Without a capture: " + ", ".join(closed))
    page, summary = sheet.write(out, options.before, options.sizes, options.only, changed)
    print(f"{page}: {summary}")
    for problem in problems:
        print("FAIL " + problem)
    return not problems


def run_flows(stand, options):
    out = options.out.resolve()

    def walk(name, turn):
        started = time.monotonic()
        problem = flows.run(stand, name, f"{name}-{turn}", out)
        took = time.monotonic() - started
        print(f"{'FAIL' if problem else 'PASS'} {name} {turn} ({took:.1f} s)", flush=True)
        if problem:
            print(problem, flush=True)
        return not problem

    results = in_parallel(
        [(name, turn) for turn in range(1, options.repeat + 1) for name in options.only or flows.FLOWS],
        walk,
        options.jobs,
    )
    print(f"{sum(results)} of {len(results)} flows pass")
    return all(results)


def main():
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace")
    preset = "windows-debug/AnimeHub.exe" if WINDOWS else "linux-debug/animehub"
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--exe", type=Path, default=ROOT / "out/build" / preset)
    parser.add_argument("--jobs", type=int, default=min(MAX_JOBS, max(2, (os.cpu_count() or 4) // 2)))
    parser.add_argument("--theme", choices=THEMES, default="dark")
    commands = parser.add_subparsers(dest="command", required=True)
    taking = commands.add_parser("capture", help="photograph every page, dialog, menu and state")
    taking.add_argument("--out", type=Path)
    taking.add_argument("--before", type=Path, help="earlier captures to compare with")
    taking.add_argument("--sizes", nargs="+", default=SIZES, help="WxH or WxH@percent")
    taking.add_argument("--only", nargs="+", help="names of captures or their beginnings")
    walking = commands.add_parser("flows", help="use each page and check what happens")
    walking.add_argument("--out", type=Path)
    walking.add_argument("--repeat", type=int, default=1)
    walking.add_argument("--only", nargs="+", choices=list(flows.FLOWS))
    options = parser.parse_args()
    if not options.exe.is_file():
        raise SystemExit(f"No Debug build in {options.exe}")
    if not options.out:  # one folder per look: two of them can run at once
        folder = "captures" if options.command == "capture" else "flows"
        look = "" if options.theme == THEMES[0] else f"-{options.theme}"
        options.out = ROOT / "out/smoke" / (folder + look)
    if options.command == "capture" and options.before:
        options.before = options.before.resolve()
        if not options.before.is_dir() or options.before == options.out.resolve():
            raise SystemExit(f"No earlier captures in {options.before}, or the new ones go there")
    if options.command == "flows":  # they look at what happens, not at how it is drawn
        os.environ["QT_QUICK_BACKEND"] = "software"  # several times faster without a GPU
    started = time.monotonic()
    with Stand(options.exe.resolve(), options.theme) as stand:
        good = (capture if options.command == "capture" else run_flows)(stand, options)
    print(f"{time.monotonic() - started:.0f} s")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
