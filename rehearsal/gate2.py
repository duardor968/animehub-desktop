"""Second cold gate: the 1.0 made to fail once it has told the updater of 0.7.1 that it is well, its lock, its
dialogs, and the next update (1.0.0 to 1.0.1). Synthetic data only."""
import pathlib, sys
here = pathlib.Path(__file__).parent
fix = (here / "fix.py").read_text(encoding="utf-8")
defs, _ = fix.split("\nFIX = {", 1)
exec(compile(defs, "fix.py", "exec"), globals())
DB = DATA / "library.sqlite3"
u32.GetWindowThreadProcessId.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]

def screens():
    """Every visible window of AnimeHub that answers: size, what it says, its buttons."""
    mine = {p.pid for p in apps()}; hs = []; kind = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def each_(h, _):
        pid = ctypes.c_ulong(); u32.GetWindowThreadProcessId(h, ctypes.byref(pid)); r = ctypes.c_size_t()
        if pid.value in mine and u32.IsWindowVisible(ctypes.c_void_p(h)) and u32.SendMessageTimeoutW(ctypes.c_void_p(h), 0, None, None, 2, 200, ctypes.byref(r)): hs.append(h)
        return True
    u32.EnumWindows(kind(each_), None); out = []
    for h in hs:
        w = ui.ControlFromHandle(h)
        if not w: continue
        b = w.BoundingRectangle
        if b.width() < 60 or b.height() < 40: continue
        big = b.width() > 760 and b.height() > 420; kids = []
        if not big:
            def walk(c, d=0):
                for k in c.GetChildren():
                    kids.append(k)
                    if d < 6: walk(k, d + 1)
            walk(w)
        out.append({"big": big, "size": (b.width(), b.height()), "title": w.Name, "at": b, "texts": [k.Name for k in kids if k.ControlTypeName in ("TextControl", "ImageControl") and k.Name], "buttons": [k for k in kids if k.ControlTypeName == "ButtonControl" and k.Name and k.Name not in ("Cerrar", "Close", "Minimizar", "Minimize", "Maximize") or k.ControlTypeName == "ButtonControl" and k.Name == "Cerrar" and k.ClassName.startswith("Q")]})
    return out
def asks(): return [s for s in screens() if not s["big"]]
def main(): return any(s["big"] for s in screens())
def told(s): return f"{s['size']} {s['title']!r} {s['texts']} {[b.Name for b in s['buttons']]}"
def picture(name, s):
    r = s["at"]; ImageGrab.grab((r.left, r.top, r.right, r.bottom)).save(OUT / f"dialog-{''.join(c if c.isalnum() else '-' for c in name)}.png")
def touch(name):
    for s in asks():
        for b in s["buttons"]:
            if b.Name == name: b.GetInvokePattern().Invoke(); return True
def shut():
    for n in ("OK", "Aceptar", "Cerrar", "Cancelar"):
        if touch(n): return n
def schema():
    try:
        db = sqlite3.connect(f"file:{DB.as_posix()}?mode=ro", uri=True, timeout=1)
        try: return db.execute("PRAGMA user_version").fetchone()[0]
        finally: db.close()
    except Exception as e: return repr(e)[:80]
def result(name, ok, *more): say("ok  " if ok else "BAD ", name, "|", *more); results.append((name, bool(ok), "", "", ""))
def full_data(): return sorted(p.name for p in DATA.iterdir()) if DATA.exists() else []

