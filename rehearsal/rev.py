"""Cold review of the update 0.7.1 -> 1.0: the same change, applied by the real helper, many times and against
an AnimeHub opened meanwhile that is slow, busy, stuck, of another profile. Synthetic data only."""
import pathlib, sys
here = pathlib.Path(__file__).parent
src = (here / "win.py").read_text(encoding="utf-8")
head, tail = src.split("\nimport re\nnotes =", 1)
exec(compile(head, "win.py", "exec"), globals())
import hashlib, threading, tempfile, psutil

SNAP = pathlib.Path(os.environ["RUNNER_TEMP"]) / "snap"
PIPE = "animehub-" + hashlib.sha256(DATA.as_posix().lower().encode()).hexdigest()[:16]
k32 = ctypes.windll.kernel32; k32.CreateFileW.restype = ctypes.c_void_p
def hold(p, share=1): return ctypes.c_void_p(k32.CreateFileW(str(p), 0x80000000, share, None, 3, 0, None))
def free(h): k32.CloseHandle(h)
def listening(): return PIPE in os.listdir(r"\\.\pipe")
def apps():
    out = []
    for p in psutil.process_iter(["name", "exe", "cmdline"]):
        if (p.info["name"] or "").lower() == "animehub.exe": out.append(p)
    return out
def who(ps=None):
    r = []
    for p in ps or apps():
        try: p = psutil.Process(p.pid); r.append(f"{p.pid} {pathlib.Path(p.exe()).relative_to(APP).as_posix() if str(p.exe()).lower().startswith(str(APP).lower()) else p.exe()} {' '.join(p.cmdline()[1:])[:60]} {p.status()}")
        except Exception as e: r.append(f"{p.pid} {type(e).__name__}")
    return r
def verifier():
    for p in apps():
        try:
            if "--post-update-verify" in p.cmdline(): return p
        except Exception: pass
def newborn(seconds=40):
    """The new version, as soon as it exists."""
    known = set(psutil.pids()); end = time.time() + seconds
    while time.time() < end:
        for pid in set(psutil.pids()) - known:
            known.add(pid)
            try:
                p = psutil.Process(pid)
                if p.name().lower() == "animehub.exe" and "--post-update-verify" in p.cmdline(): return p
            except Exception: pass
def stop_all():
    for n in ("AnimeHubUpdater-run.exe", "AnimeHubUpdater.exe", "AnimeHub.exe", "aria2c.exe"):
        for p in psutil.process_iter(["name"]):
            if p.info["name"] == n:
                try: p.resume()
                except Exception: pass
                try: p.kill(); p.wait(5)
                except Exception: pass
    time.sleep(.5)
def closed_dump(tag):
    """What the library is once nobody has it: a copy with its WAL."""
    d = pathlib.Path(tempfile.mkdtemp())
    if not (DATA / "library.sqlite3").exists(): return {"schema": None, "integrity": "NO LIBRARY", "tables": {}}
    for s in ("", "-wal"):
        if (DATA / ("library.sqlite3" + s)).exists(): shutil.copy(DATA / ("library.sqlite3" + s), d / ("library.sqlite3" + s))
    try:
        db = sqlite3.connect(d / "library.sqlite3"); r = [x[0] for x in db.execute("PRAGMA integrity_check").fetchmany(3)]; db.close()
        if r != ["ok"]: return {"schema": None, "integrity": "MALFORMED " + " | ".join(r)[:200], "tables": {}}
        return library.dump(d / "library.sqlite3")
    except Exception as e: return {"schema": None, "integrity": "MALFORMED " + repr(e)[:200], "tables": {}}
def brief(d):
    t = d["tables"]; n = lambda x: len(t.get(x, []))
    return f"integrity {d['integrity']}, schema {d['schema']}, anime {n('anime')}, episodes {n('episode')}, seen {sum(1 for r in t.get('episode', []) if r['state'] == 2)}, downloads {n('download')}"

