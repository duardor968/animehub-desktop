"""The release and the API as the installed app looks for them, on this machine: the hosts file sends
their names here and the runner trusts this certificate. Synthetic data only."""
import datetime as dt, json, os, pathlib, re, ssl, subprocess, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit, unquote

HOSTS = ["github.com", "release-assets.githubusercontent.com", "animehub-api.duardo.dev", "pixeldrain.com"]
VIDEO = b"\0\0\0\x18ftypmp42" + bytes(40_000_000)

def certificate(folder):
    from cryptography import x509
    from cryptography.x509.oid import NameOID, ExtendedKeyUsageOID
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    now = dt.datetime.now(dt.timezone.utc)
    name = lambda n: x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, n)])
    ca_key, key = (rsa.generate_private_key(65537, 2048) for _ in range(2))
    base = lambda subject, k: (x509.CertificateBuilder().subject_name(name(subject)).issuer_name(name("Rehearsal CA"))
        .public_key(k.public_key()).serial_number(x509.random_serial_number())
        .not_valid_before(now - dt.timedelta(days=1)).not_valid_after(now + dt.timedelta(days=3)))
    ca = base("Rehearsal CA", ca_key).add_extension(x509.BasicConstraints(True, None), True).sign(ca_key, hashes.SHA256())
    leaf = (base("github.com", key).add_extension(x509.SubjectAlternativeName([x509.DNSName(h) for h in HOSTS]), False)
        .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), False).sign(ca_key, hashes.SHA256()))
    pem = serialization.Encoding.PEM
    (folder / "ca.crt").write_bytes(ca.public_bytes(pem))
    (folder / "site.pem").write_bytes(leaf.public_bytes(pem) + key.private_bytes(pem,
        serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))

class Net:
    def __init__(self, folder, assets, notes, version="1.0.0"):
        self.assets, self.version, self.notes = pathlib.Path(assets), version, notes
        self.log, self.sent = [], {}
        self.cut_after = None      # bytes of the package before the connection drops
        self.down = False          # nothing answers
        self.rate = None           # bytes per second of the package
        self.video_rate = 400_000
        self.release = True
        certificate(folder)
        handler = type("H", (Handler,), {"net": self})
        self.http = ThreadingHTTPServer(("127.0.0.1", 443), handler)
        self.http.daemon_threads = True
        self.http.handle_error = lambda *_: None
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(folder / "site.pem")
        self.http.socket = tls.wrap_socket(self.http.socket, server_side=True, do_handshake_on_connect=False)
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def latest(self):
        base = f"https://github.com/duardor968/animehub-desktop/releases/download/v{self.version}/"
        name = {"win64": "update-win64.json", "linuxX64": "update-linux-x64.json"}
        return {"data": {"version": self.version, "tag": f"v{self.version}", "channel": "stable",
            "publishedAt": "2026-12-26T12:00:00.000Z", "notes": self.notes,
            "releaseUrl": f"https://github.com/duardor968/animehub-desktop/releases/tag/v{self.version}",
            "paused": False, "minSupportedVersion": None, "assets": {},
            "manifests": {k: {"url": base + f, "envelope": json.loads((self.assets / f).read_text())}
                          for k, f in name.items() if (self.assets / f).exists()}}}

class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *_): pass
    def reply(self, status, body=b"", **headers):
        body = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        for k, v in headers.items(): self.send_header(k.replace("_", "-"), v)
        self.end_headers()
        if self.command != "HEAD": self.wfile.write(body)
    def file(self, data, name, rate, cut):
        start, end = 0, len(data) - 1
        if m := re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range") or ""):
            start, end = int(m[1]), int(m[2] or end)
        self.send_response(206 if m else 200)
        self.send_header("Content-Length", str(end - start + 1))
        self.send_header("Accept-Ranges", "bytes")
        if m: self.send_header("Content-Range", f"bytes {start}-{end}/{len(data)}")
        self.end_headers()
        if self.command == "HEAD": return
        for at in range(start, end + 1, 65536):
            if self.net.down or (cut and self.net.cut_after is not None and self.net.sent.get(name, 0) >= self.net.cut_after):
                self.close_connection = True
                self.connection.close()
                return
            part = data[at:min(at + 65536, end + 1)]
            self.wfile.write(part)
            self.net.sent[name] = self.net.sent.get(name, 0) + len(part)
            if rate: time.sleep(len(part) / rate)
    def any(self):
        net, host = self.net, (self.headers.get("Host") or "").split(":")[0]
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        path = unquote(urlsplit(self.path).path)
        net.log.append(f"{time.strftime('%H:%M:%S')} {self.command} {host}{path} {self.headers.get('Range') or ''}")
        if net.down:
            self.close_connection = True; self.connection.close(); return
        if host == "animehub-api.duardo.dev":
            if path == "/api/v1/desktop/releases/latest" and net.release: return self.reply(200, net.latest(), Content_Type="application/json")
            if m := re.fullmatch(r"/api/v1/anime/([^/]+)/downloads/resolve", path):
                asked = json.loads(body)["episodeNumbers"]
                return self.reply(200, {"data": {"packageName": m[1], "episodes": [{"episodeNumber": n, "audio": "SUB", "errorCode": None,
                    "links": [{"provider": "PIXELDRAIN", "url": f"https://pixeldrain.com/u/{m[1]}-{n}"}]} for n in asked]}}, Content_Type="application/json")
            return self.reply(503, {"title": "Service Unavailable", "status": 503, "detail": "rehearsal"}, Content_Type="application/problem+json")
        if host == "github.com":
            m = re.fullmatch(r"/duardor968/animehub-desktop/releases/(?:download/v([\d.]+)|latest/download)/([\w.-]+)", path)
            if m and (net.assets / m[2]).exists():
                return self.reply(302, Location=f"https://release-assets.githubusercontent.com/{m[2]}")
            return self.reply(404)
        if host == "release-assets.githubusercontent.com":
            f = net.assets / path.strip("/")
            return self.file(f.read_bytes(), f.name, net.rate, True) if f.exists() else self.reply(404)
        if host == "pixeldrain.com":
            if path.endswith("/info"): return self.reply(200, {"success": True, "name": "video.mp4", "size": len(VIDEO)}, Content_Type="application/json")
            return self.file(VIDEO, "video", net.video_rate, False)
        self.reply(404)
    do_GET = do_HEAD = do_POST = do_PUT = do_DELETE = any
