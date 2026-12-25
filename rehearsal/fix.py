"""The checks of the fix: every way in which two AnimeHub meet on one library, judged one by one. Synthetic data only."""
import pathlib, sys
here = pathlib.Path(__file__).parent
rev = (here / "rev.py").read_text(encoding="utf-8")
first, rest = rev.split("\nMORE = {", 1)
exec(compile(first, "rev.py", "exec"), globals())
PART = int(os.environ.get("PART", "0"))

u32 = ctypes.windll.user32
def answering():
    """The windows called AnimeHub that answer: one that does not would stop whoever reads it."""
    out = []; kind = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def each_(h, _):
        name = ctypes.create_unicode_buffer(64); u32.GetWindowTextW(ctypes.c_void_p(h), name, 64)
        if name.value == "AnimeHub" and u32.IsWindowVisible(ctypes.c_void_p(h)):
            r = ctypes.c_size_t()
            if u32.SendMessageTimeoutW(ctypes.c_void_p(h), 0, None, None, 2, 150, ctypes.byref(r)): out.append(h)
        return True
    u32.EnumWindows(kind(each_), None); return out
def boxes():
    """The dialogs of AnimeHub: its text and its buttons."""
    out = []
    for h in answering():
        w = ui.ControlFromHandle(h); kids = []
        if not w or w.BoundingRectangle.width() > 700: continue
        def walk(c, d=0):
            for k in c.GetChildren():
                kids.append(k)
                if d < 5: walk(k, d + 1)
        walk(w); buttons = [k for k in kids if k.ControlTypeName == "ButtonControl"]
        if any(b.Name in ("Forzar cierre", "Cancelar", "Aceptar", "OK") for b in buttons): out.append((w, [k.Name for k in kids if k.ControlTypeName == "TextControl" and k.Name], buttons))
    return out
def photo(name):
    for i, (w, t, _) in enumerate(boxes()):
        r = w.BoundingRectangle; ImageGrab.grab((r.left, r.top, r.right, r.bottom)).save(OUT / f"dialog-{name}{i or ''}.png"); say("dialog", name, t, [b.Name for b in _])
def press(name):
    for w, t, bs in boxes():
        for b in bs:
            if b.Name == name: b.GetInvokePattern().Invoke(); return t
def rows(base, end):
    """What changed of what there was, table by table."""
    bad = []
    for t, x in base["tables"].items():
        y = end["tables"].get(t)
        if t == "maintenance": continue
        if y is None: bad.append(f"{t} gone"); continue
        cols = list(x[0]) if x else []
        key = lambda rs: sorted(json.dumps({c: r.get(c, "?") for c in cols}, sort_keys=True) for r in rs)
        if x and key(x) != key(y): bad.append(f"{t} {len(x)}->{len(y)} rows, {len(set(key(x)) - set(key(y)))} changed")
    return bad
def programs(app):
    m = json.loads((app / "installed-manifest.json").read_text(encoding="utf-8")); files = m["files"]
    return [p for p, f in files.items() if not (app / p).exists() or hashlib.sha256((app / p).read_bytes()).hexdigest() != f["sha256"]]