def snapshot(net):
    app = prepare("setup"); launch(app); offer(net); download(net)
    shutil.copytree(app, SNAP / "app"); plan = {}
    def grab():
        p = app / ".update/plan.json"
        while not plan:
            try:
                t = p.read_text(encoding="utf-8"); plan["text"] = json.dumps({**json.loads(t), "parentPid": 0})
            except Exception: time.sleep(.005)
    threading.Thread(target=grab, daemon=True).start()
    t = time.time(); click("Actualizar y reiniciar"); ok = bool(wait(lambda: version(app) == "1.0.0" and not (app / ".update/journal.json").exists() and window(), 60, .1))
    step("the plain update", ok, f"{time.time() - t:.1f} s"); time.sleep(4); leave(app)
    stop_all(); shutil.copytree(DATA, SNAP / "data")
    for s in ("library.sqlite3", "settings.ini", "update-state.json"): shutil.copy(DATA / f"{s}.pre-update-0.7.1.bak", SNAP / "data" / s)
    for p in (SNAP / "data").glob("library.sqlite3-*"): p.unlink()
    for p in (SNAP / "data").glob("library.sqlite3.schema-*"): p.unlink()
    (SNAP / "plan.json").write_text(plan["text"], encoding="utf-8")
    say("snapshot", brief(library.dump(SNAP / "data/library.sqlite3")), "plan files", len(json.loads(plan["text"])["filesToInstall"]), "pipe", PIPE)
    return app
def restore_snapshot(app, busy=False):
    stop_all()
    for d, s in ((app, SNAP / "app"), (DATA, SNAP / "data")):
        for _ in range(10):
            shutil.rmtree(d, ignore_errors=True)
            if not d.exists(): break
            time.sleep(.5)
        shutil.copytree(s, d, dirs_exist_ok=True)
    (app / ".update/plan.json").write_text((SNAP / "plan.json").read_text(encoding="utf-8"), encoding="utf-8")
    shutil.copy(app / "AnimeHubUpdater.exe", app / ".update/AnimeHubUpdater-run.exe")
    if busy:
        s = DATA / "settings.ini"; s.write_text(s.read_text(encoding="utf-8").replace("queueRunning=false", "queueRunning=true").replace("scheduleMode=1", "scheduleMode=0"), encoding="utf-8")
        db = sqlite3.connect(DATA / "library.sqlite3"); db.execute("UPDATE download SET state='queued', bytes_done=0, bytes_total=0 WHERE state IN ('paused','queued')"); db.commit(); db.close()

results = []
def trial(app, name, act, busy=False, helper=None, args=(), settle=6, shots=False, limit=90, tweak=None):
    """One change by the helper of 0.7.1 (or `helper`), with `act` going on meanwhile."""
    restore_snapshot(app, busy); log = []; t0 = [0.0]; note = lambda *a: log.append(f"{time.time() - t0[0]:5.2f} " + " ".join(map(str, a)))
    if tweak: tweak()
    if helper: shutil.copy(helper, app / ".update/AnimeHubUpdater-run.exe")
    base = library.dump(DATA / "library.sqlite3"); stopit = threading.Event()
    def watch():
        last = None
        while not stopit.is_set():
            try: now = (tuple(sorted(who())), listening(), (app / ".update/journal.json").exists(), version(app))
            except Exception: continue
            if now != last: note("procs", list(now[0]), "listening" if now[1] else "", "journal" if now[2] else "", now[3]); last = now
            time.sleep(.1)
    t0[0] = time.time(); w = threading.Thread(target=watch, daemon=True); w.start()
    pre = getattr(act, "before", None)
    if pre: pre(app, note)
    h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json"), *args], cwd=app); note("helper starts")
    a = threading.Thread(target=act, args=(app, note, h), daemon=True); a.start()
    try: code = h.wait(limit)
    except subprocess.TimeoutExpired: code = "still running"
    note("helper ends", code); a.join(limit); time.sleep(settle)
    names = [x.Name for x in ui.GetRootControl().GetChildren() if x.Name and ("AnimeHub" in x.Name)]
    seen = [t for t in texts() if "restaur" in t.lower() or "No se pudo" in t][:3] if window() else []
    if shots: tree(name)
    running = who(); st = json.loads((DATA / "update-state.json").read_text(encoding="utf-8")) if (DATA / "update-state.json").exists() else {}
    stopit.set(); w.join(2)
    try: run(app / "AnimeHub.exe", "--quit", timeout=20)
    except Exception as e: note("--quit", e)
    wait(lambda: not apps(), 15); left = who(); stop_all()
    end = closed_dump(name); v = version(app); bad = end["integrity"] != "ok" or len(end["tables"].get("anime", [])) != 186
    say(("BAD " if bad else "ok  "), name, f"| helper {code} | folder {v} | {brief(end)} | running {len(running)} {running} | left after --quit {left} | windows {names} | {seen} | failed {st.get('failedVersions')} rollback {st.get('lastRollbackReason')!r} | data {sorted(p.name for p in DATA.iterdir() if p.is_file())}")
    for l in log: say("      ", l)
    results.append((name, not bad, code, v, len(running))); return end, base, code, running

