"""The network of the smoke walks: the API, the pictures and the file hosts, all on loopback.
Each run has its own address (/<run>/…), so runs in parallel never share a fault nor a file."""

import json
import math
import re
import struct
import sys
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlsplit

from anilist import AniList
from fixture import CLIP, Answers, Library, iso

SIZES = {"poster": (300, 450), "backdrop": (960, 540), "episode": (320, 180)}


def png(width, height, rows):
    chunk = lambda kind, data: (
        struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    )
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + row for row in rows), 6))
        + chunk(b"IEND", b"")
    )


def picture(kind, name):
    """A landscape of its own for each name: a sky, a sun and two hills. Drawn by rows, so it
    costs a few milliseconds and nothing in the repository."""
    width, height = SIZES[kind]
    seed = zlib.crc32(re.sub(r"-\d$", "", name).encode()) if kind == "episode" else zlib.crc32(
        name.encode()
    )
    turn = int(name[-1]) if kind == "episode" else 0

    def tone(hue, light):
        return tuple(
            round(255 * light * (0.62 + 0.38 * math.cos(2 * math.pi * (hue - part / 3))))
            for part in range(3)
        )

    hue = seed % 360 / 360
    high, low = tone(hue, 0.30), tone(hue + 0.12, 0.85)
    sun, far, near = tone(hue + 0.45, 1.0), tone(hue + 0.05, 0.38), tone(hue, 0.16)
    size = min(width, height)
    sun_x = width * (0.25 + (seed >> 9) % 50 / 100 + turn * 0.06)
    sun_y = height * (0.24 + (seed >> 15) % 20 / 100)
    radius = size * (0.13 + (seed >> 20) % 8 / 100)

    # Where each hill starts in every column, by row: the ground only grows on the way down.
    starts = [[] for _ in range(height)]
    for hill, (base, swing, waves) in enumerate(((0.68, 0.07, 2.3), (0.83, 0.05, 3.1)), 1):
        for x in range(width):
            top = base + swing * math.sin(waves * math.pi * x / width + seed % 7 + turn)
            starts[int(height * top)].append((x, hill))
    ground = bytearray(width)
    rows = []
    for y in range(height):
        mix = y / height
        row = bytearray(bytes(round(a + (b - a) * mix) for a, b in zip(high, low)) * width)
        half = radius * radius - (y - sun_y) ** 2
        if half > 0:
            reach = math.sqrt(half)
            left, right = max(0, round(sun_x - reach)), min(width, round(sun_x + reach))
            row[left * 3 : right * 3] = bytes(sun) * (right - left)
        for x, hill in starts[y]:
            ground[x] = hill
        for hill, colour in ((1, far), (2, near)):
            for span in re.finditer(bytes([hill]) + b"+", ground):
                left, right = span.span()
                row[left * 3 : right * 3] = bytes(colour) * (right - left)
        rows.append(bytes(row))
    return png(width, height, rows)


class Run:
    """What one run of the app gets from the network, and what it asked for."""

    def __init__(self, server, name, library):
        self.base = f"{server.url}{name}/"
        self.api = f"{self.base}api/v1/"
        self.answers = Answers(library, f"{server.url}art/")
        self.library = library
        self.broken = False  # every answer of the API is an error
        self.away = False  # as without a connection: no answer, and nothing more of the files
        self.lag = 0  # seconds the search's suggestions take to come
        self.links = {}  # (slug, number) -> [(provider, id)]; missing: a file that arrives
        self.files = {}  # Pixeldrain id -> "gone"; missing: a file that arrives
        self.gate = threading.Event()  # closed, a file stops half way until it opens
        self.gate.set()
        self.mega_wait = 7560  # seconds MEGA asks to wait: its quota is spent
        self.linked = True  # devices linked to this PC
        self.anilist = AniList(library, self.answers.art)
        self.environment = {}  # what this run's app gets besides


class Server:
    def __init__(self):
        self.runs = {}
        self.pictures = {}
        self.lock = threading.Lock()
        handler = type("Handler", (_Handler,), {"owner": self})
        self.http = _Quiet(("127.0.0.1", 0), handler)
        self.url = f"http://127.0.0.1:{self.http.server_port}/"
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def run(self, name, library):
        self.runs[name] = Run(self, name, library)
        return self.runs[name]

    def picture(self, kind, name):
        with self.lock:
            if (kind, name) not in self.pictures:
                self.pictures[kind, name] = picture(kind, name)
            return self.pictures[kind, name]

    def close(self):
        for run in self.runs.values():
            run.gate.set()
        self.http.shutdown()
        self.http.server_close()