def judge(app, name, act, busy=False, tweak=None, settle=6, limit=90, moving=(), new=True, want=1):
    """One change by the helper of 0.7.1 with `act` going on: programs and library of one version, whole, one AnimeHub."""
    restore_snapshot(app, busy); log = []; t0 = [time.time()]; note = lambda *a: log.append(f"{time.time() - t0[0]:5.2f} " + " ".join(map(str, a)))
    if tweak: tweak()
    base = library.dump(DATA / "library.sqlite3"); stopit = threading.Event(); most = [0]
    def watch():
        last = None
        while not stopit.is_set():
            try: now = (tuple(sorted(who())), listening(), (app / ".update/plan.json").exists(), version(app), tuple(t[0] for _, t, _ in boxes() if t))
            except Exception: continue
            if now != last: note("procs", list(now[0]), "listening" if now[1] else "", "updating" if now[2] else "", now[3], now[4] or ""); last = now
            time.sleep(.1)
    t0[0] = time.time(); w = threading.Thread(target=watch, daemon=True); w.start()
    pre = getattr(act, "before", None)
    if pre: pre(app, note)
    h = subprocess.Popen([str(app / ".update/AnimeHubUpdater-run.exe"), "--apply", str(app / ".update/plan.json")], cwd=app); note("helper starts")
    try: act(app, note, h)
    except Exception as e: note("ACT", repr(e))
    try: code = h.wait(limit)
    except subprocess.TimeoutExpired: code = "still running"
    note("helper ends", code); time.sleep(settle)
    running = who(); v = version(app); seen = [t for t in texts() if "restaur" in t.lower() or "No se pudo abrir" in t][:3] if window() else []; dialogs = [t for _, t, _ in boxes()]
    left_over = sorted(p.relative_to(app).as_posix() for p in (app / ".update").rglob("*") if p.is_file()) if (app / ".update").exists() else []
    wrong = programs(app); stopit.set(); w.join(2)
    failed = [p.name for p in DATA.glob("library.sqlite3.failed-*")]
    try: run(app / "AnimeHub.exe", "--quit", timeout=30)
    except Exception as e: note("--quit", e)
    wait(lambda: not apps(), 20); left = who(); stop_all(); end = closed_dump(name)
    changed = [c for c in rows(base, end) if not c.startswith(tuple(moving))] if end["tables"] else ["everything"]
    lost = [p for p in running if '--post' not in p and any('No se pudo abrir la biblioteca' in t for t in seen)] if want == 1 and len(running) == 2 else []
    if lost: want = 2; say('      (0.7.1 opened twice at once: one shows its own error)')
    same = (v, end["schema"]) == (("1.0.0", 12) if new else ("0.7.1", 9))
    ok = same and end["integrity"] == "ok" and not changed and not wrong and len(running) == want and len(left) == want - 1 and not dialogs and (code == 0 if new else True)
    say("ok  " if ok else "BAD ", name, f"| helper {code} | folder {v}, wrong {wrong[:5]} | {brief(end)} | changed {changed} | running {len(running)} {running} | left after --quit {left} | dialogs {dialogs} | {seen} | failed copies {failed} | left in .update {left_over[:6]}")
    if not ok or os.environ.get("ALL") or getattr(act, "tell", False): [say("      ", l) for l in log]
    results.append((name, ok, code, v, len(running))); return ok

def new_folder():
    new = pathlib.Path(os.environ["RUNNER_TEMP"]) / "new-app"
    if not new.exists(): new.mkdir(); run(r"C:\Windows\System32\tar.exe", "-xf", next(NEW.glob("*-win64.zip")), "-C", str(new))
    return next(new.rglob("AnimeHub.exe")).parent

def f_moments(net):
    app = snapshot(net)
    for i in range(12): m = round((i * 3 + PART) * .15, 2); judge(app, f"opened at {m} s", opener(m), settle=4)
def f_pressed(net):
    """The icon pressed twice at 0-2 s of the change."""
    app = snapshot(net)
    for i in range(PART, 24, 2):
        m = round(i * .09, 2)
        def act(app, note, h):
            time.sleep(m)
            for _ in range(2): p = launch(app); note("opened", p.pid); time.sleep(.12)
        judge(app, f"pressed twice at {m} s", act, settle=5)
def f_born(net):
    app = snapshot(net)
    for off, more in ((0, 0), (.1, 0), (.2, 0), (.35, 0), (.5, 0), (.7, 0), (1.0, 0), (0, 1), (.2, 1), (.5, 1), (.9, 2)):
        def act(app, note, h):
            v = newborn(); note("new version", v and v.pid); time.sleep(off)
            for _ in range(1 + more): p = launch(app); note("opened", p.pid)
        judge(app, f"opened {1 + more} times {off} s after the new version starts", act, settle=5)