def opener(moment, more=0):
    def act(app, note, h):
        time.sleep(moment)
        for _ in range(1 + more):
            try: p = launch(app); note("opened", p.pid)
            except Exception as e: note("could not open", e)
    return act
def antivirus(app, note, seconds, n=1):
    """Keeps n of the files to change, one after another, so that the change lasts."""
    plan = json.loads((app / ".update/plan.json").read_text(encoding="utf-8"))
    files = [f["relativePath"] for f in plan["filesToInstall"] if (app / f["relativePath"]).exists() and f["relativePath"].lower() != "animehub.exe"] + [f for f in plan["filesToDelete"] if (app / f).exists()][:3]
    picked = files[:n]; hs = [hold(app / f) for f in picked]; note("held", picked)
    def go():
        for i, x in enumerate(hs): time.sleep(seconds); free(x)
        note("released")
    threading.Thread(target=go, daemon=True).start()
def stuck(seconds, held=2, tray=False):
    """The one opened meanwhile stops answering for `seconds` from the moment the new version starts."""
    def act(app, note, h):
        p = launch(app, *(["--tray"] if tray else [])); q = psutil.Process(p.pid); note("opened", p.pid)
        note("listens", bool(wait(listening, 20, .02))); time.sleep(.6); q.suspend(); note("stops answering")
        v = wait(verifier, 40, .02); note("new version starts", v and v.pid); time.sleep(seconds)
        try: q.resume(); note("answers again")
        except Exception as e: note(type(e).__name__)
    act.before = lambda app, note: antivirus(app, note, 2.6, held)
    return act

def moments(net):
    app = snapshot(net); part = int(os.environ.get("PART", "0"))
    for i in range(12): m = round((i * 3 + part) * .15, 2); trial(app, f"opened at {m} s", opener(m), settle=5)
    for m in (0.3 + part * .4, 1.8 + part * .4): trial(app, f"opened twice at {m:.1f} s", opener(m, 1), settle=5)
def stall(net):
    app = snapshot(net)
    for s in (4, 7, 10, 14, 30): trial(app, f"stuck {s} s", stuck(s), shots=s in (10, 30))
def busy(net):
    app = snapshot(net)
    def act(app, note, h):
        p = launch(app); note("opened", p.pid)
        def moving():
            db = sqlite3.connect(f"file:{(DATA / 'library.sqlite3').as_posix()}?mode=ro", uri=True)
            try: return db.execute("SELECT slug, bytes_done FROM download WHERE state='downloading' AND bytes_done > 0").fetchall()
            finally: db.close()
        note("downloading", wait(moving, 20, .1)); v = wait(verifier, 40, .02); t = time.time(); note("new version starts"); wait(lambda: not psutil.pid_exists(p.pid), 40, .05); note(f"the old one is gone after {time.time() - t:.1f} s")
    act.before = lambda app, note: antivirus(app, note, 2.6, 3)
    for i in range(3): trial(app, f"busy {i}", act, busy=True, settle=8, shots=i == 0)
def fails(net):
    """The new version does not get to start in time: a slow machine, an antivirus over the new files."""
    app = snapshot(net)
    def slow(s, reopen=None):
        def act(app, note, h):
            v = newborn(); v.suspend(); note("the new version freezes, listening", listening())
            if reopen: time.sleep(reopen); p = launch(app); note("opened", p.pid)
            time.sleep(s)
            try: v.resume()
            except Exception: note("gone")
        return act
    trial(app, "new version too slow", slow(17), shots=True)
    trial(app, "new version too slow, opened again meanwhile", slow(17, 3), shots=True)
    trial(app, "new version slow but in time, opened again meanwhile", slow(6, 3), shots=True)
    def locked(app, note, h):
        newborn(); db = sqlite3.connect(DATA / "library.sqlite3", isolation_level=None, timeout=5); db.execute("BEGIN EXCLUSIVE"); note("someone has the library"); time.sleep(20); db.rollback(); db.close(); note("free")
    trial(app, "library taken by another program", locked, shots=True)
    def profile(app, note, h): pass
    other = pathlib.Path(os.environ["RUNNER_TEMP"]) / "other-profile"
    def before(app, note): p = launch(app, "--data-dir", str(other)); note("another profile", p.pid); time.sleep(5)
    profile.before = before; trial(app, "another profile open", profile, shots=True)
    say("left in .update", [p.relative_to(app).as_posix() for p in (app / ".update").rglob("*") if p.is_file()][:10])