class _Quiet(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 128  # every app asks at once when a run starts; the default drops some

    def handle_error(self, request, client_address):
        # The app leaving in the middle of an answer (a pause, its own end) is no fault.
        if not isinstance(sys.exception(), ConnectionError):
            super().handle_error(request, client_address)


class _Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    owner = None

    def log_message(self, *_):
        pass

    def reply(self, status, body=b"", kind="application/json", **headers):
        if not isinstance(body, bytes):
            body = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        for name, value in headers.items():
            self.send_header(name.replace("_", "-"), value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def problem(self, status, title, detail):
        self.reply(
            status, {"title": title, "status": status, "detail": detail}, "application/problem+json"
        )

    def handle_any(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""
        address = urlsplit(self.path)
        parts = unquote(address.path).strip("/").split("/")
        query = parse_qs(address.query)
        if parts[0] == "art" and len(parts) == 3 and parts[1] in SIZES:
            name = parts[2].removesuffix(".png")
            if name.startswith("missing"):
                self.reply(404)
            else:
                self.reply(
                    200, self.owner.picture(parts[1], name), "image/png",
                    Cache_Control="public, max-age=31536000, immutable",
                )
            return
        run = self.owner.runs.get(parts[0])
        if not run:
            self.reply(404)
        elif parts[1:3] == ["api", "v1"]:
            if run.away:
                self.close_connection = True
            elif run.broken:
                self.problem(500, "Internal Server Error", "Unexpected error.")
            elif parts[3:4] == ["remote"]:
                self.remote(run, parts[4:], body)
            else:
                self.api(run, "/".join(parts[3:]), query, body)
        elif parts[1:] == ["anilist"]:
            status, answer = run.anilist.answer(self.headers, body)
            self.reply(status, answer, X_RateLimit_Limit="6000", X_RateLimit_Remaining="59")
        elif parts[1:2] == ["mega"]:
            self.reply(200, [{"e": -17, "tl": run.mega_wait}])
        elif parts[1:4] == ["pixeldrain", "api", "file"] and len(parts) >= 5:
            self.pixeldrain(run, parts[4], info=parts[5:] == ["info"])
        else:
            self.reply(404)

    do_GET = do_HEAD = do_POST = do_PUT = do_DELETE = handle_any

    def api(self, run, path, query, body):
        parts = path.split("/")
        if self.command == "POST" and parts[-2:] == ["downloads", "resolve"]:
            work = run.library.by_slug.get(parts[1])
            if not work:
                self.problem(404, "Not Found", "Anime not found.")
                return
            asked = json.loads(body)["episodeNumbers"]
            hosts = {"MEGA": "https://mega.nz/file/", "PIXELDRAIN": "https://pixeldrain.com/u/"}
            self.reply(
                200,
                {
                    "data": {
                        "packageName": work["title"],
                        "episodes": [
                            {
                                "episodeNumber": number,
                                "audio": "SUB",
                                "errorCode": None,
                                "links": [
                                    {"provider": provider, "url": hosts[provider] + name}
                                    for provider, name in run.links.get(
                                        (work["slug"], number),
                                        [("PIXELDRAIN", f"f{work['id']}-{number}")],
                                    )
                                ],
                            }
                            for number in asked
                        ],
                    }
                },
            )
            return
        if path == "catalog/suggestions":
            time.sleep(run.lag)
        answer = run.answers.get(path, query)
        if answer is None:
            self.problem(404, "Not Found", "Anime not found.")
        else:
            self.reply(200, answer)

    def pixeldrain(self, run, name, info):
        if run.files.get(name) == "gone":
            self.reply(404, {"success": False, "value": "not_found"})
            return
        data = CLIP.read_bytes()
        if info:
            self.reply(200, {"success": True, "name": "video.mp4", "size": len(data)})
            return
        start = 0
        if asked := re.match(r"bytes=(\d+)-", self.headers.get("Range") or ""):
            start = int(asked[1])
        self.send_response(206 if start else 200)
        self.send_header("Content-Type", "video/mp4")
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(len(data) - start))
        if start:
            self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
        self.end_headers()
        if self.command == "HEAD":
            return
        sent = max(start, len(data) // 2)
        self.wfile.write(data[start:sent])
        # While the gate is closed, a byte now and then: neither finished nor given up for dead.
        while not run.gate.wait(5) and sent < len(data) - 1:
            if not run.away:
                self.wfile.write(data[sent : sent + 1])
                sent += 1
        self.wfile.write(data[sent:])

    def remote(self, run, parts, body):
        links = [
            {"id": "phone", "name": "Móvil de prueba", "createdAt": "2026-02-02T19:20:00.000Z"},
            {"id": "tablet", "name": "Tableta", "createdAt": "2026-03-10T08:05:00.000Z"},
        ]
        if parts == ["devices"]:
            self.reply(200, {"id": "smoke-device", "token": "smoke"})
        elif parts[2:] == ["profiles"]:
            self.reply(200, {"revision": json.loads(body)["revision"]})
        elif parts[2:] == ["pairing"]:
            self.reply(200, {"code": "K7M4QX", "expiresAt": iso(run.library.now.replace(minute=50))})
        elif parts[2:] == ["links"]:
            self.reply(200, {"links": links if run.linked else []})
        elif parts[2:] == ["inbox"]:
            self.reply(200, {"requests": []})
        elif parts[2:] == ["events"]:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(b": open\n\n")
            self.wfile.flush()
            time.sleep(120)
            self.close_connection = True
        else:
            self.reply(200, {})


if __name__ == "__main__":  # python tests/smoke/server.py: the address and a look at the API
    server = Server()
    print(server.run("demo", Library()).api)
    threading.Event().wait()
