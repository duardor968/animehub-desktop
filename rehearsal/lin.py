"""The same walk on a clean Ubuntu 24.04 (container): .deb and AppImage of 0.7.1 to this branch's."""
import hashlib, json, os, pathlib, shutil, signal, subprocess, sys, time, traceback
import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import library
from server import Net, HOSTS
OLD, NEW, OUT = (pathlib.Path(p) for p in ("/w/old", "/w/new", "/w/evidence")); OUT.mkdir(exist_ok=True)
HOME = pathlib.Path.home(); DATA = HOME / ".local/share/AnimeHub"; VIDEOS = HOME / "Videos/Anime"
NAME = sys.argv[1]; T0 = time.time(); table = []; IMAGE = HOME / "Apps/AnimeHub.AppImage"
def say(*a):
    line = f"[{time.time() - T0:6.1f}] " + " ".join(map(str, a)); print(line, flush=True)
    with open(OUT / f"{NAME}.log", "a") as f: f.write(line + "\n")
def step(n, ok, d=""): table.append((n, bool(ok))); say("OK  " if ok else "FAIL", n, d); return ok
def run(*a): return subprocess.run([str(x) for x in a], capture_output=True, text=True)
def shot(n): run("import", "-window", "root", OUT / f"{NAME}-{n}.png")
def wait(what, seconds, every=.3):
    end = time.time() + seconds
    while time.time() < end:
        try:
            if v := what(): return v
        except Exception: pass
        time.sleep(every)
def app_root():
    d = Atspi.get_desktop(0)
    for i in range(d.get_child_count()):
        a = d.get_child_at_index(i)
        if a and "animehub" in (a.get_name() or "").lower() and a.get_child_count(): return a
def nodes():
    out, todo = [], [app_root()]
    while todo:
        n = todo.pop()
        if n is None: continue
        try: out.append((n, n.get_name() or "", n.get_role_name())); todo += [n.get_child_at_index(i) for i in range(min(n.get_child_count(), 400))][::-1]
        except Exception: pass
    return out
def box(n):
    e = n.get_extents(Atspi.CoordType.SCREEN); return e if e.width > 0 and e.height > 0 and e.x >= 0 else None
def showing(n): return n.get_state_set().contains(Atspi.StateType.SHOWING)
def find(text, kind="button", exact=False):
    for n, name, role in nodes():
        if (name == text if exact else text.lower() in name.lower()) and (not kind or kind in role) and showing(n) and box(n): return n