def f_fails(net):
    """The new version is slow: frozen as it is born."""
    app = snapshot(net)
    def slow(s, reopen):
        def act(app, note, h):
            v = newborn(); v.suspend(); note("the new version freezes"); time.sleep(reopen); t = time.time(); p = launch(app); note("opened", p.pid)
            up = wait(window, 12, .05); note(f"a window {time.time() - t:.1f} s after opening it" if up else "NO WINDOW")
            time.sleep(max(0, s - reopen - (time.time() - t)))
            try: v.resume(); note("resumed")
            except Exception: note("the new version is gone")
        act.tell = True; return act
    for s, r in (((17, 3), (17, .3), (17, 8), (6, 3)) if PART == 0 else ((17, 13), (20, 1), (17, 14.2), (16.5, 5))):
        judge(app, f"the new version frozen {s} s, opened again {r} s in", slow(s, r))
    if PART == 1: return
    # Nobody opens it again: 0.7.1's updater goes back, as it should.
    def alone(app, note, h): v = newborn(); v.suspend(); time.sleep(17)
    judge(app, "the new version too slow", alone, new=False)
    def locked(app, note, h):
        newborn(); db = sqlite3.connect(DATA / "library.sqlite3", isolation_level=None, timeout=5); db.execute("BEGIN EXCLUSIVE"); note("someone has the library"); time.sleep(3); db.rollback(); db.close(); note("free")
    judge(app, "library taken 3 s by another program", locked)
    def longer(app, note, h):
        newborn(); db = sqlite3.connect(DATA / "library.sqlite3", isolation_level=None, timeout=5); db.execute("BEGIN EXCLUSIVE"); note("someone has the library"); b = wait(boxes, 25, .1); note("dialog", b and b[0][1]); photo("library-taken"); db.rollback(); db.close(); press("Aceptar") or press("OK"); wait(lambda: not apps(), 10); note("who", who()); launch(app); wait(window, 20)
    longer.tell = True; judge(app, "library taken until it gives up, then opened again", longer)
    def profile(app, note, h): pass
    other = pathlib.Path(os.environ["RUNNER_TEMP"]) / "other-profile"
    def before(app, note): p = launch(app, "--data-dir", str(other)); note("another profile", p.pid); time.sleep(5)
    profile.before = before; profile.tell = True
    judge(app, "another profile open", profile, settle=14, want=2)

def away_now():
    s = DATA / "settings.ini"; t = s.read_text(encoding="utf-8").replace("directory=" + VIDEOS.as_posix(), "directory=//10.255.255.1/Anime"); assert "10.255" in t, t; s.write_text(t, encoding="utf-8")
    db = sqlite3.connect(DATA / "library.sqlite3"); db.execute("DELETE FROM maintenance WHERE name LIKE '%folder%'")
    for t, c in (("episode", "file_path"), ("media_file", "path"), ("media_file", "path_key"), ("download", "target_path")): db.execute(f"UPDATE OR IGNORE {t} SET {c}=replace({c}, ?, '//10.255.255.1/Anime') WHERE {c} IS NOT NULL", (VIDEOS.as_posix() if c != "path_key" else VIDEOS.as_posix().casefold(),))
    db.commit(); db.close()
