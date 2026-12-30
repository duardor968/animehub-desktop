"""The synthetic library of the smoke walks: library.json turned into a profile the app opens and
into what the API would answer about the same works. No real person's data, no real anime."""

import hashlib
import json
import os
import re
import shutil
import sqlite3
import sys
import unicodedata
from datetime import datetime, timedelta, timezone
from pathlib import Path
from urllib.parse import quote

HERE = Path(__file__).resolve().parent
CLIP = HERE.parent / "fixtures" / "media" / "clip.mp4"
# A JDownloader that is installed but never answers, whatever this PC has.
JDOWNLOADER = {"jdownloader/executable": CLIP.as_posix()}
MB = 1024 * 1024
DAY = timedelta(days=1)
# The states the catalog is asked for, as the API takes them.
STATUSES = {
    "emision": ("AIRING",),
    "finalizado": ("FINISHED",),
    "proximamente": ("UPCOMING", "PAUSED"),
}


def slugify(text):
    plain = unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode()
    return re.sub(r"[^a-z0-9]+", "-", plain.lower()).strip("-")


def numbers(text):
    """"1-3" is 1, 2, 3; "7" is 7; None is nothing."""
    if not text:
        return []
    first, _, last = text.partition("-")
    return list(range(int(first), int(last or first) + 1))


def iso(moment):
    return moment.strftime("%Y-%m-%dT%H:%M:%S.000Z")


def ms(moment):
    return int(moment.timestamp() * 1000)


def label(number):
    """An episode number as the app writes it in a file name."""
    return f"{number:02d}" if number == int(number) else f"{number:04.1f}"


def speeds(times=1, native=True, jd=True, last=180):
    """The speed of the `last` seconds as Descargas reads it, every two: how long ago, the total and
    AnimeHub's own in bytes per second. It goes as real downloads do, in bursts and falls, with a
    stop and JDownloader for a while."""
    parts = [(22, 7.8, 0), (17, 4.3, 0), (6, 0.7, 0), (7, 0, 0), (21, 5.6, 2.3), (19, 3.2, 2.9),
             (10, 8.4, 1.3), (20, 5.1, 0), (9, 1.3, 0), (16, 3.4, 0)]  # fmt: skip
    wanted = [part[1:] for part in parts for _ in range(part[0])]
    seed, own, other, readings = 20261224, 0, 0, []

    def swing():
        nonlocal seed
        seed = seed * 16807 % 2147483647
        return seed / 2147483647 - 0.5

    for second in range(180):
        fast, added = wanted[(65 + second) % len(wanted)]
        own += (fast - own) * (0.55 if fast < own else 0.38) + (swing() * fast * 0.42 if fast else 0)
        other += (added - other) * 0.45 + (swing() * 0.7 if added else 0)
        own, other = own if own >= 0.04 else 0, other if other >= 0.05 else 0
        ago = 179 - second
        if ago % 2 == 0 and ago <= last:
            mine, theirs = (round(part * times * 1e6) for part in (own * native, other * jd))
            readings.append([ago, mine + theirs, mine])
    return readings