def click(text, seconds=20, kind="button", exact=False):
    n = wait(lambda: find(text, kind, exact), seconds)
    if not n: tree("missing-" + text); raise AssertionError(f"no «{text}» on screen")
    e = box(n); say("click", n.get_name()); run("xdotool", "mousemove", e.x + e.width // 2, e.y + e.height // 2, "click", 1); time.sleep(.5)
def texts(): return [n for _, n, _ in nodes() if n]
def tree(name):
    name = "".join(c if c.isalnum() else "-" for c in name); (OUT / f"{NAME}-{name}.tree.txt").write_text("\n".join(f"{r} {n}" for _, n, r in nodes() if n)); shot(name)
def pids(): return [int(p) for p in run("pgrep", "-f", r"(^|/)(animehub|AnimeHub[^ ]*\.AppImage)( |$)").stdout.split() if pathlib.Path(f"/proc/{p}/stat").exists() and pathlib.Path(f"/proc/{p}/stat").read_text().split(") ")[1][0] != "Z"]
def launch(*exe): return subprocess.Popen([str(e) for e in exe], stderr=open(OUT / f"{NAME}-stderr.log", "ab"), start_new_session=True)
def leave(exe):
    run(exe, "--quit"); ok = bool(wait(lambda: not pids(), 30))
    for p in pids(): os.kill(p, signal.SIGKILL)
    return ok
def before(): d = library.dump(DATA / "library.sqlite3"); d["ini"] = (DATA / "settings.ini").read_text(); return d
def ini(t):
    out, s = {}, ""
    for l in t.splitlines():
        if l.startswith("["): s = l.strip("[]")
        elif "=" in l: k, v = l.split("=", 1); out[f"{s}/{k}"] = v
    return out
def after(a, name="after"):
    b = before(); t = library.compare(a, b); x, y = ini(a["ini"]), ini(b["ini"])
    t += "\nsettings: " + ("; ".join(f"{k}: {x.get(k)!r} -> {y.get(k)!r}" for k in sorted(x.keys() | y.keys()) if x.get(k) != y.get(k)) or "the same")
    (OUT / f"{NAME}-{name}-compare.txt").write_text(t); say("COMPARE", name + "\n" + t); return b
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def start(exe):
    launch(exe); step("0.7.1 opens", wait(app_root, 60)); time.sleep(6); shot("071"); leave(exe); library.seed(DATA, VIDEOS)
def offered():
    if not step("0.7.1 finds the 1.0", wait(lambda: find("Nueva versión 1.0.0"), 60)): tree("no-pill"); raise AssertionError("not offered")
    click("Nueva versión 1.0.0"); time.sleep(1.5); click("Novedades de la versión 1.0.0"); time.sleep(1.5); tree("notes"); step("the notes are shown", any("Cambios en AnimeHub 1.0.0" in t for t in texts())); click("Novedades de la versión 1.0.0"); time.sleep(.5)
def finish(exe, a):
    time.sleep(8); tree("100-first"); step("the first start tells what is new", any("novedades" in t.lower() or "1.0.0" in t for t in texts()), [t for t in texts() if "1.0" in t or "novedades" in t.lower()][:5])
    b = after(a); say("data", sorted(p.name for p in DATA.iterdir() if p.is_file())); leave(exe); launch(exe); wait(app_root, 40); time.sleep(5); tree("100-second"); leave(exe); after(b, "second-start"); say(*[p.read_text() for p in DATA.glob("update-state.json")])
def deb(net):
    exe = "/usr/bin/animehub"; r = run("dpkg-query", "-W", "-f", "${Version}", "animehub"); say("installed", r.stdout); start(exe); a = before(); launch(exe); offered(); tree("manual")
    step("the .deb is a manual update", find("Descargar manualmente")); a = before()
    # What the person does with what the browser downloads; AnimeHub still open.
    p = pids(); r = run("apt-get", "install", "-y", "--no-install-recommends", str(next(NEW.glob("*.deb")))); step("apt installs the 1.0 over it", r.returncode == 0, r.stdout[-300:].replace("\n", " | ") + r.stderr[-300:]); say("running", p, pids())
    leave(exe); launch(exe); step("the 1.0 opens", wait(app_root, 60)); finish(exe, a); say(run("dpkg", "-V", "animehub").stdout or "dpkg -V: whole"); r = run("apt-get", "remove", "-y", "animehub"); step("removes clean", r.returncode == 0 and not pathlib.Path("/opt/animehub").exists() and DATA.exists())
def appimage(net, fault=None):
    IMAGE.parent.mkdir(exist_ok=True); shutil.copy(next(OLD.glob("*.AppImage")), IMAGE); IMAGE.chmod(0o755); old = sha(IMAGE); new = sha(next(NEW.glob("*.AppImage"))); start(IMAGE); launch(IMAGE); offered(); name = next(NEW.glob("*.AppImage")).name
    if fault == "network":
        net.cut_after = 3_000_000; click("Descargar", exact=True); time.sleep(12); tree("cut"); step("a cut download leaves 0.7.1 whole", find("Reintentar") and sha(IMAGE) == old, [t for t in texts() if "ctualiz" in t][:5]); net.cut_after = None; click("Reintentar")
        wait(lambda: find("Descargar", exact=True), 30)
    if fault == "denied":
        run("mount", "--bind", IMAGE.parent, IMAGE.parent); say(run("mount", "-o", "remount,bind,ro", IMAGE.parent).stderr); click("Descargar", exact=True); time.sleep(10); tree("denied"); step("without permission it says so and stays", find("Reintentar") and sha(IMAGE) == old, [t for t in texts() if "pudo" in t or "ermis" in t][:5]); say(run("mount", "-o", "remount,bind,rw", IMAGE.parent).stderr); click("Reintentar"); wait(lambda: find("Descargar", exact=True), 30)
    click("Descargar", exact=True); ok = wait(lambda: find("Actualizar y reiniciar"), 120); shot("ready"); step("downloaded by difference", ok, f"{net.sent.get(name, 0) / 1e6:.1f} MB of {next(NEW.glob('*.AppImage')).stat().st_size / 1e6:.1f} MB")
    a = before(); click("Actualizar y reiniciar"); t = time.time(); ok = wait(lambda: sha(IMAGE) == new and pids() and app_root() and not (IMAGE.parent / (IMAGE.name + ".prev")).exists(), 60); step("the 1.0 opens by itself", ok, f"{time.time() - t:.1f} s; {sorted(p.name for p in IMAGE.parent.iterdir())}")
    finish(IMAGE, a); step("the file is the published one", sha(IMAGE) == new and os.access(IMAGE, os.X_OK), sorted(p.name for p in IMAGE.parent.iterdir()))
    shutil.copy(next(OLD.glob("*.AppImage")), IMAGE); IMAGE.chmod(0o755); [p.unlink() for p in DATA.glob("library.sqlite3*") if p.name in ("library.sqlite3", "library.sqlite3-wal", "library.sqlite3-shm")]; shutil.copy(DATA / "library.sqlite3.pre-update-0.7.1.bak", DATA / "library.sqlite3"); launch(IMAGE); step("back to 0.7.1 with the copy", wait(app_root, 40)); time.sleep(4); after(a, "back"); leave(IMAGE)
notes = (pathlib.Path(__file__).parent.parent / "docs/novedades/1.0.0.md").read_text()
folder = pathlib.Path("/w/tls"); folder.mkdir(exist_ok=True); net = Net(folder, NEW, notes)
shutil.copy(folder / "ca.crt", "/usr/local/share/ca-certificates/rehearsal.crt"); run("update-ca-certificates")
with open("/etc/hosts", "a") as f: f.write("\n" + "\n".join(f"127.0.0.1 {h}" for h in HOSTS) + "\n")
walks = {"deb": lambda: deb(net), "appimage": lambda: appimage(net), "network": lambda: appimage(net, "network"), "denied": lambda: appimage(net, "denied")}
try: walks[NAME]()
except Exception as e:
    say(traceback.format_exc()); step("the walk reaches its end", False, repr(e)); tree("end")
(OUT / f"{NAME}-network.log").write_text("\n".join(net.log)); say("TABLE"); [say("OK  " if ok else "FAIL", n) for n, ok in table]
sys.exit(0 if all(ok for _, ok in table) else 1)