def f_nas(net):
    """The anime folder on a computer that is off, and 0.7.1 opened meanwhile: it does not answer."""
    app = snapshot(net)
    # Windows remembers for a while that it is not there: a different address each time.
    for i in range(4):
        how = ("wait", "force", "wait", "cancel")[(i + PART) % 4]; address = f"10.255.{1 + PART}.{10 + i}"
        def tweak():
            away_now(); 
            for f in ("settings.ini",): p = DATA / f; p.write_text(p.read_text(encoding="utf-8").replace("10.255.255.1", address), encoding="utf-8")
            db = sqlite3.connect(DATA / "library.sqlite3")
            for t, c in (("episode", "file_path"), ("media_file", "path"), ("media_file", "path_key"), ("download", "target_path")): db.execute(f"UPDATE {t} SET {c}=replace({c}, '10.255.255.1', ?) WHERE {c} IS NOT NULL", (address,))
            db.commit(); db.close()
        def act(app, note, h):
            p = launch(app); note("opened", p.pid); v = wait(verifier, 40, .05); note("new version starts", v and v.pid); t = time.time()
            b = wait(boxes, 9, .1); note(f"dialog after {time.time() - t:.1f} s" if b else "no dialog", b and b[0][1:2]); 
            if b: photo(f"nas-{PART}-{i}")
            if b and how == "force": note("pressed", press("Forzar cierre"))
            if b and how == "cancel":
                note("pressed", press("Cancelar")); time.sleep(3); note("open after cancelling", who()); q = launch(app); note("opened from the icon", q.pid)
            if b: wait(lambda: not psutil.pid_exists(p.pid), 60, .1); note(f"the earlier one is gone after {time.time() - t:.1f} s")
            wait(lambda: not boxes() and window(), 30, .2)
        act.before = lambda app, note: antivirus(app, note, 2.6, 2); act.tell = True
        judge(app, f"anime folder away, opened meanwhile, {how} ({address})", act, tweak=tweak)
def f_stuck(net):
    """0.7.1 opened meanwhile stops answering, with its queue going."""
    app = snapshot(net)
    def act_for(seconds, how):
        def act(app, note, h):
            p = launch(app); q = psutil.Process(p.pid); note("opened", p.pid); note("listens", bool(wait(listening, 20, .02))); time.sleep(1.5); q.suspend(); note("stops answering")
            v = wait(verifier, 40, .02); note("new version", v and v.pid); t = time.time(); h.wait(20); note(f"the updater ends {time.time() - t:.1f} s after")
            if how == "force": b = wait(boxes, 12, .1); photo(f"stuck-{seconds}"); note("pressed", press("Forzar cierre"))
            else:
                time.sleep(max(0, seconds - (time.time() - t)))
                try: q.resume(); note("answers again")
                except Exception as e: note(type(e).__name__)
            wait(lambda: not psutil.pid_exists(p.pid), 60, .05); note(f"it is gone after {time.time() - t:.1f} s"); wait(lambda: not boxes() and window(), 30, .2); time.sleep(3)
        act.before = lambda app, note: antivirus(app, note, 2.6, 3); act.tell = True; return act
    for s, how in ((4, "wait"), (9, "wait"), (20, "wait"), (0, "force")): judge(app, f"stuck {s} s, {how}", act_for(s, how), limit=120)
    for s, how in ((9, "wait"), (0, "force")): judge(app, f"with its queue, stuck {s} s, {how}", act_for(s, how), busy=True, limit=120, moving=("download", "episode", "media_file", "episode_file", "sqlite_sequence"))
def held():
    """Whether somebody has the lock of the library (the file is there an instant before)."""
    import msvcrt
    try:
        with open(DATA / "animehub.lock", "r+b") as f: msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1); f.seek(0); msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1); return False
    except FileNotFoundError: return False
    except OSError: return True
