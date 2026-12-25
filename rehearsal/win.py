"""Walks the update of the published 0.7.1 to the packages of this branch, as a person does it."""
import ctypes, hashlib, json, os, pathlib, shutil, sqlite3, subprocess, sys, time, traceback, winreg
import uiautomation as ui
from PIL import ImageGrab
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import library
from server import Net, HOSTS

ctypes.windll.shcore.SetProcessDpiAwareness(2)
OLD, NEW, OUT = (pathlib.Path(p).resolve() for p in ("old", "new", "evidence")); OUT.mkdir(exist_ok=True)
LOCAL = pathlib.Path(os.environ["LOCALAPPDATA"]); DATA = LOCAL / "AnimeHub"; APP = LOCAL / "Programs" / "AnimeHub"
VIDEOS = pathlib.Path(os.environ["USERPROFILE"]) / "Videos" / "Anime"
UNINSTALL = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\{D47C98AF-073F-4E55-A850-C8AACADF48F6}_is1"
NAME = sys.argv[1]; T0 = time.time(); table = []

def say(*a):
    line = f"[{time.time() - T0:6.1f}] " + " ".join(map(str, a)); print(line, flush=True)
    with open(OUT / f"{NAME}.log", "a", encoding="utf-8") as f: f.write(line + "\n")
def step(name, ok, detail=""):
    table.append((name, ok)); say("OK  " if ok else "FAIL", name, detail); return ok
def shot(name): ImageGrab.grab().save(OUT / f"{NAME}-{name}.png")
def run(*a, **k): return subprocess.run([str(x) for x in a], capture_output=True, text=True, **k)
def pids(name="AnimeHub.exe"):
    return [int(l.split('","')[1]) for l in run("tasklist", "/fo", "csv", "/nh", "/fi", f"imagename eq {name}").stdout.splitlines() if l.startswith('"')]
def wait(what, seconds, every=0.3):
    end = time.time() + seconds
    while time.time() < end:
        try:
            if v := what(): return v
        except Exception: pass
        time.sleep(every)
    return None
def reg(path, name=""):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path) as k: return winreg.QueryValueEx(k, name)[0]
    except OSError: return None

def window():
    w = ui.WindowControl(searchDepth=1, SubName="AnimeHub", ClassNameRegex="Qt.*")
    return w if w.Exists(0, 0) else None
def nodes():
    w = window()
    if not w: return []
    return [(c, c.Name or "", c.ControlTypeName) for c, _ in ui.WalkControl(w, maxDepth=40)]
def find(text, kind=None, exact=False, last=False):
    for c, n, k in reversed(nodes()) if last else nodes():
        if (n == text if exact else text.lower() in n.lower()) and (not kind or kind in k):
            r = c.BoundingRectangle
            if r.width() > 0 and r.height() > 0: return c
def click(text, seconds=20, kind="Button", exact=False, last=False):
    c = wait(lambda: find(text, kind, exact, last), seconds)
    if not c: tree("missing-" + text); raise AssertionError(f"no «{text}» on screen")
    r = c.BoundingRectangle; say("click", c.Name); ui.Click(r.xcenter(), r.ycenter(), waitTime=0.4)
def tree(name):
    name = "".join(ch if ch.isalnum() else "-" for ch in name)
    (OUT / f"{NAME}-{name}.tree.txt").write_text("\n".join(f"{k} {n}" for _, n, k in nodes() if n), encoding="utf-8"); shot(name)
def texts(): return [n for _, n, _ in nodes() if n]