def fault(app, name, hurt=None, heal=None, tweak=None, env=None, answer=None, seconds=25, again=True, expect_all=True, args=None):
    """The helper of 0.7.1 changes the folder; the new version is hurt as it is born, after which it tells the updater it is well."""
    restore_snapshot(app)
    if tweak: tweak()
    base = library.dump(DB) if expect_all else None
    if args:
        p = app / ".update/plan.json"; plan = json.loads(p.read_text(encoding="utf-8")); plan["relaunchArgs"] = args; p.write_text(json.dumps(plan), encoding="utf-8")
    t = time.time(); h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json")], cwd=app, env={**os.environ, **(env or {})}); v = newborn(); ctx = None
    if hurt: v.suspend(); ctx = hurt(v); v.resume()
    t = time.time(); s = wait(lambda: asks() or (main() and ["main"]) or (not apps() and h.poll() is not None and ["nothing"]), seconds, .1); s = s or ["still nothing"]
    first = s[0] if isinstance(s[0], str) else told(s[0])
    if not isinstance(s[0], str): picture(name, s[0])
    try: code = h.wait(30)
    except subprocess.TimeoutExpired: code = "running"
    time.sleep(1); say(f"-- {name}: after {time.time() - t:.1f} s the person sees: {first} | helper {code} | folder {version(app)} | schema {schema()} | running {who()} | rollback {(app / '.update/rollback.json').exists()} | {full_data()}")
    if answer: say("   pressed", answer, touch(answer)); wait(lambda: not asks(), 15); wait(lambda: asks() or main(), 30); say("   then", [told(x) for x in screens()], "schema", schema())
    else: say("   closed with", shut()); wait(lambda: not apps(), 8); say("   running", who())
    if again and not answer:
        stop_all(); t = time.time(); launch(app, env=env); s = wait(lambda: asks() or (main() and ["main"]) or (not apps() and ["nothing"]), seconds, .1) or ["still nothing"]
        say(f"   opened again as it is, after {time.time() - t:.1f} s: {s[0] if isinstance(s[0], str) else told(s[0])} | schema {schema()}"); shut(); wait(lambda: not apps(), 5); stop_all()
    if heal: heal(ctx)
    if heal or not answer: stop_all(); launch(app)
    up = wait(lambda: main() and listening(), 40, .2); time.sleep(4); seen = [told(x) for x in screens()]; r = who()
    try: run(app / "AnimeHub.exe", "--quit", timeout=30)
    except Exception as e: say("--quit", e)
    wait(lambda: not apps(), 20); stop_all(); end = closed_dump(name); changed = rows(base, end) if base and end["tables"] else ["not compared"] if not base else ["everything"]
    result(name, up and len(r) == 1 and end["integrity"] == "ok" and end["schema"] == 12 and (not changed or not base), f"once it is put right: {'open' if up else 'NOT OPEN'} {seen} | {brief(end)} | changed {changed} | {full_data()}")

def sql(*what):
    db = sqlite3.connect(DB)
    for w in what: db.execute(w)
    db.commit(); db.close()
def children(path, table):
    """The leaves of a table's tree."""
    db = sqlite3.connect(path); root = db.execute("SELECT rootpage FROM sqlite_schema WHERE name=?", (table,)).fetchone()[0]; size = db.execute("PRAGMA page_size").fetchone()[0]; db.close()
    data = pathlib.Path(path).read_bytes(); page = data[(root - 1) * size:root * size]; assert page[0] == 5, page[0]
    n = int.from_bytes(page[3:5], "big"); return size, [int.from_bytes(page[c:c + 4], "big") for c in (int.from_bytes(page[12 + 2 * i:14 + 2 * i], "big") for i in range(n))]