def f_lone(net):
    """The 1.0 opened in every way with another one there, with no update."""
    app = snapshot(net); restore_snapshot(app); shutil.copytree(new_folder(), app, dirs_exist_ok=True); shutil.rmtree(app / ".update", ignore_errors=True)
    def case(name, first, gap, second, want=1):
        restore_library(); launch(app, *first); time.sleep(gap); launch(app, *second); wait(listening, 20, .05); time.sleep(4); r = who(); seen = bool(window()); d = [t for _, t, _ in boxes()]
        run(app / "AnimeHub.exe", "--quit"); gone = bool(wait(lambda: not apps(), 15)); stop_all(); e = closed_dump("x"); ok = len(r) == want and gone and e["integrity"] == "ok" and e["schema"] == 12 and not d
        say("ok  " if ok else "BAD ", name, gap, f"| running {len(r)} | window {seen} | dialogs {d} | closed by --quit {gone} | {brief(e)}"); results.append((name, ok, gap, seen, len(r)))
    def restore_library():
        stop_all(); shutil.rmtree(DATA, ignore_errors=True); shutil.copytree(SNAP / "data", DATA)
    for i in range(22): case("icon, icon", [], round(i * .05, 2), [])
    for g in (0, .3, 1): case("tray, icon", ["--tray"], g, []); case("icon, tray", [], g, ["--tray"]); case("notice, icon", ["--notification"], g, []); case("icon, sign-in", [], g, ["--sign-in", "animehub://anilist#x=1"])
    for g in (0, .1, .3, .6): 
        restore_library(); launch(app); time.sleep(g); run(app / "AnimeHub.exe", "--quit"); ok = bool(wait(lambda: not apps(), 15)); say("ok  " if ok else "BAD ", "icon, --quit", g, who()); results.append(("icon, --quit", ok, g, "", len(who()))); stop_all()
    # Cut short, then opened: the lock does not stay.
    restore_library(); p = launch(app); wait(listening, 20); p.kill(); p.wait(); t = time.time(); launch(app); up = wait(window, 20, .05); say("ok  " if up else "BAD ", f"opened after a crash: window in {time.time() - t:.1f} s"); results.append(("after a crash", bool(up), "", "", len(who())))
    time.sleep(3); q = psutil.Process(apps()[0].pid); q.suspend(); launch(app); time.sleep(2); say("with the open one frozen, the icon:", who(), [t for _, t, _ in boxes()]); q.resume()
    stop_all()
    # The one with the library never listens.
    restore_library(); p = launch(app); q = psutil.Process(p.pid); wait(held, 10, 0); q.suspend(); say("frozen before it listens", listening(), "| with the lock", held()); launch(app); b = wait(boxes, 20, .1); photo("busy"); say("dialog", b and b[0][1]); press("Forzar cierre"); up = wait(lambda: not boxes() and listening(), 20, .1); say("ok  " if up and len(who()) == 1 else "BAD ", "forced", who()); results.append(("frozen before it listens", bool(b and up), "", "", len(who()))); stop_all()
    # Another account, or another computer: nobody here that can be closed.
    restore_library(); other = subprocess.Popen([sys.executable, "-c", f"import msvcrt,time\nf=open({str(DATA / 'animehub.lock')!r},'a+b'); f.seek(0); msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1); print('locked', flush=True); time.sleep(16)"], stdout=subprocess.PIPE); other.stdout.readline()
    launch(app); b = wait(boxes, 20, .1); photo("elsewhere"); say("dialog", b and b[0][1], b and [x.Name for x in b[0][2]]); up = wait(lambda: not boxes() and listening(), 25, .1); say("ok  " if up else "BAD ", "opens as the other one leaves", who()); results.append(("lock of another account", bool(b and up), "", "", len(who()))); stop_all()
    restore_library(); launch(app, "--tray"); time.sleep(2); stop_all()
def f_share(net):
    """One portable folder by two paths, one of them of the network."""
    snapshot(net); stop_all(); app = pathlib.Path(r"C:\share\AnimeHub"); shutil.copytree(new_folder(), app); (app / "portable").write_text(""); far = pathlib.Path(r"\\localhost\C$\share\AnimeHub")
    say("the share answers", far.exists()); a = subprocess.Popen([str(app / "AnimeHub.exe")], cwd=app); time.sleep(6); b = subprocess.Popen([str(far / "AnimeHub.exe")], cwd=app); d = wait(boxes, 20, .1); photo("share"); say("dialog", d and d[0][1], d and [x.Name for x in d[0][2]])
    say("running", who()); a.kill(); up = wait(lambda: not boxes(), 20, .2); time.sleep(5); say("ok  " if d and up and b.poll() is None else "BAD ", "opens by the network once the other is gone", who()); results.append(("one folder by two paths", bool(d and up), "", "", len(who()))); stop_all()