def double(net):
    """The new version and AnimeHub from its icon at once, over a library still to change."""
    app = snapshot(net); new = pathlib.Path(os.environ["RUNNER_TEMP"]) / "new-app"
    run(r"C:\Windows\System32\tar.exe", "-xf", next(NEW.glob("*-win64.zip")), "-C", str(new.mkdir(exist_ok=True) or new)); src = next(new.rglob("AnimeHub.exe")).parent
    for tag, first in (("verify+icon", ["--post-update-verify", "tok"]), ("icon+icon", [])):
        for off in (0, .05, .1, .2, .3, .45, .6, .8, 1.0, 1.3):
            restore_snapshot(app); shutil.copytree(src, app, dirs_exist_ok=True)
            launch(app, *first); time.sleep(off); launch(app); time.sleep(9)
            r = who(); names = [x.Name for x in ui.GetRootControl().GetChildren() if "AnimeHub" in (x.Name or "")]
            n = len(r)
            if n != 1: shot(f"double-{tag}-{off}")
            run(app / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 12); left = who(); stop_all(); d = closed_dump("x")
            say("ok  " if n == 1 and d["integrity"] == "ok" else "BAD ", tag, off, f"| running {n} {r} | windows {names} | left after --quit {len(left)} | {brief(d)}")
def helper(net):
    """The new helper (the one that will take 1.0 further) and the one of 0.7.1 against a library they cannot write."""
    app = snapshot(net); new = pathlib.Path(os.environ["RUNNER_TEMP"]) / "new-helper.exe"; shutil.copy(app / "AnimeHubUpdater.exe", new)
    old = SNAP / "app/AnimeHubUpdater.exe"; say("helpers differ", new.read_bytes() != old.read_bytes())
    lib = DATA / "library.sqlite3"
    def schema():
        db = sqlite3.connect(f"file:{lib.as_posix()}?mode=ro", uri=True)
        try: return db.execute("PRAGMA user_version").fetchone()[0]
        finally: db.close()
    def after_change(do, keep=14):
        def act(app, note, h):
            v = newborn(); wait(lambda: schema() == 12, 14, .002); v.suspend(); note("listening", listening()); note("library changed to", schema(), "wal", lib.with_name(lib.name + "-wal").stat().st_size if lib.with_name(lib.name + "-wal").exists() else None)
            x = do(note); h.wait(60); time.sleep(keep if keep < 3 else 1)
            if x: free(x)
        return act
    ball = pathlib.Path("C:/ball.bin")
    def fill(note):
        f = shutil.disk_usage(app).free; run("fsutil", "file", "createnew", ball, f - 300_000); note("free", shutil.disk_usage(app).free)
        def more():  # what the change gives back is taken too, as a download would
            end = time.time() + 25
            with open("C:/ball2.bin", "wb", buffering=0) as b:
                while time.time() < end:
                    try:
                        if shutil.disk_usage(app).free > 400_000: b.write(bytes(100_000))
                        else: time.sleep(.01)
                    except OSError: time.sleep(.01)
        threading.Thread(target=more, daemon=True).start()
    cases = {"library held": lambda note: hold(lib, 3), "copy held": lambda note: hold(DATA / "library.sqlite3.pre-update-0.7.1.bak", 0), "wal held": lambda note: hold(DATA / "library.sqlite3-wal", 3), "disk full": fill, "plain": lambda note: None}
    for tag, exe in (("1.0 helper", new), ("0.7.1 helper", old)):
        for c, do in cases.items():
            trial(app, f"{tag}, {c}", after_change(do), helper=exe, args=("--health-timeout-ms", "6000"), shots=True); ball.unlink(missing_ok=True); time.sleep(3 if c == "disk full" else 0); pathlib.Path("C:/ball2.bin").unlink(missing_ok=True) if c == "disk full" else None
        trial(app, f"{tag}, stuck 30 s", stuck(30), helper=exe)
