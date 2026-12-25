"""Second cold gate on Linux: the 1.0 made to fail as it opens the library of 0.7.1, and its lock. Synthetic data only."""
import pathlib, sys
here = pathlib.Path(__file__).parent
src = (here / "lin.py").read_text(); head, tail = src.split("\nnotes = (", 1); exec(compile(head, "lin.py", "exec"), globals())
import fcntl, sqlite3
DB = DATA / "library.sqlite3"; LOCK = DATA / "animehub.lock"; SEED = pathlib.Path("/tmp/seed"); results = []
def result(n, ok, *d): results.append((n, bool(ok))); say("ok  " if ok else "BAD ", n, "|", *d)
def windows():
    out = []
    for w in run("xdotool", "search", "--onlyvisible", "--class", "animehub").stdout.split():
        g = dict(l.split("=") for l in run("xdotool", "getwindowgeometry", "--shell", w).stdout.split() if "=" in l)
        if int(g.get("WIDTH", 0)) > 60 and int(g.get("HEIGHT", 0)) > 40: out.append((int(g["WIDTH"]), int(g["HEIGHT"])))
    return out
def main(): return any(w > 760 and h > 420 for w, h in windows())
def small(): return [x for x in windows() if not (x[0] > 760 and x[1] > 420)]
def roots():
    d = Atspi.get_desktop(0); return [a for a in (d.get_child_at_index(i) for i in range(d.get_child_count())) if a and "animehub" in (a.get_name() or "").lower()]
def said():
    out = []
    for r in roots():
        todo = [r]; mine = []
        while todo and len(mine) < 60:
            n = todo.pop()
            if n is None: continue
            try:
                if n.get_role_name() in ("label", "button", "push button", "dialog", "alert") and n.get_name(): mine.append(f"{n.get_role_name()}:{n.get_name()}")
                todo += [n.get_child_at_index(i) for i in range(min(n.get_child_count(), 60))][::-1]
            except Exception: pass
        if len(mine) < 40: out += mine
    return out
def held():
    try:
        with open(LOCK, "rb") as f: fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB); return False
    except FileNotFoundError: return False
    except OSError: return True
def stop_all():
    for p in pids():
        try: os.kill(p, signal.SIGCONT); os.kill(p, signal.SIGKILL)
        except OSError: pass
    wait(lambda: not pids(), 5, .1)
def fresh():
    stop_all(); [shutil.rmtree(p) if p.is_dir() else p.unlink() for p in DATA.iterdir()]; shutil.copytree(SEED, DATA, dirs_exist_ok=True); return library.dump(DB)
def rows(base, end):
    bad = []
    for t, x in base["tables"].items():
        if t == "maintenance": continue
        y = end["tables"].get(t); cols = list(x[0]) if x else []
        if y is None: bad.append(f"{t} gone"); continue
        key = lambda rs: sorted(json.dumps({c: r.get(c, "?") for c in cols}, sort_keys=True) for r in rs)
        if x and key(x) != key(y): bad.append(f"{t} {len(x)}->{len(y)}, {len(set(key(x)) - set(key(y)))} changed")
    return bad
def go(*a, env=None): return subprocess.Popen([str(e) for e in a], stderr=open(OUT / f"{NAME}-stderr.log", "ab"), start_new_session=True, env={**os.environ, **(env or {})})
def look_at(exe, seconds=25, env=None, args=()):
    t = time.time(); p = go(exe, *args, env=env); w = wait(lambda: small() or main() or p.poll() is not None, seconds, .15); time.sleep(.7); return f"after {time.time() - t:.1f} s: {'MAIN ' if main() else ''}{small()} {said()} exit {p.poll()}", p
def schema():
    try: db = sqlite3.connect(f"file:{DB}?mode=ro", uri=True); v = db.execute("PRAGMA user_version").fetchone()[0]; db.close(); return v
    except Exception as e: return repr(e)[:80]