def damage(path, table="episode"):
    size, leaves = children(path, table); at = (leaves[len(leaves) // 2] - 1) * size
    with open(path, "r+b") as f: f.seek(at); f.write(b"\xff" * 400)
    say("   damaged", path.name, "a page of", table, "of", len(leaves))

BALL = [None]
def fill(v):
    import threading as th
    ball = pathlib.Path("C:/ball.bin"); f = shutil.disk_usage("C:/").free; run("fsutil", "file", "createnew", ball, f - 200_000); stop = th.Event()
    def more():
        with open("C:/ball2.bin", "wb", buffering=0) as b:
            while not stop.is_set():
                try:
                    if shutil.disk_usage("C:/").free > 150_000: b.write(bytes(60_000))
                    else: time.sleep(.01)
                except OSError: time.sleep(.01)
    t = th.Thread(target=more, daemon=True); t.start(); time.sleep(.3); say("   free", shutil.disk_usage("C:/").free); return stop, t
def room(ctx): ctx[0].set(); ctx[1].join(5); pathlib.Path("C:/ball.bin").unlink(missing_ok=True); pathlib.Path("C:/ball2.bin").unlink(missing_ok=True)
def denied_now(v=None): say("  ", run("icacls", DATA, "/deny", f"{os.environ['USERNAME']}:(OI)(CI)(WD,AD,DC,DE,WA,WEA)").stdout.strip()[-120:])
def allowed(ctx=None): run("icacls", DATA, "/remove:d", os.environ["USERNAME"], "/t")
def keep(path, seconds, share=0):
    def go(v):
        h = hold(path, share); say("   held", path.name, h.value not in (None, 2**64 - 1))
        threading.Thread(target=lambda: (time.sleep(seconds), free(h)), daemon=True).start(); return h
    return go
def without(app, *patterns):
    def go(v):
        p = next(f for g in patterns for f in app.glob(g)); q = p.with_name(p.name + ".gone"); p.rename(q); say("   gone", p.relative_to(app)); return p, q
    return go
def back(ctx): ctx[1].rename(ctx[0])

def g_after(net):
    app = snapshot(net); say("qml of the package", sorted(p.relative_to(new_folder()).as_posix() for p in new_folder().glob("qml/**/*.dll"))[:40])
    if PART == 0:
        fault(app, "migration that fails", tweak=lambda: sql("CREATE TABLE up_next(x)"), heal=lambda c: sql("DROP TABLE up_next"))
        fault(app, "migration that fails in its last step", tweak=lambda: sql("CREATE TABLE anilist_pending(x)"), heal=lambda c: sql("DROP TABLE anilist_pending"))
        fault(app, "disk full", hurt=fill, heal=room)
        fault(app, "no permission in the data folder", hurt=denied_now, heal=allowed)
    if PART == 1:
        fault(app, "damaged since before, both copies", tweak=lambda: (damage(DB), damage(DATA / "library.sqlite3.pre-update-0.7.1.bak")), answer="Recuperar biblioteca", expect_all=False)
        fault(app, "damaged, the copy before the update whole", tweak=lambda: damage(DB), answer="Restaurar copia", expect_all=False)
        fault(app, "damaged, and closed instead", tweak=lambda: damage(DB), answer=None, heal=lambda c: shutil.copy(DATA / "library.sqlite3.pre-update-0.7.1.bak", DB), expect_all=False)
    if PART == 2:
        fault(app, "library held 3 s", hurt=keep(DB, 3), again=False)
        fault(app, "library held 20 s", hurt=keep(DB, 20))
        fault(app, "settings held 8 s", hurt=keep(DATA / "settings.ini", 8), again=False)
        def lockfile(v): (DATA / "animehub.lock").write_bytes(b""); return keep(DATA / "animehub.lock", 25)(v)
        fault(app, "the lock's file held 25 s by an antivirus", hurt=lockfile, seconds=20, again=False)
    if PART == 3:
        fault(app, "QML that does not load", hurt=without(app, "qml/QtQuick/Layouts/*.dll", "qml/QtQuick/Effects/*.dll", "qml/QtQuick/Shapes/*.dll", "qml/QtQuick/*.dll"), heal=back)
        fault(app, "a shader-less card (no graphics)", env={"QSG_RHI_BACKEND": "vulkan"})
        stop_all(); restore_snapshot(app); launch(app, env={"QSG_RHI_BACKEND": "vulkan"}); s = wait(lambda: asks() or main() or not apps(), 15); say("0.7.1 with the same card:", [told(x) for x in screens()], who()); stop_all()

def g_portable(net):
    """The same in a portable folder of a small disk, that fills up."""
    app0 = snapshot(net); say("snapshot from the installed one"); vhd = pathlib.Path(os.environ["RUNNER_TEMP"]) / "p.vhdx"; s = pathlib.Path("dp2.txt")
    s.write_text(f"create vdisk file={vhd} maximum=700 type=expandable\nselect vdisk file={vhd}\nattach vdisk\ncreate partition primary\nformat fs=ntfs quick\nassign letter=P\n"); say(run("diskpart", "/s", s).stdout[-120:])
    where = pathlib.Path("P:/AnimeHub"); shutil.copytree(new_folder(), where); (where / "portable").write_text(""); data = next((where / d for d in ("data", "Data") if (where / d).exists()), None)
    launch(where); wait(lambda: main() and listening(), 5); time.sleep(8); say("portable open", [told(x) for x in screens()], [p.name for p in where.iterdir()]); run(where / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 15); stop_all()
    lock = next(where.rglob("animehub.lock"), None); say("its data", lock and lock.parent); data = lock.parent
    def fresh():
        stop_all(); shutil.rmtree(data, ignore_errors=True); shutil.copytree(SNAP / "data", data); return library.dump(data / "library.sqlite3")
    base = fresh(); free_ = shutil.disk_usage("P:/").free; run("fsutil", "file", "createnew", "P:/ball.bin", free_ - 700_000); say("free", shutil.disk_usage("P:/").free)
    launch(where); s = wait(asks, 20, .1); say("full:", s and told(s[0])); shut(); wait(lambda: not apps(), 5); stop_all(); pathlib.Path("P:/ball.bin").unlink(); launch(where); up = wait(main, 30); time.sleep(3); run(where / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 15); stop_all()
    e = library.dump(data / "library.sqlite3"); result("portable, disk full, then with room", s and up and e["schema"] == 12 and not rows(base, e), brief(e), rows(base, e), sorted(p.name for p in data.iterdir()))
    # Copied, with the data, while it is open; both opened.
    launch(where); wait(main, 20); time.sleep(3); twin = pathlib.Path("C:/copy/AnimeHub"); r = run("robocopy", where, twin, "/e", "/r:0", "/w:0"); say("copied while open, robocopy", r.returncode, [l.strip() for l in r.stdout.splitlines() if "ERROR" in l][:6]); launch(twin); time.sleep(9); r = [str(p.exe()) for p in apps()]; say("both:", r, [told(x) for x in screens()])
    result("a copy of the folder opens beside the first", len(r) == 2 and not asks(), r); stop_all()

def g_kill(net):
    """Killed while it changes the library, at every moment, and opened again."""
    app = snapshot(net); restore_snapshot(app); shutil.copytree(new_folder(), app, dirs_exist_ok=True); shutil.rmtree(app / ".update", ignore_errors=True); bad = 0; seen = {}
    for i in range(44):
        stop_all(); shutil.rmtree(DATA, ignore_errors=True); shutil.copytree(SNAP / "data", DATA); base = library.dump(DB); p = launch(app); wait(held, 10, 0); time.sleep((i % 22) * .012); p.kill(); p.wait(); files = [f for f in full_data() if "schema-9" in f]; mid = schema(); seen[(str(mid), tuple(files))] = seen.get((str(mid), tuple(files)), 0) + 1
        t = time.time(); launch(app); up = wait(lambda: main() or asks(), 25, .1); a = [told(x) for x in asks()]; run(app / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 15); stop_all(); e = closed_dump("k"); ch = rows(base, e); ok = up and not a and e["schema"] == 12 and e["integrity"] == "ok" and not ch
        if not ok: bad += 1; say("BAD ", i, "killed at schema", mid, files, "|", a, brief(e), ch)
    say("killed at:", seen); result("killed while changing the library, 44 times", bad == 0 and len(seen) > 1, f"{bad} bad")

def g_lock(net):
    app = snapshot(net); restore_snapshot(app); shutil.copytree(new_folder(), app, dirs_exist_ok=True); shutil.rmtree(app / ".update", ignore_errors=True)
    def fresh(): stop_all(); shutil.rmtree(DATA, ignore_errors=True); shutil.copytree(SNAP / "data", DATA)
    def quit_(*a, limit=40):
        t = time.time(); p = subprocess.Popen([str(app / "AnimeHub.exe"), "--quit", *a], cwd=app)
        try: c = p.wait(limit)
        except subprocess.TimeoutExpired: p.kill(); c = "never"
        return f"exit {c} in {time.time() - t:.1f} s"
    # --quit
    fresh(); say("--quit with nobody:", quit_(), full_data()); shutil.rmtree(DATA); say("--quit without a data folder:", quit_(), DATA.exists()); fresh()
    h = hold(DB, 0); say("--quit with the library held by another program:", quit_()); free(h)
    launch(SNAP / "app"); wait(main, 20); time.sleep(2); say("--quit of the 1.0 with 0.7.1 open:", quit_(), "| left", who()); stop_all()
    fresh(); launch(app); wait(lambda: main() and listening(), 20); time.sleep(3); say("--quit with it open:", quit_(), "| left", who()); stop_all()
    # Frozen while it listens: the icon, the tray, --quit.
    fresh(); p = launch(app); wait(lambda: main() and listening(), 20); time.sleep(3); q = psutil.Process(p.pid); q.suspend(); t = time.time(); second = launch(app); r = wait(lambda: second.poll() is not None, 20); say(f"open but frozen, the icon: ends {second.poll()} after {time.time() - t:.1f} s, dialogs", [told(x) for x in asks()]); say("  --quit:", quit_()); q.resume(); time.sleep(2); say("  woken up:", who())
    stop_all(); fresh(); p = launch(SNAP / "app"); wait(lambda: main() and listening(), 20); time.sleep(3); q = psutil.Process(p.pid); q.suspend(); t = time.time(); second = launch(SNAP / "app"); wait(lambda: second.poll() is not None, 12); say(f"the same in 0.7.1: ends {second.poll()} after {time.time() - t:.1f} s"); q.resume(); stop_all()
    # Frozen before it listens.
    fresh(); p = launch(app); q = psutil.Process(p.pid); wait(held, 10, 0); q.suspend(); t = time.time(); tray = launch(app, "--tray"); shown = wait(asks, 14, .1); result("frozen with the lock, --tray", not shown and tray.poll() is not None, f"dialog {bool(shown)}, ended {tray.poll()} after {time.time() - t:.1f} s"); say("  --quit:", quit_())
    t = time.time(); second = launch(app); b = wait(asks, 20, .1); say(f"  the icon: dialog after {time.time() - t:.1f} s", b and told(b[0])); b and picture("busy", b[0]); touch("Cancelar"); wait(lambda: second.poll() is not None, 5); say("  cancelled:", second.poll(), who()); second = launch(app); wait(asks, 20, .1); touch("Forzar cierre"); up = wait(lambda: main() and listening(), 20, .1); result("frozen with the lock, forced", up and len(who()) == 1, who()); stop_all()
    # The system's own account has it.
    fresh(); f = pathlib.Path("C:/holder.py"); f.write_text(f"import msvcrt,time\nf=open(r'{DATA / 'animehub.lock'}','a+b'); f.seek(0); msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1); time.sleep(24)\n"); say(run("schtasks", "/create", "/f", "/tn", "holder", "/ru", "SYSTEM", "/sc", "once", "/st", "00:00", "/tr", f'"{sys.executable}" C:\\holder.py').stdout.strip()); run("schtasks", "/run", "/tn", "holder"); say("held by SYSTEM", bool(wait(held, 10, .1)))
    launch(app); b = wait(asks, 20, .1); b and picture("other-account", b[0]); say("  dialog", b and told(b[0])); up = wait(lambda: main() and not asks(), 30, .2); result("another account has it, then leaves", b and up and "Forzar cierre" not in [x.Name for x in b[0]["buttons"]] if b else False, who()); stop_all(); run("schtasks", "/delete", "/f", "/tn", "holder")
    # Two paths to one folder on this computer.
    root = pathlib.Path("C:/two"); shutil.copytree(new_folder(), root / "AnimeHub"); (root / "AnimeHub/portable").write_text(""); run("subst", "S:", root); a = subprocess.Popen([str(root / "AnimeHub/AnimeHub.exe")], cwd=root); wait(main, 25); time.sleep(3); t = time.time(); b_ = subprocess.Popen(["S:/AnimeHub/AnimeHub.exe"], cwd=root); b = wait(lambda: asks() or b_.poll() is not None, 25, .1); say(f"by S: and by C:, after {time.time() - t:.1f} s", [told(x) for x in screens()], who()); [picture("two-paths", x) for x in asks()]; stop_all(); run("subst", "S:", "/d")
    # The lock's file marked as read-only, and a folder of that name.
    fresh(); l = DATA / "animehub.lock"; l.write_bytes(b""); os.chmod(l, 0o444); launch(app); b = wait(lambda: asks() or main(), 20, .1); say("lock's file read-only:", [told(x) for x in screens()]); shut(); stop_all(); os.chmod(l, 0o666)
    launch(app); wait(main, 20); time.sleep(4)
    try: l.unlink(); say("the lock's file could be removed while open")
    except OSError as e: say("the lock's file cannot be removed while open:", e.winerror)
    dst = pathlib.Path("C:/copied"); r = run("robocopy", DATA, dst, "/e", "/r:0", "/w:0"); say("the data folder copied while open: robocopy", r.returncode, [x.strip()[:160] for x in r.stdout.splitlines() if "ERROR" in x][:5]); launch(app, "--data-dir", str(dst)); time.sleep(7); result("a copy of the profile opens beside it", len(who()) == 2 and not asks(), who()); stop_all()

def g_tray(net):
    """What a start with the session puts on the screen, while something is wrong."""
    app = snapshot(net)
    def aside():
        """After the change, 0.7.1 still open from where the updater moved it, frozen."""
        restore_snapshot(app); p = launch(app); wait(lambda: main() and listening(), 25); time.sleep(2); q = psutil.Process(p.pid); q.suspend(); return q
    q = aside(); h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json"), "--no-relaunch"], cwd=app); say("helper", h.wait(60), version(app), who())
    t = time.time(); p = launch(app, "--tray"); b = wait(asks, 14, .1); wait(lambda: p.poll() is not None, 5); result("0.7.1 frozen, --tray", not b and p.poll() is not None, f"dialog {b and told(b[0])}, ends {p.poll()} after {time.time() - t:.1f} s")
    t = time.time(); p = launch(app); b = wait(asks, 14, .1); say(f"  the icon: dialog after {time.time() - t:.1f} s", b and told(b[0])); b and picture("earlier", b[0]); touch("Cancelar"); wait(lambda: p.poll() is not None, 5); say("  cancelled", p.poll(), who(), "schema", schema())
    t = time.time(); p = launch(app); b = wait(asks, 14, .1); touch("Forzar cierre"); up = wait(lambda: main() and listening(), 20, .1); time.sleep(3); result("0.7.1 frozen, forced", up and len(who()) == 1 and schema() == 12, who(), schema(), "aside left", (app / ".update/backup").exists()); stop_all()
    fault(app, "started in the tray by the updater, 0.7.1's library damaged", tweak=lambda: damage(DB), args=["--tray"], heal=lambda c: shutil.copy(DATA / "library.sqlite3.pre-update-0.7.1.bak", DB), expect_all=False)
    for tag, exe in (("0.7.1", SNAP / "app"), ("1.0", app)):
        denied_now(); p = launch(exe, "--tray"); b = wait(asks, 14, .1); say(tag, "--tray without permission:", b and told(b[0]), p.poll()); shut(); stop_all(); allowed()
        h = hold(DB, 0); p = launch(exe, "--tray"); b = wait(asks, 14, .1); say(tag, "--tray with the library held:", b and told(b[0]), p.poll()); shut(); stop_all(); free(h)

def g_back(net):
    """The new version never says a word: opened again just as the updater goes back."""
    app = snapshot(net); bad = 0
    for i in range(9):
        m = round(14.3 + (i * 3 + PART) * .06, 2); restore_snapshot(app); base = library.dump(DB)
        h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json")], cwd=app); v = newborn(); t = time.time(); v.suspend(); time.sleep(max(0, m - (time.time() - t))); p = launch(app)
        try: code = h.wait(60)
        except subprocess.TimeoutExpired: code = "running"
        t2 = time.time() - t; time.sleep(7); wrong = programs(app); sees = [told(x) for x in screens()]; w = who(); ver = version(app); sc = schema(); files = [x.name for x in DATA.glob("library.sqlite3.failed-*")]
        try: run(app / "AnimeHub.exe", "--quit", timeout=30)
        except Exception as e: say(e)
        wait(lambda: not apps(), 15); left = who(); stop_all(); e = closed_dump("b"); same = (ver, e["schema"]) in (("1.0.0", 12), ("0.7.1", 9)); ok = same and not wrong and e["integrity"] == "ok" and not rows(base, e) and len(w) == 1
        say("ok  " if ok else "BAD ", f"opened {m} s after the new version, frozen for good | helper {code} at {t2:.1f} s | folder {ver}, wrong {len(wrong)} {wrong[:6]} | {brief(e)} | running {w} | sees {sees} | failed {files} | left after --quit {left}"); results.append((f"going back, opened at {m}", ok, "", "", ""))
        if wrong or not same:
            launch(app); time.sleep(14); say("   opened later:", [told(x) for x in screens()], who(), "| wrong", len(programs(app)), "| schema", schema()); shot(f"mixed-{m}"); stop_all()

def g_onquit(net):
    """0.7.1 changed as it is closed («al cerrar»): nobody opens the new one, and the icon is pressed meanwhile."""
    app = snapshot(net)
    for i in range(12):
        m = round(i * .22, 2); restore_snapshot(app); base = library.dump(DB); h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json"), "--no-relaunch"], cwd=app); t = time.time(); time.sleep(m); launch(app); code = h.wait(60); t2 = time.time() - t; time.sleep(9); w = who(); sees = [told(x) for x in screens()]; ver = version(app); wrong = programs(app)
        run(app / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 20); left = who(); stop_all(); mid = closed_dump("q"); launch(app); up = wait(lambda: main() and listening(), 25, .2); time.sleep(3); x = [told(s) for s in screens()]; run(app / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 20); stop_all(); e = closed_dump("q")
        ok = len(w) == 1 and ver == "1.0.0" and not wrong and mid["integrity"] == "ok" and up and e["schema"] == 12 and not rows(base, e)
        say("ok  " if ok else "BAD ", f"changed on closing, icon at {m} s | helper {code} at {t2:.1f} s | folder {ver} wrong {wrong[:5]} | running {w} sees {sees} | schema {mid['schema']} | left {left} | next start {up} {x} {brief(e)} {rows(base, e)}"); results.append((f"on closing, icon at {m}", ok, "", "", ""))
    # The tail of the change takes long: an antivirus over what it takes away.
    restore_snapshot(app); plan = json.loads((app / ".update/plan.json").read_text(encoding="utf-8")); gone = [f for f in plan["filesToDelete"] if (app / f).exists()][-3:]; hs = [hold(app / f) for f in gone]; say("held, of what goes away", gone)
    def later():
        for x in hs: time.sleep(2.6); free(x)
    h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json"), "--no-relaunch"], cwd=app); wait(lambda: (app / ".update/backup/AnimeHub.exe").exists() and (app / "AnimeHub.exe").exists(), 20, 0); threading.Thread(target=later, daemon=True).start(); p = launch(app); t = time.time(); wait(lambda: p.poll() is not None or main(), 15, .05); say(f"the icon with the change ending slowly: ends {p.poll()} after {time.time() - t:.1f} s, helper {h.poll()}"); h.wait(60); time.sleep(6); result("changed on closing, its end slow, the icon pressed", len(who()) == 1, who(), version(app)); stop_all()

def g_next(net):
    """The next update: the 1.0.0 with its own updater to a 1.0.1."""
    global NEXT; next_ = pathlib.Path("next").resolve(); app = APP; install(next(NEW.glob("*-setup.exe"))); launch(app); wait(main, 60); time.sleep(5); leave(app); library_seed()
    net.assets, net.version = next_, "1.0.1"; (s := DATA / "settings.ini").write_text(s.read_text(encoding="utf-8").replace("mode=manual", "mode=auto"), encoding="utf-8")
    launch(app); staged = wait(lambda: any((app / ".update").rglob("AnimeHub.exe")) and not net_busy(net), 150, 1); time.sleep(8); say("1.0.1 staged", bool(staged), [t for t in texts() if "1.0.1" in t][:4]); shutil.copytree(app, SNAP / "app"); plan = {}
    def grab():
        p = app / ".update/plan.json"
        while not plan:
            try: t = p.read_text(encoding="utf-8"); plan["text"] = json.dumps({**json.loads(t), "parentPid": 0})
            except Exception: time.sleep(.003)
    threading.Thread(target=grab, daemon=True).start(); run(app / "AnimeHub.exe", "--quit"); wait(lambda: plan and not (app / ".update/plan.json").exists(), 60); say("on closing: folder", version(app), "wrong", programs(app)[:4]); stop_all()
    (SNAP / "plan.json").write_text(plan["text"], encoding="utf-8"); shutil.copytree(DATA, SNAP / "data"); [p.unlink() for p in (SNAP / "data").glob("library.sqlite3-*")]
    say("plan", {k: v for k, v in json.loads(plan["text"]).items() if k not in ("filesToInstall", "filesToDelete")}, len(json.loads(plan["text"])["filesToInstall"]), "files")
    if PART == 0:
        for i in range(12): m = round(i * .2, 2); judge(app, f"1.0.0 -> 1.0.1, opened at {m} s", opener(m), settle=5)
        for m in (.3, .8, 1.3): judge(app, f"1.0.0 -> 1.0.1, opened twice at {m} s", opener(m, 1), settle=5)
    if PART == 1:
        def slow(s, reopen):
            def act(app, note, h):
                v = newborn(); v.suspend(); note("frozen")
                if reopen: time.sleep(reopen); launch(app); note("opened"); time.sleep(max(0, s - reopen))
                else: time.sleep(s)
                try: v.resume(); note("resumed")
                except Exception: note("gone")
            act.tell = True; return act
        judge(app, "1.0.1 frozen 17 s, opened again at 3 s", slow(17, 3)); judge(app, "1.0.1 too slow, alone", slow(17, 0), new=False)
        def act(app, note, h):
            p = launch(app); note("opened", p.pid); wait(listening, 20, .02); time.sleep(.6); q = psutil.Process(p.pid); q.suspend(); note("the 1.0.0 opened meanwhile stops answering"); v = wait(verifier, 40, .02); t = time.time(); b = wait(boxes, 14, .1); note(f"dialog after {time.time() - t:.1f} s", b and b[0][1:2]); photo("next-stuck"); note("pressed", press("Forzar cierre")); wait(lambda: not psutil.pid_exists(p.pid), 20); wait(lambda: not boxes() and window(), 30, .2); time.sleep(3)
        act.before = lambda app, note: antivirus(app, note, 2.6, 2); act.tell = True; judge(app, "1.0.0 opened meanwhile, frozen, forced", act)
        def fine(app, note, h):
            p = launch(app); note("opened", p.pid); v = wait(verifier, 40, .02); t = time.time(); wait(lambda: not psutil.pid_exists(p.pid), 30, .05); note(f"the 1.0.0 is gone after {time.time() - t:.1f} s")
        fine.before = lambda app, note: antivirus(app, note, 2.6, 3); fine.tell = True; judge(app, "1.0.0 opened meanwhile and listening", fine, settle=8)
def net_busy(net): return False
def library_seed():
    """What 0.7.1 leaves, changed by the 1.0."""
    stop_all(); [p.unlink() for p in DATA.glob("library.sqlite3*")]; old = pathlib.Path(os.environ["RUNNER_TEMP"]) / "old-app"; run(r"C:\Windows\System32\tar.exe", "-xf", next(OLD.glob("*-win64.zip")), "-C", str(old.mkdir(exist_ok=True) or old)); exe = next(old.rglob("AnimeHub.exe")).parent; launch(exe); wait(window, 40); time.sleep(5); leave(exe); library.seed(DATA, VIDEOS); launch(APP); wait(lambda: schema() == 12, 20); time.sleep(4); leave(APP)

if NAME == "g-next":  # one version later in what fix.py judges
    src = defs[defs.index("def judge("):defs.index("def new_folder(")].replace('("1.0.0", 12)', '("1.0.1", 12)').replace('("0.7.1", 9)', '("1.0.0", 12)'); exec(compile(src, "judge", "exec"), globals())
FIX = {**{k: v for k, v in {"f-moments": f_moments, "f-pressed": f_pressed, "f-born": f_born, "f-fails": f_fails, "f-nas": f_nas, "f-stuck": f_stuck, "f-lone": f_lone, "f-share": f_share, "f-root": f_root, "f-busy": f_busy}.items()},
       "g-after": g_after, "g-portable": g_portable, "g-kill": g_kill, "g-lock": g_lock, "g-tray": g_tray, "g-back": g_back, "g-onquit": g_onquit, "g-next": g_next}
rest = rest.replace("[say(*r) for r in results]", "[say(*r) for r in results]; step('no case is bad', all(r[1] for r in results))")
exec(compile("MORE = {**FIX, " + rest, "rest.py", "exec"), globals())