def rootdrive(net):
    """Portable in the root of a drive: the one opened meanwhile, still starting."""
    snapshot(net); vhd = pathlib.Path(os.environ["RUNNER_TEMP"]) / "r.vhdx"; s = pathlib.Path("dp.txt")
    s.write_text(f"create vdisk file={vhd} maximum=900 type=expandable\nselect vdisk file={vhd}\nattach vdisk\ncreate partition primary\nformat fs=ntfs quick\nassign letter=R\n"); say(run("diskpart", "/s", s).stdout[-300:])
    new = pathlib.Path(os.environ["RUNNER_TEMP"]) / "new-app"; run(r"C:\Windows\System32\tar.exe", "-xf", next(NEW.glob("*-win64.zip")), "-C", str(new.mkdir(exist_ok=True) or new)); src = next(new.rglob("AnimeHub.exe")).parent
    for where in (pathlib.Path("R:/"), pathlib.Path("R:/AnimeHub")):
        stop_all(); shutil.copytree(src, where, dirs_exist_ok=True); shutil.rmtree(DATA, ignore_errors=True); shutil.copytree(SNAP / "data", DATA)
        first = subprocess.Popen([str(where / "AnimeHub.exe")], cwd=where); q = psutil.Process(first.pid)
        while q.num_threads() < 1: pass
        q.suspend(); say(where, "still starting, listening", listening()); t = time.time()
        v = subprocess.Popen([str(where / "AnimeHub.exe"), "--post-update-verify", "tok"], cwd=where); ok = wait(listening, 20, .02); say(f"{where}: the new version listens after {time.time() - t:.1f} s"); q.resume(); time.sleep(6)
        say(where, "running", who()); shot("root-" + ("sub" if where.name else "root"))

def nas(net):
    """The anime folder on a computer that is off: Windows takes its time to say so."""
    app = snapshot(net)
    def away():
        s = DATA / "settings.ini"; t = s.read_text(encoding="utf-8").replace("directory=" + VIDEOS.as_posix(), "directory=//10.255.255.1/Anime"); assert "10.255" in t, t; s.write_text(t, encoding="utf-8")
        db = sqlite3.connect(DATA / "library.sqlite3"); db.execute("DELETE FROM maintenance WHERE name LIKE '%folder%'"); say("maintenance", db.execute("SELECT name FROM maintenance").fetchall())
        for t, c in (("episode", "file_path"), ("media_file", "path"), ("media_file", "path_key"), ("download", "target_path")): db.execute(f"UPDATE OR IGNORE {t} SET {c}=replace({c}, ?, '//10.255.255.1/Anime') WHERE {c} IS NOT NULL", (VIDEOS.as_posix() if c != "path_key" else VIDEOS.as_posix().casefold(),))
        db.commit(); db.close()
    t = time.time(); run("cmd", "/c", "dir", r"\\10.255.255.1\Anime"); say(f"Windows takes {time.time() - t:.1f} s to say it is not there")
    restore_snapshot(app); away(); t = time.time(); p = launch(app); w = wait(window, 60, .1); say(f"0.7.1 alone: window at {time.time() - t:.1f} s"); time.sleep(1); t = time.time(); run(app / "AnimeHub.exe", "--quit"); wait(lambda: not apps(), 60, .1); say(f"0.7.1 asked to quit 1 s later is gone after {time.time() - t:.1f} s")
    trial(app, "anime folder away", lambda app, note, h: None, tweak=away, shots=True)
    def act(app, note, h): p = launch(app); note("opened", p.pid)
    act.before = lambda app, note: antivirus(app, note, 2.6, 2)
    for i in range(2): trial(app, f"anime folder away, opened meanwhile {i}", act, tweak=away, shots=True)

