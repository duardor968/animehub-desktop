"""A synthetic library as 0.7.1 leaves it (schema 9): nothing of anyone's."""
import json, pathlib, shutil, sqlite3, sys, time

DAY = 86_400_000
def seed(data, videos):
    now = int(time.time() * 1000)
    videos.mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(data / "library.sqlite3")
    assert db.execute("PRAGMA user_version").fetchone()[0] == 9
    db.execute("PRAGMA foreign_keys=ON")
    files = 0
    for n in range(1, 187):
        slug, title = f"obra-{n:03}", f"Obra sintética {n:03}"
        done = n % 3 == 0
        db.execute("INSERT INTO anime(slug,title,alternative_title,synopsis,category,status,episode_count,genres,start_year,in_library,added_at,favorite,notify,auto_download,last_activity_at,refreshed_at,episodes_synced_at,archived) VALUES(?,?,?,?,?,?,?,?,?,1,?,?,?,?,?,?,?,?)",
            (slug, title, f"Alt ñ {n}", "Sinopsis «de prueba».", "TV_ANIME", "FINISHED" if n % 5 else "ONGOING", 12, "Acción,Comedia", 2000 + n % 26,
             now - n * DAY, int(n % 7 == 0), int(n % 11 != 0), int(n % 13 == 0), now - n * 1000, now, now, int(n % 31 == 0)))
        for e in range(1, 13):
            state = 2 if done or e < n % 12 else 1 if e == n % 12 else 0
            pos = {2: 0, 1: 600_000 + n, 0: 0}[state]
            path = size = None
            if n <= 10 and e <= 2:
                folder = videos / title; folder.mkdir(exist_ok=True)
                f = folder / f"{title} - {e:02}.mp4"; f.write_bytes(b"\0" * (1000 + n)); path, size = f.as_posix(), 1000 + n; files += 1
            db.execute("INSERT INTO episode(slug,number,title,published_at,known_at,is_new,state,position_ms,duration_ms,state_at,file_path,file_size,source_episode_id) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)",
                (slug, e, f"Episodio {e}", now - 90 * DAY, now - 80 * DAY, int(e == 12 and n % 9 == 0), state, pos, 1_440_000 if state else 0,
                 now - (187 - n) * DAY // 4 - e * 1000 if state else None, path, size, f"src-{n}-{e}"))
            if path:
                c = db.execute("INSERT INTO media_file(path,path_key,size) VALUES(?,?,?)", (path, path.casefold(), size))
                db.execute("INSERT INTO episode_file VALUES(?,?,?)", (slug, e, c.lastrowid))
    for k in range(1, 6):
        c = db.execute("INSERT INTO franchise(title) VALUES(?)", (f"Franquicia {k}",))
        for m in range(3): db.execute("INSERT INTO franchise_member VALUES(?,?,?,?)", (c.lastrowid, f"obra-{100 + k * 3 + m:03}", 1, m == 2))
        db.execute("INSERT INTO anime_relation VALUES(?,?)", (f"obra-{100 + k * 3:03}", f"obra-{101 + k * 3:03}"))
    db.execute("INSERT INTO personal_exclusion VALUES('obra-099')")
    for i, (slug, e, state, done, order) in enumerate([("obra-020", 3, "paused", 9_000_000, 1), ("obra-021", 5, "queued", 0, 2), ("obra-022", 6, "queued", 0, 3), ("obra-023", 1, "failed", 0, 4), ("obra-001", 1, "completed", 1001, 5)]):
        db.execute("INSERT INTO download(slug,number,anime_title,audio,origin,state,provider,source_id,target_path,bytes_done,bytes_total,error_code,queue_order,created_at,updated_at,finished_at) VALUES(?,?,?,'SUB',?,?,?,?,?,?,?,?,?,?,?,?)",
            (slug, e, f"Obra sintética {slug[-3:]}", "automatic" if i == 2 else "manual", state, "PIXELDRAIN", f"{slug}-{e}", (videos / f"Obra sintética {slug[-3:]}" / f"Obra sintética {slug[-3:]} - {e:02}.mp4").as_posix(), done, 40_000_016 if done else 0, "no_source" if state == "failed" else None, order, now - DAY, now - DAY, now - DAY if state == "completed" else None))
    db.commit(); db.close()
    (data / "settings.ini").write_text(f"""[downloads]
concurrent=2
directory={videos.as_posix()}
dubbed=false
nativeLimitEnabled=true
nativeLimitKBps=700
queueRunning=false
scheduleDaysMask=62
scheduleEndMinute=480
scheduleMode=1
scheduleStartMinute=60

[library]
includeSpinOffs=true

[notifications]
enabled=true

[notices]
jdownloaderOfferHidden=true
serversOfferHidden=true

[playback]
player=system

[ui]
downloadEpisodesStyle=compact

[updates]
mode=auto

[window]
closeAction=quit
trayNoticeShown=true
""", encoding="utf-8")

def dump(path):
    copy = sqlite3.connect(":memory:")
    src = sqlite3.connect(f"file:{pathlib.Path(path).as_posix()}?mode=ro", uri=True); src.backup(copy); src.close()
    copy.row_factory = sqlite3.Row
    out = {"schema": copy.execute("PRAGMA user_version").fetchone()[0], "integrity": copy.execute("PRAGMA integrity_check").fetchone()[0], "tables": {}}
    for (name,) in copy.execute("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY 1").fetchall():
        out["tables"][name] = [dict(r) for r in copy.execute(f"SELECT * FROM {name}")]
    return out

def compare(a, b):
    say = [f"schema {a['schema']} -> {b['schema']}; integrity {b['integrity']}"]
    for t in sorted(a["tables"].keys() | b["tables"].keys()):
        x, y = a["tables"].get(t), b["tables"].get(t)
        if x is None or y is None:
            say.append(f"{t}: {'new, %d rows' % len(y) if x is None else 'GONE, had %d rows' % len(x)}"); continue
        cols = [c for c in (x[0] if x else {})]
        keep = lambda rows: [json.dumps({c: r.get(c, '(no column)') for c in cols}, sort_keys=True, ensure_ascii=False) for r in rows]
        p, q = keep(x), keep(y); ps, qs = set(p), set(q)
        gone, more = [r for r in p if r not in qs], [r for r in q if r not in ps]
        added = [c for c in (y[0] if y else {}) if c not in cols] if x else []
        say.append(f"{t}: {len(x)} -> {len(y)} rows, {len(gone)} changed or gone, {len(more)} changed or added; new columns: {', '.join(added) or 'none'}")
        for g, m in list(zip(gone, more))[:4]:
            g, m = json.loads(g), json.loads(m); say.append("    " + "; ".join(f"{c}: {g[c]!r} -> {m[c]!r}" for c in cols if g[c] != m[c]) + f"   [{list(g.values())[:2]}]")
        for r in (gone[len(more):] + more[len(gone):])[:3]: say.append("    only one side: " + r[:300])
    return "\n".join(say)