class Library:
    """library.json with everything it leaves to its defaults worked out."""

    def __init__(self, count=None, queue=False):
        data = json.loads((HERE / "library.json").read_text(encoding="utf-8"))
        self.now = datetime.fromisoformat(data["now"])
        self.genres = data["genres"]
        self.downloads = data["downloads"]
        self.later = data["later"]  # only of who asks for it: leave_for_later()
        self.history = data["history"]
        self.works = [self._work(index, work, data) for index, work in enumerate(data["works"])]
        if count == 1:
            self.works = [work for work in self.works if work["files"] and work["watching"]][:1]
            self.downloads = []
        elif count:
            self.downloads = []
            self._grow(count)
            self.history += self._years()
            if queue:
                self._fill_queue()
        self.by_title = {work["title"]: work for work in self.works}
        self.by_slug = {work["slug"]: work for work in self.works}

    def _work(self, index, work, data):
        known = work.get("known", work.get("episodes", 0))
        status = work.get("status", "FINISHED")
        aired = work.get("aired")
        latest = (
            datetime.fromisoformat(aired).replace(tzinfo=timezone.utc)
            if aired
            else datetime(work["year"], 1, 8, 15, tzinfo=timezone.utc) + 7 * DAY * known
        )
        episodes = {
            number: latest - 7 * DAY * (known - number) for number in range(1, known + 1)
        }
        if extra := work.get("extra"):
            episodes[extra] = episodes[int(extra)] + DAY
        slug = slugify(work["title"])
        art = work.get("art")
        return {
            "id": str(1000 + index),
            "slug": slug,
            "title": work["title"],
            "franchise": work.get("franchise"),
            "kind": work.get("kind", "TV Anime"),
            "year": work["year"],
            "status": status,
            "total": work.get("episodes"),
            "episodes": dict(sorted(episodes.items())),
            "airing": latest if status == "AIRING" else None,
            "finale": work.get("finale", False),
            "library": work.get("library", True),
            "favorite": work.get("favorite", False),
            "archived": work.get("archived", False),
            "mature": work.get("mature", False),
            "autoDownload": work.get("autoDownload", False),
            "watched": numbers(work.get("watched")),
            "watching": work.get("watching"),
            "files": numbers(work.get("files")),
            "new": numbers(work.get("new")),
            "genres": [data["genres"][genre] for genre in work["genres"]],
            "synopsis": ""
            if work.get("synopsis") is False
            else data["synopses"][index % len(data["synopses"])],
            "art": None if art == "none" else "missing" if art == "missing" else slug,
        }

    def _grow(self, count):
        """Variations of the finished works, up to `count`, for the library that never ends."""
        models = [work for work in self.works if work["status"] == "FINISHED" and work["library"]]
        for index in range(count - sum(work["library"] for work in self.works)):
            model = models[index % len(models)]
            title = f"{model['title']} · {index // len(models) + 2}"
            self.works.append(
                {
                    **model,
                    "id": str(5000 + index),
                    "title": title,
                    "slug": f"{model['slug']}-v{index // len(models) + 2}",
                    "franchise": None,
                    "archived": False,
                    "files": [],
                    "watching": None,
                }
            )

    def _years(self, lines=20_000):
        """A history that never ends: an episode every three hours, back for some seven years."""
        seen = [work for work in self.works if work["library"] and len(work["watched"]) > 3]
        last = self.now.replace(tzinfo=None) - 5 * DAY
        return [
            {
                "work": seen[turn % len(seen)]["title"],
                "episodes": str(seen[turn % len(seen)]["watched"][turn // len(seen) % 4]),
                "at": (last - timedelta(hours=3.1 * turn)).isoformat(timespec="seconds"),
                "minutes": 20 + turn % 7,
            }
            for turn in range(lines)
        ]

    def viewings(self):
        """What was played or marked, a row per episode: work, number and the columns of `viewing`."""
        rows = []
        for line in self.history:
            work = self.by_title.get(line["work"])
            if not work or not work["library"]:
                continue
            at = datetime.fromisoformat(line["at"]).replace(tzinfo=timezone.utc)
            marked = line.get("by") == "marked"
            played = 0 if marked else int(line["minutes"] * 60_000)
            for turn, number in enumerate(numbers(line["episodes"])):
                started = ms(at) + (0 if marked else int(turn * line.get("every", 1) * 3_600_000))
                rows.append(
                    (
                        work["slug"], number, "marked" if marked else "player",
                        started, started + played, played, not line.get("left", False),
                    )  # fmt: skip
                )
        return sorted(rows, key=lambda row: row[4])

    def _fill_queue(self):
        """A thousand episodes: one series of 180 on top, 40 more in line and 60 finished."""
        works = [work for work in self.works if work["library"] and len(work["episodes"]) >= 10]
        longest = max(works, key=lambda work: len(work["episodes"]))
        rest = [work for work in works if work is not longest][:100]

        def add(work, episodes, state, **more):
            self.downloads.append({"work": work["title"], "episodes": episodes, "state": state, **more})

        add(longest, "1", "downloading", provider="MEGA", size=310, done=0.4)
        add(longest, f"2-{min(180, len(longest['episodes']))}", "queued")
        for work in rest[:40]:
            add(work, "1-10", "queued")
        for index, work in enumerate(rest[40:]):
            add(work, "1-10", "completed", provider="PIXELDRAIN", size=320, finished=index + 2)

    def related(self, work):
        """The other works of its franchise with how each relates to it."""
        if not work["franchise"]:
            return []
        members = [each for each in self.works if each["franchise"] == work["franchise"]]
        at = members.index(work)
        return [
            (
                "SIDE_STORY"
                if other["kind"] != "TV Anime"
                else "PREQUEL"
                if index < at
                else "SEQUEL",
                other,
            )
            for index, other in enumerate(members)
            if other is not work
        ]


class Answers:
    """The public API over a Library, in the shapes of tests/fixtures/api."""

    PER_PAGE = 20

    def __init__(self, library, art):
        self.library = library
        self.art = art  # base URL of the pictures
        self.years = list(range(2014, 2027))  # the ones the catalogue has, as its filter offers them

    def picture(self, kind, work, number=None):
        if not work["art"]:
            return None
        part = "" if number is None else f"-{int(number) % 4}"
        return f"{self.art}{kind}/{work['art']}{part}.png"

    @staticmethod
    def category(name):
        slug = slugify(name)
        return {"id": slug, "name": name, "slug": slug}

    def summary(self, work):
        return {
            "id": work["id"],
            "slug": work["slug"],
            "title": work["title"],
            "synopsis": work["synopsis"] or None,
            "posterUrl": self.picture("poster", work),
            "backdropUrl": self.picture("backdrop", work),
            "backdropSrcSet": None,
            "category": self.category(work["kind"]),
            "status": work["status"],
            "startDate": f"{work['year']}-01-08T00:00:00.000Z",
            "mature": work["mature"],
        }

    def episode(self, work, number):
        return {
            "id": f"{work['id']}-{number}",
            "number": number,
            "title": None,
            "imageUrl": self.picture("episode", work, number),
            "publishedAt": iso(work["episodes"][number]),
        }

    def detail(self, work):
        return {
            **self.summary(work),
            "alternativeTitle": None,
            "trailerUrl": None,
            "endDate": None,
            "nextEpisodeAt": None,
            "episodeCount": work["total"],
            "score": 7.5 + int(work["id"]) % 20 / 10,
            "votes": 1200 + int(work["id"]),
            "sourceUrl": f"https://example.org/media/{work['slug']}",
            "genres": [self.category(genre) for genre in work["genres"]],
            "relations": [
                {"kind": kind, "position": index, "anime": self.summary(other)}
                for index, (kind, other) in enumerate(self.library.related(work))
            ],
            "incomingRelations": [],
        }

    def meta(self, **more):
        return {
            "fetchedAt": iso(self.library.now),
            "nextRefreshAt": iso(self.library.now + timedelta(minutes=30)),
            "stale": False,
            **more,
        }

    def get(self, path, query):
        """What GET <path> answers, or None if there is nothing there."""
        works = self.library.works
        first = lambda key, default="": query.get(key, [default])[0]
        parts = path.strip("/").split("/")
        if path == "home":
            aired = sorted(
                (w for w in works if w["airing"]), key=lambda w: w["airing"], reverse=True
            )
            return {
                "data": {
                    "featured": [
                        {
                            **self.summary(work),
                            "genres": [self.category(genre) for genre in work["genres"]],
                            "episodeCount": work["total"],
                            "trailerUrl": None,
                        }
                        for work in works[:5]
                    ],
                    "recentEpisodes": [
                        {
                            "anime": self.summary(work),
                            "episode": self.episode(work, max(work["episodes"])),
                        }
                        for work in aired[:12]
                    ],
                    "recentAnime": [self.summary(work) for work in works[-12:]],
                },
                "meta": self.meta(),
            }
        if path == "schedule":
            return {
                "data": [
                    {
                        "anime": self.summary(work),
                        "latestEpisode": self.episode(work, max(work["episodes"])),
                        "basisPublishedAt": iso(work["airing"]),
                        "isFinalEpisode": work["finale"],
                    }
                    for work in works
                    if work["airing"]
                ],
                "meta": self.meta(),
            }
        if path == "catalog/suggestions":
            wanted = slugify(first("q"))
            return {"data": [self.summary(w) for w in works if wanted in w["slug"]][:8]}
        if path == "catalog":
            return self.catalog(query, first)
        if path == "anime/changes":
            # Nothing changes in a fixed day; the API answers in half hours.
            now = self.library.now
            until = iso(now.replace(minute=now.minute // 30 * 30, second=0))
            known = first("since") > iso(now - timedelta(days=30))
            return {
                "data": [],
                "meta": {"since": first("since"), "until": until, "complete": known},
            }
        if len(parts) >= 2 and parts[0] == "anime" and parts[1] in self.library.by_slug:
            work = self.library.by_slug[parts[1]]
            if len(parts) == 2:
                return {"data": self.detail(work), "meta": self.meta()}
            if parts[2] == "episodes":
                known = list(work["episodes"])
                page = int(first("page", "1"))
                return {
                    "data": [
                        self.episode(work, number) for number in known[(page - 1) * 50 : page * 50]
                    ],
                    "meta": {
                        "page": page,
                        "perPage": 50,
                        "totalPages": max(1, -(-len(known) // 50)),
                        "totalRecords": len(known),
                        "firstNumber": known[0] if known else None,
                        "lastNumber": known[-1] if known else None,
                    },
                }
        return None

    def catalog(self, query, first):
        found = [
            work
            for work in self.library.works
            if slugify(first("search")) in work["slug"]
            and (not query.get("category") or slugify(work["kind"]) in query["category"])
            and set(query.get("genre", [])) <= {slugify(genre) for genre in work["genres"]}
            and (not query.get("status") or work["status"] in STATUSES[first("status")])
            and int(first("minYear", "0")) <= work["year"] <= int(first("maxYear", "9999"))
            and work["slug"].startswith(first("letter").lower())
        ]
        if first("order") == "title":
            found.sort(key=lambda work: work["slug"])
        page = int(first("page", "1"))
        return {
            "data": [
                self.summary(work)
                for work in found[(page - 1) * self.PER_PAGE : page * self.PER_PAGE]
            ],
            "meta": self.meta(
                page=page,
                perPage=self.PER_PAGE,
                totalPages=max(1, -(-len(found) // self.PER_PAGE)),
                totalRecords=len(found),
                capped=False,
                categories=[
                    self.category(name)
                    for name in ("TV Anime", "Película", "OVA", "Especial", "ONA")
                ],
                genres=[self.category(name) for name in self.library.genres],
                years=self.years,
            ),
        }


def write_profile(template, folder, library, answers, downloads=True, settings=None):
    """A profile in `folder` from `template`, the empty one the app itself created: the schema
    is always the one of the build under test."""
    folder.mkdir(parents=True)
    shutil.copy(template / "library.sqlite3", folder / "library.sqlite3")
    now = library.now
    with sqlite3.connect(folder / "library.sqlite3") as db:
        db.execute("PRAGMA foreign_keys = ON")

        def insert(table, **values):
            return db.execute(
                f"INSERT INTO {table} ({', '.join(values)}) VALUES ({', '.join('?' * len(values))})",
                list(values.values()),
            ).lastrowid

        def path(work, number):
            name = work["title"].replace(":", "")[:60].strip()
            return folder / "downloads" / name / f"{name} - {label(number)}.mp4"

        def add_file(work, number, size):
            file = path(work, number)
            file.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(CLIP, file)
            media = insert(
                "media_file", path=file.as_posix(), path_key=file.as_posix().casefold(), size=size
            )
            insert("episode_file", slug=work["slug"], number=number, file_id=media)

        kept = [work for work in library.works if work["library"]]
        for index, work in enumerate(kept):
            seen = work["watched"] or work["watching"]
            insert(
                "anime",
                slug=work["slug"],
                title=work["title"],
                synopsis=work["synopsis"],
                poster_url=answers.picture("poster", work) or "",
                backdrop_url=answers.picture("backdrop", work) or "",
                category=work["kind"],
                status=work["status"],
                episode_count=work["total"],
                genres=", ".join(work["genres"]),
                start_year=work["year"],
                in_library=1,
                added_at=ms(now - (len(kept) - index) * DAY),
                favorite=work["favorite"],
                archived=work["archived"],
                auto_download=work["autoDownload"],
                last_activity_at=ms(now - timedelta(hours=7 * index + 2)) if seen else None,
                refreshed_at=ms(now - timedelta(hours=1)),
                episodes_synced_at=ms(now - timedelta(hours=1)),
            )
            watching = work["watching"] or [None, 0, 0]
            for number, published in work["episodes"].items():
                watched = int(number) in work["watched"]
                current = number == watching[0]
                insert(
                    "episode",
                    slug=work["slug"],
                    number=number,
                    source_episode_id=f"{work['id']}-{number}",
                    image_url=answers.picture("episode", work, number) or "",
                    published_at=ms(published),
                    known_at=ms(published),
                    is_new=number in work["new"],
                    state=2 if watched else 1 if current else 0,
                    position_ms=watching[1] * 1000 if current else 0,
                    duration_ms=watching[2] * 1000 if current else 0,
                    state_at=ms(now - timedelta(hours=7 * index + 2)) if watched or current else None,
                )
            for number in work["files"]:
                add_file(work, number, (290 + int(work["id"]) % 9 * 17 + number % 5 * 8) * MB)

        db.executemany(
            "INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, finished)"
            " VALUES (?, ?, ?, ?, ?, ?, ?)",
            [row for row in library.viewings() if row[3] <= ms(now)],
        )
        for name in dict.fromkeys(work["franchise"] for work in kept if work["franchise"]):
            members = [work for work in kept if work["franchise"] == name]
            franchise = insert("franchise", title=name)
            for work in members:
                insert("franchise_member", franchise_id=franchise, slug=work["slug"])
                for kind, other in library.related(work):
                    if other["library"]:
                        insert(
                            "anime_relation",
                            source_slug=work["slug"],
                            target_slug=other["slug"],
                            kind=kind,
                        )

        order = 0
        for row in library.downloads if downloads else []:
            work = library.by_title[row["work"]]
            for number in numbers(row["episodes"]):
                order += 1
                size = row.get("size", 0) * MB
                finished = row.get("finished")
                insert(
                    "download",
                    slug=work["slug"],
                    number=number,
                    anime_title=work["title"],
                    origin=row.get("origin", "manual"),
                    state=row["state"],
                    provider=row.get("provider"),
                    source_id=f"demo{order:04d}" if row.get("provider") else None,
                    target_path=path(work, number).as_posix(),
                    bytes_done=size if finished else int(size * row.get("done", 0)),
                    bytes_total=size,
                    error_code=row.get("issue"),
                    error_detail=row.get("detail"),
                    attempts=1 if row.get("issue") else 0,
                    retry_at=ms(now + timedelta(seconds=row["retry"])) if "retry" in row else None,
                    queue_order=order,
                    created_at=ms(now - timedelta(hours=(finished or 1) + 1)),
                    updated_at=ms(now - timedelta(minutes=order)),
                    finished_at=ms(now - timedelta(hours=finished, minutes=order))
                    if finished
                    else None,
                    forced=row.get("forced", False),
                )
    db.close()
    write_settings(folder, settings or {})
    # The players of a walk show nothing and make no sound.
    (folder / "mpv").mkdir(exist_ok=True)
    (folder / "mpv" / "mpv.conf").write_text("vo=null\nao=null\n", encoding="utf-8")


def write_settings(folder, values):
    values = {
        "notifications/enabled": "false",
        "updates/mode": "manual",
        "jdownloader/endpoint": "http://127.0.0.1:9",  # never the JDownloader of this PC
        **values,
    }
    groups = {}
    for key, value in values.items():
        group, _, name = key.partition("/")
        groups.setdefault(group, []).append(f"{name.replace('/', chr(92))}={value}")
    (folder / "settings.ini").write_text(
        "\n".join(f"[{group}]\n" + "\n".join(lines) + "\n" for group, lines in groups.items()),
        encoding="utf-8",
    )


def some_files(run, profile):
    """A folder with episodes of two anime of the catalogue, and two videos of nobody."""
    folder = profile / "Anime de antes"
    folder.mkdir()
    for name in ("Hoshikuzu Ferry - 01", "Hoshikuzu Ferry - 02", "Kinmokusei - 01", "Vacaciones", "Nadie - 03"):
        (folder / f"{name}.mp4").write_bytes(b"video")


def write_playlist(folder, episodes):
    """The playlist of a profile already written, in order: (title of the work, episode)."""
    with sqlite3.connect(folder / "library.sqlite3") as db:
        db.executemany(
            "INSERT INTO up_next (position, slug, number, added_at) VALUES (?, ?, ?, 1)",
            [(turn * 1024, slugify(title), number) for turn, (title, number) in enumerate(episodes, 1)],
        )
    db.close()


def leave_for_later(run, profile, works=None):
    """For `prepare`: «Más tarde» in Descargas as library.json says, or only some of its works."""
    library = run.library
    with sqlite3.connect(profile / "library.sqlite3") as db:
        order = db.execute("SELECT COALESCE(MAX(queue_order), 0) FROM download").fetchone()[0]
        for row in library.later:
            if works is not None and row["work"] not in works:
                continue
            slug = library.by_title[row["work"]]["slug"]
            for number in numbers(row["episodes"]):
                order += 1
                folder = profile / "downloads" / slug
                db.execute(
                    "INSERT INTO download (slug, number, anime_title, state, paused_with_all, target_path, bytes_total,"
                    " queue_order, created_at, updated_at) VALUES (?, ?, ?, 'paused', 2, ?, ?, ?, ?, ?)",
                    [slug, number, row["work"], (folder / f"{slug} - {label(number)}.mp4").as_posix(),
                     row["size"] * MB, order, ms(library.now), ms(library.now)],
                )  # fmt: skip
    db.close()


def queue_more_than_fits(run, profile):
    """For `prepare`: an episode in the queue of a size that no disk has room for."""
    slug = run.library.by_title["Kinmokusei"]["slug"]
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute(
            "INSERT INTO download (slug, number, anime_title, state, target_path, bytes_total, queue_order, created_at,"
            " updated_at) VALUES (?, 1, 'Kinmokusei', 'queued', ?, ?, 1, ?, ?)",
            [slug, (profile / "downloads" / slug / f"{slug} - 01.mp4").as_posix(), 10**12,
             ms(run.library.now), ms(run.library.now)],
        )  # fmt: skip
    db.close()


def link_device(folder):
    """A PC already linked: its identity lives in the profile, as in every test profile."""
    (folder / "remote-credential.json").write_text(
        json.dumps({"id": "smoke-device", "token": "smoke"}), encoding="utf-8"
    )
    (folder / "remote-journal.json").write_text(
        json.dumps({"deviceName": "PC del salón", "requests": {}}), encoding="utf-8"
    )


def true_sizes(_run, profile):
    """Every video as large as its file is, not as an episode would be."""
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute("UPDATE media_file SET size = ?", [CLIP.stat().st_size])
    db.close()


def move_videos(profile, *titles):
    """Their videos are in another folder now, beside one of nobody's and without the last one."""
    true_sizes(None, profile)  # they are known by it
    for title in titles:
        folder = profile / "Otro disco" / title
        folder.parent.mkdir(exist_ok=True)
        shutil.move(profile / "downloads" / title, folder)
        sorted(folder.iterdir())[-1].unlink()
    shutil.copy(CLIP, profile / "Otro disco" / "Vacaciones en la playa.mp4")


def lose_videos(_run, profile):
    """The folder of the downloads is there, and all it had is in another one."""
    true_sizes(None, profile)  # they are known by it
    (profile / "downloads").rename(profile / "gone")
    (profile / "downloads").mkdir()


def take_disk(run, profile):
    """The downloads are on another disk, by a link in their place, and it is not there."""
    true_sizes(run, profile)
    disk = profile / "Disco"
    (profile / "downloads").rename(disk)
    if sys.platform == "win32":
        import _winapi

        _winapi.CreateJunction(str(disk), str(profile / "downloads"))
    else:
        (profile / "downloads").symlink_to(disk, target_is_directory=True)
    disk.rename(profile / "Disco fuera")


def take_outer_disk(run, profile):
    """The videos are on a disk that is not there, and the folder of the downloads is on this one."""
    take_disk(run, profile)
    (profile / "downloads").rename(profile / "Externo")
    (profile / "downloads").mkdir()
    before, now = ((profile / name).as_posix() + "/" for name in ("downloads", "Externo"))
    with sqlite3.connect(profile / "library.sqlite3") as db:
        db.execute("UPDATE media_file SET path = replace(path, ?, ?), path_key = replace(path_key, ?, ?)",
                   (before, now, before.casefold(), now.casefold()))  # fmt: skip
        db.execute("UPDATE episode SET file_path = replace(file_path, ?, ?)", (before, now))
    db.close()


def other_disk(_run, profile):
    """AnimeHub knew the downloads on another disk: this one, with its videos, has their place. One
    of the series is still among the finished ones of Descargas."""
    with sqlite3.connect(profile / "library.sqlite3") as db:
        paths = [path for (path,) in db.execute(
            "SELECT DISTINCT path FROM media_file JOIN episode_file ON file_id = id")]  # fmt: skip
        db.executemany(
            "INSERT INTO maintenance (name, done_at) VALUES (?, 1)",
            [(f"volume/serial%3Aelsewhere/{(profile / 'downloads').as_posix()}",)]
            + [(f"video/serial%3Aelsewhere/{path}",) for path in paths],
        )
        db.execute(
            "INSERT INTO download (slug, number, anime_title, origin, state, target_path, bytes_done,"
            " bytes_total, attempts, queue_order, created_at, updated_at, finished_at, forced) "
            "SELECT slug, number, title, 'manual', 'completed', path, size, size, 0, number, at, at,"
            " at, 0 FROM episode_file JOIN media_file f ON f.id = file_id JOIN anime USING (slug), "
            "(SELECT MAX(state_at) AS at FROM episode) WHERE slug = 'lemon-soda-detectives'"
        )
    db.close()


def fill_disk(profile, count):
    """An episode on disk for each of the first `count` works; most of them are watched."""
    with sqlite3.connect(profile / "library.sqlite3") as db:
        slugs = db.execute("SELECT slug FROM anime WHERE in_library = 1 AND slug IN "
                           "(SELECT slug FROM episode) AND slug NOT IN "
                           "(SELECT slug FROM episode_file) LIMIT ?", [count]).fetchall()  # fmt: skip
        for index, (slug,) in enumerate(slugs):
            file = (profile / "downloads" / slug / f"{slug} - 01.mp4")
            file.parent.mkdir(parents=True)
            file.touch()
            media = db.execute(
                "INSERT INTO media_file (path, path_key, size) VALUES (?, ?, ?)",
                [file.as_posix(), file.as_posix().casefold(), (8 + index * 37 % 90) * MB],
            ).lastrowid
            db.execute(
                "INSERT INTO episode_file (slug, number, file_id) "
                "SELECT slug, MIN(number), ? FROM episode WHERE slug = ?", [media, slug],
            )  # fmt: skip
    db.close()


def connect_anilist(run, profile):
    """A copy built with the identifier of AniList, which answers here."""
    run.environment = {
        "ANIMEHUB_ANILIST_CLIENT_ID": "1",
        "ANIMEHUB_ANILIST_URL": f"{run.base}anilist",
    }


def cache_answer(folder, base, path, body, moment):
    """What the app would have saved of an answer it got at `moment`."""
    url = base + quote(path, safe="/?=&%")
    file = folder / "cache" / "api" / (hashlib.sha256(url.encode()).hexdigest() + ".json")
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(json.dumps(body), encoding="utf-8")
    os.utime(file, (moment.timestamp(), moment.timestamp()))


def versions(count):
    """The history of an app with that many versions: long, short, and the last one not out yet."""
    line = "- **Biblioteca**: los animes terminados también se actualizan, poco a poco y sin que lo notes."
    return [
        {
            "version": "1.0.0" if index == 0 else f"0.{count - index}.0",
            "date": "" if index == 0 else f"2026-{12 - index // 4:02d}-{28 - index % 4 * 7:02d}",
            "notes": "Lo que cambia, en una frase.\n\n## Mejoras\n" + "\n".join([line] * (index * 7 % 11 + 1)),
        }
        for index in range(count)
    ]