def finish_(name, exe, base):
    stop_all(); p = go(exe); up = wait(main, 40); time.sleep(3); w = said()[:4] if small() else ""; run(exe, "--quit"); wait(lambda: not pids(), 20); stop_all(); e = library.dump(DB); ch = rows(base, e) if base else "not compared"
    result(name, up and e["integrity"] == "ok" and e["schema"] == 12 and (not base or not ch), f"put right: {'open' if up else 'NOT OPEN'} {w} | schema {e['schema']} {e['integrity']} anime {len(e['tables'].get('anime', []))} | changed {ch} | {sorted(p.name for p in DATA.iterdir())}")
def damage(path, table="episode"):
    db = sqlite3.connect(path); root = db.execute("SELECT rootpage FROM sqlite_schema WHERE name=?", (table,)).fetchone()[0]; size = db.execute("PRAGMA page_size").fetchone()[0]; db.close()
    data = pathlib.Path(path).read_bytes(); page = data[(root - 1) * size:root * size]; n = int.from_bytes(page[3:5], "big"); cells = [int.from_bytes(page[12 + 2 * i:14 + 2 * i], "big") for i in range(n)]; leaves = [int.from_bytes(page[c:c + 4], "big") for c in cells]
    with open(path, "r+b") as f: f.seek((leaves[n // 2] - 1) * size); f.write(b"\xff" * 400)
def ready(kind):
    """0.7.1 seeded, then the 1.0 in its place."""
    if kind == "deb": exe = "/usr/bin/animehub"
    else: IMAGE.parent.mkdir(exist_ok=True); shutil.copy(next(OLD.glob("*.AppImage")), IMAGE); IMAGE.chmod(0o755); exe = IMAGE
    start(exe); stop_all(); shutil.copytree(DATA, SEED); say("seed", sorted(p.name for p in SEED.iterdir()), schema())
    if kind == "deb": r = run("apt-get", "install", "-y", "--no-install-recommends", str(next(NEW.glob("*.deb")))); say("apt", r.returncode)
    else: shutil.copy(next(OLD.glob("*.AppImage")), "/tmp/old.AppImage"); shutil.copy(next(NEW.glob("*.AppImage")), IMAGE); IMAGE.chmod(0o755)
    return exe
def sql(*w): db = sqlite3.connect(DB); [db.execute(x) for x in w]; db.commit(); db.close()
def faults(kind):
    exe = ready(kind)
    base = fresh(); sql("CREATE TABLE up_next(x)"); s, p = look_at(exe); shot("migration"); say("migration that fails:", s, schema()); stop_all(); say("  again:", look_at(exe)[0]); stop_all(); sql("DROP TABLE up_next"); finish_("migration that fails", exe, base)
    base = fresh(); need = sum(p.stat().st_size for p in SEED.rglob("*") if p.is_file()); say(run("mount", "-t", "tmpfs", "-o", f"size={need + 400_000}", "tmpfs", DATA).stderr); shutil.copytree(SEED, DATA, dirs_exist_ok=True); s, p = look_at(exe); shot("full"); say("disk full:", s, schema(), shutil.disk_usage(DATA).free); stop_all(); say("  again:", look_at(exe)[0]); stop_all(); run("mount", "-o", "remount,size=200m", DATA); finish_("disk full", exe, base)
    fresh(); run("mount", "-o", "remount,ro", DATA); s, p = look_at(exe); shot("read-only"); say("read-only folder:", s); stop_all(); run("mount", "-o", "remount,rw", DATA); finish_("read-only folder", exe, base); stop_all(); say(run("umount", DATA).stderr)
    fresh(); damage(DB); s, p = look_at(exe); shot("damaged"); say("damaged:", s); click("Recuperar biblioteca", 5); wait(main, 40); time.sleep(3); shot("recovered"); e = library.dump(DB); result("damaged, recovered", main() and e["integrity"] == "ok" and e["schema"] == 12, len(e["tables"]["anime"]), len(e["tables"]["episode"]), sorted(p.name for p in DATA.iterdir())); stop_all()
    bad = 0; seen = {}
    for i in range(16):
        base = fresh(); go(exe); wait(held, 20, .001); time.sleep(i * .015); [os.kill(p, signal.SIGKILL) for p in pids()]; wait(lambda: not pids(), 5, .05); mid = schema(); seen[mid] = seen.get(mid, 0) + 1; go(exe); up = wait(main, 30); time.sleep(1); run(exe, "--quit"); wait(lambda: not pids(), 15); stop_all(); e = library.dump(DB)
        if not (up and e["schema"] == 12 and e["integrity"] == "ok" and not rows(base, e)): bad += 1; say("BAD ", i, mid, up, e["schema"], e["integrity"], rows(base, e))
    result("killed while changing the library, 16 times", not bad, "killed at schema", seen)
    fresh(); s, p = look_at(exe, env={"QSG_RHI_BACKEND": "vulkan"}); time.sleep(2); shot("no-graphics"); say("no graphics:", s, p.poll(), "schema", schema()); stop_all()
    if kind == "deb":
        f = next(pathlib.Path("/opt/animehub/qml/QtQuick").glob("Layouts/*.so"), None) or next(pathlib.Path("/opt/animehub/qml/QtQuick").glob("*/*.so")); base = fresh(); f.rename(f"{f}.gone"); s, p = look_at(exe); say("QML that does not load:", f.name, s, "schema", schema(), "stderr", (OUT / f"{NAME}-stderr.log").read_text(errors="replace")[-300:]); pathlib.Path(f"{f}.gone").rename(f); finish_("QML that does not load", exe, base)
def quits(exe, *a):
    t = time.time()
    try: c = subprocess.run([str(exe), "--quit", *a], timeout=60, capture_output=True).returncode
    except subprocess.TimeoutExpired: c = "never"
    return f"exit {c} in {time.time() - t:.1f} s"
def locks(kind):
    exe = ready(kind); fresh(); say("--quit with nobody:", quits(exe)); e2 = {"XDG_DATA_HOME": "/tmp/none"}; os.environ.update(e2); say("--quit without a folder:", quits(exe), pathlib.Path("/tmp/none").exists()); del os.environ["XDG_DATA_HOME"]
    base = fresh(); go(exe); wait(main, 30); time.sleep(2); ps = pids(); p2 = go(exe); wait(lambda: p2.poll() is not None, 15); say("a second one: ends", p2.poll(), windows()); [os.kill(p, signal.SIGKILL) for p in ps]; wait(lambda: not pids(), 5); t = time.time(); go(exe); up = wait(main, 30, .1); result("opened after one that was killed", up, f"{time.time() - t:.1f} s"); 
    [os.kill(p, signal.SIGSTOP) for p in pids()]; t = time.time(); p2 = go(exe); wait(lambda: p2.poll() is not None or small(), 20, .1); say(f"open but frozen, the icon: ends {p2.poll()} after {time.time() - t:.1f} s", small(), said()); say("  --quit", quits(exe)); stop_all()
    fresh(); go(exe); wait(held, 20, .001); [os.kill(p, signal.SIGSTOP) for p in pids()]; say("frozen with the lock", held()); p2 = go(exe); t = time.time(); b = wait(small, 25, .1); say(f"  dialog after {time.time() - t:.1f} s", b, said()); shot("busy"); click("Forzar cierre", 8); up = wait(main, 25); result("frozen with the lock, forced", b and up, windows()); stop_all()
    # Somebody else's: another user of this computer with the same folder.
    fresh(); [os.chmod(q, 0o777 if q.is_dir() else 0o666) for q in [DATA, *DATA.rglob("*")]]; [os.chmod(q, 0o755) for q in (HOME, HOME / ".local", HOME / ".local/share")]; pathlib.Path("/tmp/u").mkdir(exist_ok=True); os.chown("/tmp/u", 1234, 1234)
    other = ["setpriv", "--reuid=1234", "--regid=1234", "--clear-groups", "env", "HOME=/tmp/u", f"XDG_DATA_HOME={DATA.parent}", "XDG_RUNTIME_DIR=/tmp/u", "DBUS_SESSION_BUS_ADDRESS=", "/opt/animehub/bin/animehub"]
    if kind == "deb":
        go(exe); wait(main, 30); time.sleep(2); say("lock", oct(LOCK.stat().st_mode)); p2 = go(*other); t = time.time(); b = wait(lambda: small() or p2.poll() is not None, 25, .1); shot("other-user"); say(f"another user with the folder open: after {time.time() - t:.1f} s", small(), said(), p2.poll()); stop_all(); p2.poll() is None and p2.kill()
        fresh(); [os.chown(q, 1234, 1234) for q in [DATA, *DATA.rglob("*")]]; LOCK.write_bytes(b""); os.chown(LOCK, 0, 0); os.chmod(LOCK, 0o644); os.chmod(DATA, 0o755); p2 = go(*other); b = wait(lambda: small() or main() or p2.poll() is not None, 25, .1); time.sleep(1); shot("root-lock"); result("their own library, with a lock's file that root left (sudo once), nobody inside", main(), windows(), said()); stop_all(); p2.poll() is None and p2.kill()
        LOCK.unlink(); p2 = go(*other); wait(lambda: small() or main(), 25, .1); say("  the same without that file:", windows()); stop_all(); p2.poll() is None and p2.kill(); [os.chown(q, 0, 0) for q in [DATA, *DATA.rglob("*")]]
    # Two paths to one folder.
    fresh(); os.symlink(DATA.parent, "/tmp/link"); go(exe); wait(main, 30); time.sleep(2); p2 = go(exe, env={"XDG_DATA_HOME": "/tmp/link"}); t = time.time(); b = wait(small, 25, .1); shot("two-paths"); say(f"by a link: after {time.time() - t:.1f} s", windows(), said(), p2.poll()); stop_all()
    # A folder of the network that hangs, with a program that has a file of it open.
    fresh(); pathlib.Path("/tmp/nas").mkdir(); pathlib.Path("/tmp/mnt").mkdir(); (pathlib.Path("/tmp/nas") / "a.mkv").write_bytes(b"x" * 100); fs = subprocess.Popen(["bindfs", "-f", "-o", "attr_timeout=0,entry_timeout=0", "/tmp/nas", "/tmp/mnt"]); time.sleep(1.5); player = subprocess.Popen(["sleep", "600"], stdin=open("/tmp/mnt/a.mkv", "rb")); os.kill(fs.pid, signal.SIGSTOP)
    old = "/tmp/old.AppImage" if kind != "deb" else None
    if old: os.chmod(old, 0o755); go(old); up = wait(main, 25, .2); say("0.7.1 with a hung folder of the network that a player has open:", bool(up), windows()); stop_all(); fresh()
    t = time.time(); go(exe); up = wait(main, 25, .2); st = [pathlib.Path(f"/proc/{p}/wchan").read_text() for p in pids() if pathlib.Path(f"/proc/{p}/wchan").exists()]; result("a hung folder of the network that a player has open", up, f"after {time.time() - t:.1f} s", windows(), "waiting in", st); os.kill(fs.pid, signal.SIGCONT); up = wait(main, 25, .2); say("  once it answers:", bool(up)); player.kill(); stop_all(); fs.kill()
try: {"deb-faults": lambda: faults("deb"), "image-faults": lambda: faults("appimage"), "deb-locks": lambda: locks("deb"), "image-locks": lambda: locks("appimage")}[NAME]()
except Exception as e: say(traceback.format_exc()); result("the walk reaches its end", False, repr(e)); shot("end")
stop_all(); say("TABLE"); [say("ok  " if ok else "BAD ", n) for n, ok in results]; sys.exit(0 if all(ok for _, ok in results) else 1)