def each():
    out = []
    for w in ui.GetRootControl().GetChildren():
        if "AnimeHub" in (w.Name or ""):
            seen = []
            def walk(c, d=0):
                if d > 14 or len(seen) > 400: return
                for k in c.GetChildren():
                    if k.Name: seen.append(k.Name)
                    walk(k, d + 1)
            try: walk(w)
            except Exception: pass
            out.append(f"pid {w.ProcessId} {len(seen)} texts, version " + "/".join(sorted({t for t in seen if "actualizado a" in t or "Nueva versi" in t})[:2]) + " " + " | ".join(seen[:3]))
    return out
def plain(net):
    """AnimeHub 0.7.1 and 1.0 opened twice from the icon, without an update."""
    app = snapshot(net); new = pathlib.Path(os.environ["RUNNER_TEMP"]) / "new-app"
    run(r"C:\Windows\System32\tar.exe", "-xf", next(NEW.glob("*-win64.zip")), "-C", str(new.mkdir(exist_ok=True) or new)); src = next(new.rglob("AnimeHub.exe")).parent
    for tag in ("0.7.1", "1.0.0 on its own library"):
        restore_snapshot(app)
        if tag[0] == "1": shutil.copytree(src, app, dirs_exist_ok=True); launch(app); wait(window, 30); time.sleep(5); leave(app)
        for off in (0, .1, .2, .3, .5, .8):
            launch(app); time.sleep(off); launch(app); time.sleep(8); r = who()
            say("ok  " if len(r) == 1 else "BAD ", tag, off, f"running {len(r)}", each()); stop_all()
def twins(net):
    """The icon pressed twice, and once just as the new version starts."""
    app = snapshot(net); part = int(os.environ.get("PART", "0"))
    def born(off, more=0):
        def act(app, note, h):
            v = newborn(); note("new version", v and v.pid); time.sleep(off)
            for _ in range(1 + more): p = launch(app); note("opened", p.pid)
            time.sleep(7); note("each", each()); shot(f"born-{off}-{more}")
        return act
    def pressed(m):
        def act(app, note, h):
            time.sleep(m)
            for _ in range(2): p = launch(app); note("opened", p.pid); time.sleep(.12)
            time.sleep(8); note("each", each()); shot(f"pressed-{m}")
        return act
    if part == 0:
        for off in (0, .1, .2, .35, .5, .7, 1.0): trial(app, f"opened {off} s after the new version starts", born(off), settle=1)
        for off in (0, .2, .5): trial(app, f"opened twice {off} s after the new version starts", born(off, 1), settle=1)
    else:
        for m in (.3, .9, 1.4, 1.6, 1.7, 1.8, 1.9, 2.0, 2.1, 2.3, 2.6): trial(app, f"pressed twice at {m} s", pressed(m), settle=1)
def stuckbusy(net):
    """The one opened meanwhile has its queue going and stops answering for a while."""
    app = snapshot(net)
    def act_for(seconds):
        def act(app, note, h):
            p = launch(app); q = psutil.Process(p.pid); note("opened", p.pid)
            def moving():
                db = sqlite3.connect(f"file:{(DATA / 'library.sqlite3').as_posix()}?mode=ro", uri=True)
                try: return db.execute("SELECT slug, bytes_done FROM download WHERE state='downloading'").fetchall()
                finally: db.close()
            note("downloading", wait(moving, 12, .05)); q.suspend(); note("stops answering"); v = newborn(); note("new version", v and v.pid); time.sleep(seconds); q.resume(); note("answers again")
            h.wait(60); note("folder", version(app)); time.sleep(20); note("each", each()); shot(f"stuckbusy-{seconds}")
        act.before = lambda app, note: antivirus(app, note, 2.6, 3); return act
    for s in (4, 9, 9, 20): trial(app, f"with its queue, stuck {s} s", act_for(s), busy=True, settle=2, limit=120)
    say("stderr", (OUT / f"{NAME}-stderr.log").read_text(encoding="utf-8", errors="replace")[-3000:])

MORE = {"plain": plain, "twins": twins, "stuckbusy": stuckbusy, "nas": nas, "moments": moments, "stall": stall, "busy": busy, "fails": fails, "double": double, "helper": helper, "rootdrive": rootdrive}
tail = tail.replace("walks = {", "walks = {**{k: (lambda f=f: f(net)) for k, f in MORE.items()}, ", 1).replace("say(\"TABLE\")", "say(\"TABLE\"); [say(*r) for r in results]")
exec(compile("import re\nnotes =" + tail, "tail.py", "exec"), globals())