def install(setup, *more):
    code = run(setup, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", f"/LOG={OUT / (NAME + '-' + setup.stem + '.log')}", *more).returncode
    step(f"install {setup.name}", code == 0, f"exit {code}")
def launch(app, *args, env=None):
    p = subprocess.Popen([str(app / "AnimeHub.exe"), *args], cwd=app, stderr=open(OUT / f"{NAME}-stderr.log", "ab"), env={**os.environ, "QT_FORCE_STDERR_LOGGING": "1", **(env or {})})
    return p
def leave(app, seconds=30):
    run(app / "AnimeHub.exe", "--quit"); ok = bool(wait(lambda: not pids(), seconds))
    if not ok: say("still running", pids()); [run("taskkill", "/f", "/pid", p) for p in pids()]
    return ok
def version(app):
    m = app / "installed-manifest.json"
    return json.loads(m.read_text(encoding="utf-8")).get("version") if m.exists() else None
def verify(app, assets_version):
    """The folder against its own manifest, and what is there that the manifest does not know."""
    m = json.loads((app / "installed-manifest.json").read_text(encoding="utf-8")); files = m["files"]
    if isinstance(files, list): files = {f.get("path") or f.get("relativePath"): f for f in files}
    bad = [p for p, f in files.items() if not (app / p).exists() or hashlib.sha256((app / p).read_bytes()).hexdigest() != f["sha256"]]
    extra = [p.relative_to(app).as_posix() for p in app.rglob("*") if p.is_file() and p.relative_to(app).as_posix() not in files]
    step(f"folder is {assets_version}", m["version"] == assets_version and not bad, f"manifest {m['version']}, {len(files)} files, wrong {bad[:5]}, others {extra[:12]}")

def prepare(kind):
    if kind == "setup": install(OLD / "AnimeHub-0.7.1-setup.exe", "/TASKS=desktopicon,startup"); app = APP
    else:
        app = pathlib.Path(os.environ.get("PORTABLE", "portable")).resolve() / "AnimeHub"
        run(r"C:\Windows\System32\tar.exe", "-xf", OLD / "AnimeHub-0.7.1-win64.zip", "-C", str(app.parent.mkdir(parents=True, exist_ok=True) or app.parent))
    launch(app)
    step("0.7.1 opens", bool(wait(window, 60))); time.sleep(6); shot("071-empty"); leave(app)
    library.seed(DATA, VIDEOS)
    return app
def before():
    d = library.dump(DATA / "library.sqlite3"); d["ini"] = (DATA / "settings.ini").read_text(encoding="utf-8"); return d
def ini(text):
    out, section = {}, ""
    for l in text.splitlines():
        if l.startswith("["): section = l.strip("[]")
        elif "=" in l: k, v = l.split("=", 1); out[f"{section}/{k}"] = v
    return out
def after(a, name="after"):
    b = before(); text = library.compare(a, b); x, y = ini(a["ini"]), ini(b["ini"])
    text += "\nsettings: " + ("; ".join(f"{k}: {x.get(k)!r} -> {y.get(k)!r}" for k in sorted(x.keys() | y.keys()) if x.get(k) != y.get(k)) or "the same")
    (OUT / f"{NAME}-{name}-compare.txt").write_text(text, encoding="utf-8"); say("COMPARE", name + "\n" + text); return b

def offer(net):
    """From the window to a version ready to apply."""
    pill = wait(lambda: find("Nueva versión 1.0.0", "Button"), 60)
    step("0.7.1 finds the 1.0", bool(pill)); shot("offered")
    if not pill: tree("no-pill"); raise AssertionError("not offered")
    click("Nueva versión 1.0.0"); time.sleep(1.5)
    click("Novedades de la versión 1.0.0"); time.sleep(1.5); tree("notes")
    seen = " ".join(texts()); step("the notes of the 1.0 are shown", "Cambios en AnimeHub 1.0.0" in seen and "Apariencia" in seen)
    click("Novedades de la versión 1.0.0"); time.sleep(.6)
def download(net, seconds=180):
    click("Descargar", exact=True)
    ok = bool(wait(lambda: find("Actualizar y reiniciar", "Button"), seconds)); shot("ready")
    pack = next(NEW.glob("*.ahpack")); got = net.sent.get(pack.name, 0)
    step("downloaded by difference", ok, f"{got / 1e6:.1f} MB sent of a pack of {pack.stat().st_size / 1e6:.1f} MB; full {sum(1 for l in net.log if pack.name in l)} requests"); return ok
def apply(app, seconds=60):
    start = time.time(); click("Actualizar y reiniciar"); time.sleep(.8)
    if c := find("Más tarde", "Button"): tree("confirm"); click("Actualizar y reiniciar", last=True)
    ok = bool(wait(lambda: version(app) == "1.0.0" and not (app / ".update/journal.json").exists() and window() and pids(), seconds, .1))
    step("the 1.0 opens by itself", ok, f"{time.time() - start:.1f} s from the click to healthy"); return ok

def look(app, a, name="after"):
    time.sleep(6); tree("100-first")
    seen = " ".join(texts()); step("the first start tells what is new", "Novedades" in seen or "1.0.0" in seen, [t for t in texts() if "1.0" in t or "Novedades" in t][:6])
    return after(a, name)

def services(kind, app):
    lnk = lambda p: run("powershell", "-NoProfile", "-Command", f"(New-Object -ComObject WScript.Shell).CreateShortcut('{p}').TargetPath").stdout.strip()
    start = pathlib.Path(os.environ["APPDATA"]) / r"Microsoft\Windows\Start Menu\Programs\AnimeHub.lnk"
    desk = pathlib.Path(run("powershell", "-NoProfile", "-Command", "[Environment]::GetFolderPath('Desktop')").stdout.strip()) / "AnimeHub.lnk"
    exe = str(app / "AnimeHub.exe").lower()
    if kind == "setup":
        step("shortcuts", start.exists() and desk.exists() and lnk(start).lower() == exe and lnk(desk).lower() == exe, f"{lnk(start)} | {lnk(desk)}")
        step("starts with Windows", (reg(r"Software\Microsoft\Windows\CurrentVersion\Run", "AnimeHub") or "").lower() == f'"{exe}" --tray', reg(r"Software\Microsoft\Windows\CurrentVersion\Run", "AnimeHub"))
        step("Windows lists the version", reg(UNINSTALL, "DisplayVersion") == "1.0.0", f"{reg(UNINSTALL, 'DisplayName')} {reg(UNINSTALL, 'DisplayVersion')}")
        step("notices signed up", bool(reg(r"Software\Classes\AppUserModelId\io.github.duardor968.AnimeHub", "DisplayName")), reg(r"Software\Classes\CLSID\{88A5F9B7-87F6-4A36-A79C-7C3AA886F64E}\LocalServer32"))
def copies():
    names = sorted(p.name for p in DATA.iterdir() if p.is_file()); say("data folder", names, "| backups", sorted(str(p.relative_to(DATA)) for p in DATA.rglob("*") if "backup" in str(p).lower())[:8])
    bak = DATA / "library.sqlite3.pre-update-0.7.1.bak"
    step("copy of the library before", bak.exists() and library.dump(bak)["schema"] == 9, f"{[n for n in names if n.endswith('.bak')]}"); return bak

def straight(kind, net):
    app = prepare(kind); a = before(); launch(app); offer(net); download(net)
    if kind == "setup": a = before()
    apply(app); b = look(app, a); verify(app, "1.0.0"); copies(); services(kind, app)
    second = launch(app); time.sleep(4); step("a second start shows the same window", second.poll() is not None and len(pids()) == 1, f"{len(pids())} running"); shot("second")
    step("the 1.0 closes", leave(app)); launch(app, "--tray"); time.sleep(8); step("the 1.0 starts in the tray", bool(pids()) and not window(), pids()); shot("tray"); leave(app)
    launch(app); wait(window, 30); time.sleep(4); tree("100-second-start"); leave(app); after(b, "second-start")
    if kind == "setup":
        # Back to 0.7.1, with its own installer and the copy of the library.
        for tag, restore in (("back-without-copy", False), ("back-with-copy", True)):
            if not restore:
                code = run(OLD / "AnimeHub-0.7.1-setup.exe", "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART").returncode; step("the old installer does not go over the 1.0", code != 0 and version(app) == "1.0.0", f"exit {code}")
                run(app / "unins000.exe", "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"); wait(lambda: not app.exists(), 30); install(OLD / "AnimeHub-0.7.1-setup.exe", "/TASKS=desktopicon,startup")
            else:
                for p in DATA.glob("library.sqlite3*"):
                    if p.name in ("library.sqlite3", "library.sqlite3-wal", "library.sqlite3-shm"): p.unlink()
                shutil.copy(DATA / "library.sqlite3.pre-update-0.7.1.bak", DATA / "library.sqlite3"); shutil.copy(DATA / "settings.ini.pre-update-0.7.1.bak", DATA / "settings.ini")
            launch(app); time.sleep(10); tree(tag); say(tag, "windows", [w.Name for w in ui.GetRootControl().GetChildren()], "running", pids())
            if restore: step("back to 0.7.1 with the copy", bool(window()) and version(app) == "0.7.1"); after(a, "back")
            [run("taskkill", "/f", "/pid", p) for p in pids()]; time.sleep(1)
        # Forward again by the installer, over the window open, and out.
        launch(app); wait(window, 30); time.sleep(3); c = before(); install(next(NEW.glob("*-setup.exe"))); verify(app, "1.0.0"); say("running after the installer", pids())
        launch(app); wait(window, 40); time.sleep(5); tree("after-setup"); after(c, "by-setup"); services(kind, app); leave(app)
        code = run(app / "unins000.exe", "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART").returncode; wait(lambda: not app.exists(), 30)
        step("uninstalls", code == 0 and not app.exists() and DATA.exists(), f"left {[str(p) for p in app.rglob('*')][:10] if app.exists() else 'nothing'}; class {reg(r'Software\Classes\CLSID\{88A5F9B7-87F6-4A36-A79C-7C3AA886F64E}\LocalServer32')}")

def uninstall_after_inapp(net):
    app = prepare("setup"); launch(app); offer(net); download(net); apply(app); time.sleep(3); leave(app)
    code = run(app / "unins000.exe", "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART").returncode; wait(lambda: not app.exists(), 30)
    step("uninstalls what the app updated", code == 0 and not app.exists(), f"left {[str(p.relative_to(app)) for p in app.rglob('*')][:20] if app.exists() else 'nothing'}")
    step("no notices left signed up", not reg(r"Software\Classes\CLSID\{88A5F9B7-87F6-4A36-A79C-7C3AA886F64E}\LocalServer32"), reg(r"Software\Classes\CLSID\{88A5F9B7-87F6-4A36-A79C-7C3AA886F64E}\LocalServer32"))

def network(net):
    app = prepare("setup"); a = before(); launch(app); offer(net); net.cut_after = 2_000_000
    click("Descargar", exact=True); time.sleep(12); tree("cut"); say("while cut", [t for t in texts() if "ersi" in t or "ctualiz" in t or "error" in t.lower() or "red" in t.lower()][:10])
    step("a cut download leaves 0.7.1 whole", version(app) == "0.7.1" and bool(find("Reintentar", "Button")))
    net.cut_after = None; click("Reintentar"); ok = download(net); a = before(); apply(app); look(app, a); verify(app, "1.0.0"); leave(app)

def running(net):
    """Updating with a download on its way, and another window asked for meanwhile."""
    app = prepare("setup")
    text = (DATA / "settings.ini").read_text().replace("queueRunning=false", "queueRunning=true").replace("scheduleMode=1", "scheduleMode=0"); (DATA / "settings.ini").write_text(text)
    db = sqlite3.connect(DATA / "library.sqlite3"); db.execute("UPDATE download SET state='queued', bytes_done=0, bytes_total=0 WHERE slug='obra-020'"); db.commit(); db.close()
    launch(app); offer(net); download(net)
    moving = lambda: [r for r in library.dump(DATA / "library.sqlite3")["tables"]["download"] if r["state"] == "downloading"]
    step("a download is running", bool(wait(moving, 30)), [(r["slug"], r["bytes_done"]) for r in moving()])
    parts = lambda: sorted((p.name, p.stat().st_size) for p in VIDEOS.rglob("*") if p.is_file() and p.stat().st_size > 5000)
    say("files", parts()); a = before(); click("Actualizar y reiniciar"); time.sleep(1); tree("confirm")
    step("asks before stopping it", bool(find("Más tarde", "Button"))); say([t for t in texts() if "descarga" in t.lower()][:5]); click("Actualizar y reiniciar", last=True); second = launch(app)
    ok = bool(wait(lambda: version(app) == "1.0.0" and not (app / ".update/journal.json").exists() and window(), 60)); step("the 1.0 opens by itself, with a second start meanwhile", ok, f"{len(pids())} running, version {version(app)}, rollback {(app / '.update/rollback.json').exists()}")
    log = len(net.log); time.sleep(12); tree("100-first"); say("files", parts()); b = after(a); step("the library is whole", b["integrity"] == "ok" and b["schema"] == 12)
    say("network after", [l for l in net.log[log:] if "pixeldrain" in l][:6]); net.video_rate = None
    done = wait(lambda: [r for r in library.dump(DATA / "library.sqlite3")["tables"]["download"] if r["slug"] == "obra-020" and r["state"] == "completed"], 90)
    step("the download goes on and ends in the 1.0", bool(done)); say("files", parts()); shot("downloads"); verify(app, "1.0.0"); leave(app)

def twice(net):
    """AnimeHub opened again from its icon while the update is applied, at different moments."""
    app = prepare("setup"); launch(app); offer(net); download(net); a = before(); moment = float(os.environ.get("MOMENT", "0.5")); click("Actualizar y reiniciar"); time.sleep(moment); launch(app)
    ok = bool(wait(lambda: version(app) == "1.0.0" and not (app / ".update/journal.json").exists() and window(), 60)); step(f"the 1.0 opens with a second start at {moment} s", ok, f"{len(pids())} running, version {version(app)}, rollback {(app / '.update/rollback.json').exists()}")
    time.sleep(8); tree("twice"); b = after(a); step("the library is whole", b["integrity"] == "ok" and b["schema"] == 12); step("one AnimeHub open", len(pids()) == 1, pids()); verify(app, "1.0.0"); leave(app)

def cut(net):
    """The power goes in the middle of the change: the helper dies between two files."""
    app = prepare("setup"); a = before(); launch(app); offer(net); download(net); a = before(); click("Actualizar y reiniciar")
    journal = app / ".update/journal.json"; bak = app / ".update/backup"
    seen = wait(lambda: journal.exists() and bak.exists() and sum(1 for p in bak.rglob("*") if p.is_file()) >= 3, 30, 0)
    for n in ("AnimeHubUpdater-run.exe", "AnimeHub.exe", "aria2c.exe"): run("taskkill", "/f", "/im", n)
    say("cut", bool(seen), "in backup", sorted(p.relative_to(bak).as_posix() for p in bak.rglob("*") if p.is_file())[:40] if bak.exists() else "none", "exe there", (app / "AnimeHub.exe").exists(), "manifest", version(app), "journal", journal.read_text() if journal.exists() else None)
    launch(app); step("starts after the cut", bool(wait(window, 40))); time.sleep(8); tree("after-cut"); after(a, "after-cut")
    if version(app) != "1.0.0":
        offer(net); download(net); apply(app); time.sleep(4)
    verify(app, "1.0.0"); after(a); leave(app)

def late(net):
    """The power goes once AnimeHub.exe is the new one and the old files are still going away."""
    app = prepare("setup"); launch(app); offer(net); download(net); a = before(); click("Actualizar y reiniciar"); bak = app / ".update/backup"
    seen = wait(lambda: (bak / "AnimeHub.exe").exists() and (app / "AnimeHub.exe").exists(), 40, 0)
    for n in ("AnimeHubUpdater-run.exe", "AnimeHub.exe"): run("taskkill", "/f", "/im", n)
    say("cut", bool(seen), "old files left", sum(1 for p in app.rglob("*") if p.is_file() and "FluentWinUI3" in str(p)), "manifest", version(app), "journal", (app / ".update/journal.json").exists())
    launch(app); step("the 1.0 opens after the cut", bool(wait(window, 40))); time.sleep(8); tree("late"); after(a, "late"); say([t for t in texts() if "1.0.0" in t or "0.7.1" in t][:5], "Windows lists", reg(UNINSTALL, "DisplayVersion"), "manifest", version(app))
    click("Ajustes"); time.sleep(1); click("Acerca de", kind=None); time.sleep(1); tree("late-about"); say([t for t in texts() if "ersi" in t or "al día" in t][:6]); shot("late-about"); leave(app)
    install(next(NEW.glob("*-setup.exe"))); verify(app, "1.0.0"); step("Windows lists the version", reg(UNINSTALL, "DisplayVersion") == "1.0.0"); launch(app); step("opens after the installer", bool(wait(window, 40))); time.sleep(3); leave(app)

def mpv(net):
    """With a video open in AnimeHub's mpv."""
    app = prepare("setup"); launch(app); offer(net); download(net); a = before(); video = subprocess.Popen([str(app / "engines/mpv/mpv.exe"), "--idle=yes", "--force-window=yes", "--no-config", "--geometry=200x120-0-60"]); time.sleep(3)
    apply(app); step("the video stays open", video.poll() is None); look(app, a); verify(app, "1.0.0"); say("pending", [str(p) for p in (app / ".update").rglob("*")][:8]); video.kill(); leave(app)

def held(net):
    """An antivirus holding a file: a moment, then for good."""
    k = ctypes.windll.kernel32; k.CreateFileW.restype = ctypes.c_void_p
    hold = lambda p: k.CreateFileW(str(p), 0x80000000, 1, None, 3, 0, None)
    app = prepare("setup"); launch(app); offer(net); download(net); a = before()
    h = hold(app / "engines/mpv-profile/mpv.conf") if (app / "engines/mpv-profile/mpv.conf").exists() else hold(app / "AnimeHubUpdater.exe")
    click("Actualizar y reiniciar"); back = wait(lambda: (app / ".update/rollback.json").exists() or (version(app) == "0.7.1" and not (app / ".update/plan.json").exists() and window()), 90)
    time.sleep(6); tree("held"); say([t for t in texts() if "restaur" in t or "No se pudo" in t]); step("a file held for good goes back to 0.7.1, open and whole", bool(window()) and version(app) == "0.7.1"); verify(app, "0.7.1"); after(a, "held")
    k.CloseHandle(ctypes.c_void_p(h)); say("free")
    click("Ajustes"); time.sleep(1); click("Acerca de", kind=None); time.sleep(1); click("Buscar actualizaciones"); wait(lambda: find("Descargar", "Button", True), 30); tree("again")
    download(net); a = before(); h = hold(app / "AnimeHubUpdater.exe"); click("Actualizar y reiniciar"); time.sleep(2.2); k.CloseHandle(ctypes.c_void_p(h))
    ok = bool(wait(lambda: version(app) == "1.0.0" and not (app / ".update/journal.json").exists() and window(), 60)); step("a file held a moment does not stop it", ok); look(app, a); verify(app, "1.0.0"); leave(app)

def denied(net):
    """A folder that cannot be written, and one without room."""
    app = prepare("setup"); launch(app); offer(net)
    who = os.environ["USERNAME"]; say(run("icacls", app, "/deny", f"{who}:(OI)(CI)(WD,AD,DC,DE)").stdout.strip()[-200:]); a = before()
    click("Descargar", exact=True); time.sleep(10); tree("denied"); say([t for t in texts() if "pudo" in t or "ermis" in t or "carpeta" in t][:6]); step("without permission it says so and stays", bool(find("Reintentar", "Button")) and version(app) == "0.7.1")
    run("icacls", app, "/remove:d", who, "/t"); say("allowed again")
    free = shutil.disk_usage(app).free; ball = pathlib.Path("C:/ball.bin"); say("free", free, run("fsutil", "file", "createnew", ball, free - 3_000_000).stdout.strip())
    click("Reintentar"); wait(lambda: find("Descargar", "Button", True), 20); click("Descargar", exact=True); time.sleep(15); tree("full"); say("free", shutil.disk_usage(app).free, [t for t in texts() if "pudo" in t or "espacio" in t.lower()][:6])
    step("without room it says so and stays", bool(find("Reintentar", "Button")) and version(app) == "0.7.1"); ball.unlink(missing_ok=True)
    click("Reintentar"); wait(lambda: find("Descargar", "Button", True), 20); download(net); a = before(); apply(app); look(app, a); verify(app, "1.0.0"); leave(app)

def full(net):
    """Room for the download but not for the copy of the library or the change."""
    app = prepare("setup"); launch(app); offer(net); download(net); a = before(); free = shutil.disk_usage(app).free; ball = pathlib.Path("C:/ball.bin")
    run("fsutil", "file", "createnew", ball, free - 200_000); say("free", shutil.disk_usage(app).free); click("Actualizar y reiniciar"); time.sleep(25); tree("full-apply"); say("version", version(app), "running", pids(), "free", shutil.disk_usage(app).free, [t for t in texts() if "pudo" in t or "espacio" in t.lower()][:6])
    ball.unlink(missing_ok=True); step("whole after a full disk", bool(window())); verify(app, version(app)); say("integrity", library.dump(DATA / "library.sqlite3")["schema"])
    if version(app) == "0.7.1": step("the library is whole", library.dump(DATA / "library.sqlite3")["integrity"] == "ok"); after(a, "full")
    leave(app)

import re
notes = (pathlib.Path(__file__).resolve().parent.parent / "docs/novedades/1.0.0.md").read_text(encoding="utf-8")
folder = pathlib.Path("tls").resolve(); folder.mkdir(exist_ok=True)
net = Net(folder, NEW, notes)
run("certutil", "-addstore", "Root", folder / "ca.crt")
with open(r"C:\Windows\System32\drivers\etc\hosts", "a") as f: f.write("\n" + "\n".join(f"127.0.0.1 {h}" for h in HOSTS) + "\n")
run("ipconfig", "/flushdns")
walks = {"setup": lambda: straight("setup", net), "portable": lambda: straight("portable", net), "uninstall": lambda: uninstall_after_inapp(net), "network": lambda: network(net), "running": lambda: running(net), "cut": lambda: cut(net), "held": lambda: held(net), "late": lambda: late(net), "twice": lambda: twice(net), "mpv": lambda: mpv(net), "denied": lambda: denied(net), "full": lambda: full(net)}
try: walks[NAME]()
except Exception as e:
    say(traceback.format_exc()); step("the walk reaches its end", False, repr(e))
    try: tree("end")
    except Exception: pass
(OUT / f"{NAME}-network.log").write_text("\n".join(net.log), encoding="utf-8")
for p in DATA.glob("update-state.json"): say("update-state", p.read_text())
say("TABLE"); [say("OK  " if ok else "FAIL", n) for n, ok in table]
sys.exit(0 if all(ok for _, ok in table) else 1)