def f_root(net):
    """Updated in the root of a drive, with the one of before opened meanwhile."""
    app = snapshot(net); vhd = pathlib.Path(os.environ["RUNNER_TEMP"]) / "r.vhdx"; s = pathlib.Path("dp.txt")
    s.write_text(f"create vdisk file={vhd} maximum=1500 type=expandable\nselect vdisk file={vhd}\nattach vdisk\ncreate partition primary\nformat fs=ntfs quick\nassign letter=R\n"); say(run("diskpart", "/s", s).stdout[-200:])
    for where in (pathlib.Path("R:/"), pathlib.Path("R:/AnimeHub")):
        for i, early in enumerate((False, True)):
            stop_all(); shutil.rmtree(DATA, ignore_errors=True); shutil.copytree(SNAP / "data", DATA)
            for p in list(where.iterdir()) if where.exists() else []:
                if p.name not in ("System Volume Information", "$RECYCLE.BIN", "AnimeHub"): shutil.rmtree(p, ignore_errors=True) if p.is_dir() else p.unlink()
            shutil.copytree(SNAP / "app", where, dirs_exist_ok=True); text = (SNAP / "plan.json").read_text(encoding="utf-8").replace(app.as_posix(), where.as_posix().rstrip("/") or "R:")
            (where / ".update/plan.json").write_text(text, encoding="utf-8"); shutil.copy(where / "AnimeHubUpdater.exe", where / ".update/AnimeHubUpdater-run.exe")
            first = subprocess.Popen([str(where / "AnimeHub.exe")], cwd=where); q = psutil.Process(first.pid)
            if early: time.sleep(.05)
            else: wait(listening, 20, .02); time.sleep(1)
            q.suspend(); h = subprocess.Popen([str(where / ".update/AnimeHubUpdater-run.exe"), "--apply", str(where / ".update/plan.json")], cwd=where); v = newborn(); t = time.time(); time.sleep(3); schema = library.dump(DATA / "library.sqlite3")["schema"] if not early else sqlite3.connect(f"file:{(DATA / 'library.sqlite3').as_posix()}?mode=ro", uri=True).execute("PRAGMA user_version").fetchone()[0]
            say(where, "with the earlier one", "starting" if early else "open", "| library", schema, "| updater", h.poll(), "|", who()); q.resume(); up = wait(lambda: listening() and not psutil.pid_exists(first.pid), 20, .1); time.sleep(4); r = who(); e = library.dump(DATA / "library.sqlite3")
            ok = schema == 9 and up and len(r) == 1 and e["schema"] == 12 and version(where) == "1.0.0"; say("ok  " if ok else "BAD ", where, early, "|", brief(e), "| running", r, "| backup left", (where / ".update/backup").exists()); results.append((f"root {where} {early}", ok, h.poll(), version(where), len(r)))
    stop_all()
def f_busy(net):
    app = snapshot(net)
    def act(app, note, h):
        p = launch(app); note("opened", p.pid); v = wait(verifier, 40, .02); t = time.time(); note("new version starts"); wait(lambda: not psutil.pid_exists(p.pid), 40, .05); note(f"the old one is gone after {time.time() - t:.1f} s")
    act.before = lambda app, note: antivirus(app, note, 2.6, 3); act.tell = True
    for i in range(3): judge(app, f"downloading, opened meanwhile {i}", act, busy=True, settle=8, moving=("download", "episode", "media_file", "episode_file", "sqlite_sequence"))

FIX = {"f-moments": f_moments, "f-pressed": f_pressed, "f-born": f_born, "f-fails": f_fails, "f-nas": f_nas, "f-stuck": f_stuck, "f-lone": f_lone, "f-share": f_share, "f-root": f_root, "f-busy": f_busy}
rest = rest.replace("[say(*r) for r in results]", "[say(*r) for r in results]; step('no case is bad', all(r[1] for r in results))")
exec(compile("MORE = {**FIX, " + rest, "rest.py", "exec"), globals())
