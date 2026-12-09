"""Tests of the web remote: the HTTP server, the API, the WebSocket and the virtual-controller hub.

A real server runs on an ephemeral port in a thread, PIDEN_FAKE=1, temp PIDEN_* directories and a reader on a
real fifo. No browser here (see docs/web-remote.md for the browser check).
"""

import base64
import http.client
import io
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tarfile
import threading
import time
import unittest
import urllib.parse
import zipfile
from unittest import mock

from helpers import ROOT, Env, make_rom, sha1

from piden import web, web_api, web_auth, web_remote, web_ws

MODS = """\
[analog]
name = Analog camera
description = Free camera on the right stick.
default = off

[online]
name = Online lobby
description = Needs the net feature.
requires = net
"""

PKG_INI = "game = sm64\nversion = 1.2\nfeatures = net\n"


def tar_gz(members):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz") as tf:
        for name, data in members:
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            tf.addfile(ti, io.BytesIO(data))
    return buf.getvalue()


class WebCase(Env):
    def setUp(self):
        super().setUp()
        self.fake()
        self.write(os.path.join(self.home, "VERSION"), "0.1.0\n")
        os.makedirs(self.run_dir, 0o700)
        self.fifo_path = os.path.join(self.run_dir, "in")
        os.mkfifo(self.fifo_path)
        self.rfd = os.open(self.fifo_path, os.O_RDWR | os.O_NONBLOCK)
        self.addCleanup(self.close_reader)
        self.buf = b""
        # a small site next to the (temp) home
        site = os.path.join(self.home, "web")
        os.makedirs(os.path.join(site, "sub"))
        self.write(os.path.join(site, "index.html"), "<!doctype html><title>t</title>")
        self.write(os.path.join(site, "app.js"), "console.log(1)")
        self.write(os.path.join(site, "app.css"), "body{}")
        self.write(os.path.join(site, ".hidden.js"), "secret")
        self.write(os.path.join(site, "sub", "x.js"), "x")
        self.write(os.path.join(site, "bad name.js"), "x")
        os.symlink("/etc/passwd", os.path.join(site, "link.js"))
        self.write(os.path.join(self.tmp, "outside.js"), "outside")
        # a game with a cover, a mod and a ready binary
        d = self.add_game("sm64", mods=MODS)
        with open(os.path.join(d, "cover.png"), "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\nfake")
        self.put_binary("sm64")
        self.srv = None
        self.start_server()

    def close_reader(self):
        if self.rfd is not None:
            try:
                os.close(self.rfd)
            except OSError:
                pass
            self.rfd = None

    def start_server(self):
        self.srv = web.make_server("127.0.0.1", 0)
        self.app = self.srv.app
        self.port = self.srv.server_address[1]
        t = threading.Thread(target=self.srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        t.start()
        self.addCleanup(self.stop_server, t)

    def stop_server(self, t):
        self.app.hub.close()
        self.srv.shutdown()
        self.srv.server_close()
        t.join(2)

    # -- http helpers
    def req(self, method, path, body=None, headers=None, ctype="application/json", host=None, raw_body=False):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        h = dict(headers or {})
        data = None
        if method == "POST" or body is not None:
            if raw_body:
                data = body
            else:
                data = json.dumps(body if body is not None else {}).encode()
            if ctype and "Content-Type" not in h:
                h["Content-Type"] = ctype
        if host is not None:
            c.putrequest(method, path, skip_host=True)
            c.putheader("Host", host)
            for k, v in h.items():
                c.putheader(k, v)
            c.putheader("Content-Length", str(len(data or b"")))
            c.endheaders(data)
        else:
            c.request(method, path, body=data, headers=h)
        r = c.getresponse()
        out = r.read()
        c.close()
        return r.status, r, out

    def j(self, method, path, body=None, **kw):
        st, r, out = self.req(method, path, body, **kw)
        try:
            data = json.loads(out.decode())
        except ValueError:
            data = None
        return st, data

    def ok(self, method, path, body=None, **kw):
        st, data = self.j(method, path, body, **kw)
        self.assertEqual(st, 200, (path, st, data))
        return data

    # -- fifo helpers
    def fifo_lines(self, wait=0.2, expect=None, timeout=3.0):
        """Everything written to the fifo so far (waits `wait` s, or until `expect` lines have arrived)."""
        end = time.time() + (timeout if expect else wait)
        while time.time() < end:
            try:
                while True:
                    chunk = os.read(self.rfd, 65536)
                    if not chunk:
                        break
                    self.buf += chunk
            except BlockingIOError:
                pass
            if expect is not None and len(self.buf.split(b"\n")) - 1 >= expect:
                break
            time.sleep(0.01)
        lines = self.buf.decode().split("\n")
        self.buf = lines.pop().encode()
        return lines

    def set_state(self, text, info=None):
        self.write(os.path.join(self.run_dir, "state"), text)
        if info is not None:
            self.write(os.path.join(self.run_dir, "info"), info)

    def set_cfg(self, key, value):
        from piden import config
        config.set(key, value)
        self.app.cfg_changed()


class WS:
    """A hand-written WebSocket client."""

    def __init__(self, port, path="/ws", extra="", key=None, host=None):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=3)
        self.key = key or base64.b64encode(os.urandom(16)).decode()
        host = host or "127.0.0.1:%d" % port
        req = ("GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n%s\r\n" % (path, host, self.key, extra))
        self.s.sendall(req.encode())
        head = b""
        while b"\r\n\r\n" not in head:
            c = self.s.recv(1)
            if not c:
                break
            head += c
        self.head = head.decode("latin-1")
        self.status = int(self.head.split()[1]) if self.head else 0

    def send(self, opcode, payload=b"", mask=True, fin=True, length=None):
        b0 = (0x80 if fin else 0) | opcode
        n = len(payload) if length is None else length
        mk = 0x80 if mask else 0
        if n < 126:
            head = struct.pack("!BB", b0, mk | n)
        elif n < 65536:
            head = struct.pack("!BBH", b0, mk | 126, n)
        else:
            head = struct.pack("!BBQ", b0, mk | 127, n)
        if mask:
            m = os.urandom(4)
            payload = bytes(c ^ m[i % 4] for i, c in enumerate(payload))
            head += m
        self.s.sendall(head + payload)

    def text(self, s):
        self.send(1, s.encode())

    def recv(self, timeout=3):
        self.s.settimeout(timeout)
        h = self._read(2)
        if not h:
            return None
        op, n = h[0] & 0x0F, h[1] & 0x7F
        if n == 126:
            n = struct.unpack("!H", self._read(2))[0]
        elif n == 127:
            n = struct.unpack("!Q", self._read(8))[0]
        return op, self._read(n)

    def _read(self, n):
        out = b""
        while len(out) < n:
            c = self.s.recv(n - len(out))
            if not c:
                return None if not out else out
            out += c
        return out

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


# ================================================================ pure pieces

class TestPieces(unittest.TestCase):
    def test_host_ok(self):
        good = ["127.0.0.1", "127.0.0.1:8080", "192.168.1.42", "[::1]", "[::1]:80", "[fe80::1]:8080", "localhost",
                "localhost:80", "piden", "PiDen:80", "piden.local", "piden.local:8080", "nas.lan", "x.home.arpa",
                "my-pi.local"]
        bad = ["", "example.com", "a.b.c", "evil.com:80", "piden.local.evil.com", "foo..local", ".local",
               "piden.local.", "1.2.3", "300.1.1.1", "[::1", "::1", "host:99999", "host:", "host:0", "ho st",
               "piden:80:80", "12345", "[fe80::1%eth0]", "-bad.local", "a" * 70 + ".local", "x@y.local", "\x00.local"]
        for h in good:
            self.assertTrue(web_auth.host_ok(h), h)
        for h in bad:
            self.assertFalse(web_auth.host_ok(h), h)
        self.assertFalse(web_auth.host_ok(None))

    def test_origin_ok(self):
        o = web_auth.origin_ok
        self.assertTrue(o("pi.local", None, None))
        self.assertTrue(o("pi.local", "http://pi.local", None))
        self.assertTrue(o("pi.local:81", "http://PI.local:81", None))
        self.assertFalse(o("pi.local", "http://evil.example", None))
        self.assertFalse(o("pi.local", "null", None))
        self.assertFalse(o("pi.local", "http://pi.local:81", None))
        self.assertFalse(o("pi.local", "http://user@pi.local", None))
        self.assertFalse(o("pi.local", "ftp://pi.local", None))
        self.assertTrue(o("pi.local", None, "http://pi.local/page"))
        self.assertFalse(o("pi.local", None, "http://evil.example/page"))
        self.assertFalse(o("pi.local", "", None))
        self.assertFalse(o("pi.local", "http://evil.example", "http://pi.local/"))  # Origin wins

    def test_cookie(self):
        self.assertEqual(web_auth.parse_cookie("a=1; piden_session=abc; b=2"), "abc")
        self.assertEqual(web_auth.parse_cookie(""), "")
        self.assertEqual(web_auth.parse_cookie(None), "")
        self.assertEqual(web_auth.parse_cookie("xpiden_session=abc"), "")

    def test_auth_lockout_and_expiry(self):
        now = [1000.0]
        a = web_auth.Auth(clock=lambda: now[0])
        for i in range(4):
            self.assertEqual(a.attempt("1.1.1.1", "bad", "1234"), ("bad", None))
        st, wait = a.attempt("1.1.1.1", "bad", "1234")
        self.assertEqual(st, "locked")
        self.assertEqual(wait, 60)
        st, wait = a.attempt("1.1.1.1", "1234", "1234")     # even the right PIN is refused while locked
        self.assertEqual(st, "locked")
        self.assertEqual(a.attempt("2.2.2.2", "1234", "1234")[0], "ok")   # another address is fine
        now[0] += 61
        st, tok = a.attempt("1.1.1.1", "1234", "1234")
        self.assertEqual(st, "ok")
        self.assertTrue(a.valid(tok))
        now[0] += web_auth.SESSION_SECONDS + 1
        self.assertFalse(a.valid(tok))
        # failures older than a minute do not count
        now[0] += 1
        for i in range(4):
            a.attempt("3.3.3.3", "x", "1234")
        now[0] += 61
        self.assertEqual(a.attempt("3.3.3.3", "x", "1234"), ("bad", None))

    def test_auth_empty_pin_never_matches(self):
        a = web_auth.Auth()
        self.assertEqual(a.attempt("1.1.1.1", "", "")[0], "bad")

    def test_ws_accept_key_rfc(self):
        self.assertEqual(web_ws.accept_key("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=")
        self.assertTrue(web_ws.key_ok("dGhlIHNhbXBsZSBub25jZQ=="))
        self.assertFalse(web_ws.key_ok("short"))
        self.assertFalse(web_ws.key_ok("!!!!"))

    def test_ws_frames(self):
        f = web_ws.encode_frame(1, b"hi")
        self.assertEqual(f, b"\x81\x02hi")
        self.assertEqual(web_ws.encode_frame(1, b"x" * 200)[:4], b"\x81\x7e\x00\xc8")
        mask = b"\x01\x02\x03\x04"
        payload = bytes(c ^ mask[i % 4] for i, c in enumerate(b"hello"))
        op, data, fin = web_ws.read_frame(io.BytesIO(b"\x81\x85" + mask + payload))
        self.assertEqual((op, data, fin), (1, b"hello", True))
        with self.assertRaises(web_ws.WSError) as cm:
            web_ws.read_frame(io.BytesIO(b"\x81\x05hello"))
        self.assertEqual(cm.exception.code, 1002)
        with self.assertRaises(web_ws.WSError) as cm:
            web_ws.read_frame(io.BytesIO(b"\x81\xfe\x20\x00" + mask))
        self.assertEqual(cm.exception.code, 1009)
        with self.assertRaises(web_ws.WSError) as cm:
            web_ws.read_frame(io.BytesIO(b"\x81\xff" + struct.pack("!Q", 1 << 40) + mask))
        self.assertEqual(cm.exception.code, 1009)
        with self.assertRaises(web_ws.WSError) as cm:
            web_ws.read_frame(io.BytesIO(b"\x91\x80" + mask))       # reserved bit
        self.assertEqual(cm.exception.code, 1002)
        with self.assertRaises(web_ws.WSError):
            web_ws.read_frame(io.BytesIO(b"\x81\x85" + mask + b"ab"))  # cut short

    def test_parse_line(self):
        p = web_remote.parse_line
        self.assertEqual(p("p 0 0 0 0 0 0 0 0"), ("p", 0, "p 0 0.000 0.000 0.000 0.000 0.000 0.000 0"))
        self.assertEqual(p("p 3 5 -5 0.5 -0.25 2 -1 99999")[2], "p 3 1.000 -1.000 0.500 -0.250 1.000 0.000 %d" % (99999 & 0x7FFF))
        self.assertEqual(p("P 2"), ("P", 2, "P 2"))
        self.assertEqual(p("h")[0], "h")
        for bad in ("p 4 0 0 0 0 0 0 0", "p 0 0 0 0 0 0 0", "p 0 nan 0 0 0 0 0 0", "p 0 a 0 0 0 0 0 0", "q", "launch x",
                    "P 9", "p 0 0 0 0 0 0 0 -1", "p 0 0 0 0 0 0 0 0 0", "", "x" * 50):
            self.assertIsNone(p(bad), bad)

    def test_build_static(self):
        m = web.build_static(os.path.join(ROOT, "web"))
        for name in ("/", "/index.html", "/app.js", "/app.css"):
            self.assertIn(name, m)
        self.assertEqual(m["/app.js"][1], "text/javascript; charset=utf-8")
        self.assertEqual(web.build_static("/nonexistent-dir"), {})


class TestHub(unittest.TestCase):
    class Sink:
        def __init__(self):
            self.lines = []
            self.lock = threading.Lock()

        def write(self, data):
            with self.lock:
                self.lines.extend(data.strip().split("\n"))
            return True

        def get(self):
            with self.lock:
                return list(self.lines)

    def parse(self, *lines):
        return [web_remote.parse_line(l) for l in lines]

    def test_throttle_keeps_newest_state(self):
        sink = self.Sink()
        hub = web_remote.PadHub(sink, rate=60, burst=4, silence=5)
        self.addCleanup(hub.close)
        t0 = time.time()
        for i in range(200):
            hub.submit("c", self.parse("p 0 %.3f 0 0 0 0 0 %d" % (i / 400.0, i % 2)))
        deadline = time.time() + 2
        final = "p 0 0.497 0.000 0.000 0.000 0.000 0.000 1"
        while time.time() < deadline and (not sink.get() or sink.get()[-1] != final):
            time.sleep(0.01)
        lines = sink.get()
        self.assertEqual(lines[-1], final)          # the newest state always arrives
        self.assertLess(len(lines), 40)              # and it was throttled
        self.assertLess(time.time() - t0, 1.5)

    def test_release_on_silence_and_disconnect(self):
        sink = self.Sink()
        hub = web_remote.PadHub(sink, silence=0.25)
        self.addCleanup(hub.close)
        hub.submit("a", self.parse("p 1 0 0 0 0 0 0 1"))
        hub.submit("b", self.parse("p 2 0 0 0 0 0 0 1"))
        time.sleep(0.1)
        hub.submit("a", self.parse("h"))             # a heartbeat keeps a alive
        time.sleep(0.2)
        self.assertIn("P 2", sink.get())
        self.assertNotIn("P 1", sink.get())
        hub.disconnect("a")
        self.assertIn("P 1", sink.get())
        n = len(sink.get())
        time.sleep(0.4)
        self.assertEqual(len(sink.get()), n)          # nothing more: no busy loop, no repeated release

    def test_explicit_release_only_by_owner(self):
        sink = self.Sink()
        hub = web_remote.PadHub(sink, silence=5)
        self.addCleanup(hub.close)
        hub.submit("a", self.parse("p 0 0 0 0 0 0 0 1"))
        hub.submit("b", self.parse("p 0 0 0 0 0 0 0 2"))      # b takes pad 0
        hub.release("a")
        self.assertNotIn("P 0", sink.get())
        hub.release("b")
        self.assertEqual(sink.get()[-1], "P 0")

    def test_release_drops_pending(self):
        sink = self.Sink()
        hub = web_remote.PadHub(sink, rate=1, burst=1, silence=5)
        self.addCleanup(hub.close)
        hub.submit("a", self.parse("p 0 0 0 0 0 0 0 1"))
        hub.submit("a", self.parse("p 0 0 0 0 0 0 0 2"))      # pending
        hub.submit("a", self.parse("P 0"))
        time.sleep(0.3)
        self.assertEqual(sink.get(), ["p 0 0.000 0.000 0.000 0.000 0.000 0.000 1", "P 0"])


# ================================================================ HTTP

class TestStatic(WebCase):
    def test_index_and_headers(self):
        st, r, body = self.req("GET", "/")
        self.assertEqual(st, 200)
        self.assertIn(b"<title>t</title>", body)
        self.assertEqual(r.getheader("X-Content-Type-Options"), "nosniff")
        csp = r.getheader("Content-Security-Policy")
        self.assertIn("script-src 'self'", csp)
        self.assertNotIn("unsafe-inline", csp)
        self.assertNotIn("unsafe-eval", csp)
        self.assertIn("text/html", r.getheader("Content-Type"))
        st, r, body = self.req("GET", "/app.js")
        self.assertEqual((st, body), (200, b"console.log(1)"))
        self.assertIn("javascript", r.getheader("Content-Type"))
        st, r, body = self.req("GET", "/sub/x.js")
        self.assertEqual(st, 200)
        etag = r.getheader("ETag")
        st, r, body = self.req("GET", "/sub/x.js", headers={"If-None-Match": etag})
        self.assertEqual((st, body), (304, b""))
        st, r, body = self.req("HEAD", "/app.css")
        self.assertEqual((st, body), (200, b""))
        self.assertEqual(r.getheader("Content-Length"), "6")

    def test_not_in_allow_list(self):
        for p in ("/.hidden.js", "/link.js", "/bad%20name.js", "/nope.js", "/sub/", "/sub",
                  "/app.js/", "/APP.JS", "/api", "/api/", "/api/nothing"):
            st, r, body = self.req("GET", p)
            self.assertEqual(st, 404, p)

    def test_traversal(self):
        for p in ("/../outside.js", "/../../etc/passwd", "/%2e%2e/outside.js", "/%2e%2e%2foutside.js",
                  "/..%2foutside.js", "//etc/passwd", "/sub/../app.js", "/sub/%2e%2e/app.js", "/\\..\\outside.js",
                  "/app.js%00.png", "/covers/../../outside.js", "/covers/%2e%2e/x.png", "/covers/sm64.png/../../x"):
            c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
            c.sendall(("GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n" % p).encode())
            data = b""
            while True:
                chunk = c.recv(4096)
                if not chunk:
                    break
                data += chunk
            c.close()
            self.assertNotIn(b"outside", data.split(b"\r\n\r\n", 1)[-1], p)
            self.assertNotIn(b"root:", data, p)
            self.assertTrue(data.startswith(b"HTTP/1.1 404") or data.startswith(b"HTTP/1.1 400"), (p, data[:40]))

    def test_covers(self):
        st, r, body = self.req("GET", "/covers/sm64.png")
        self.assertEqual(st, 200)
        self.assertEqual(r.getheader("Content-Type"), "image/png")
        self.assertTrue(body.startswith(b"\x89PNG"))
        for p in ("/covers/nope.png", "/covers/SM64.png", "/covers/sm64.png.png", "/covers/.png", "/covers/sm64.jpg"):
            self.assertEqual(self.req("GET", p)[0], 404, p)

    def test_favicon_and_methods(self):
        self.assertEqual(self.req("GET", "/favicon.ico")[0], 204)
        st, r, _ = self.req("POST", "/", body={})
        self.assertEqual(st, 405)
        self.assertIn("GET", r.getheader("Allow"))
        for m in ("PUT", "DELETE", "PATCH", "OPTIONS"):
            self.assertEqual(self.req(m, "/api/state")[0], 405, m)
        st, r, _ = self.req("PUT", "/api/games")
        self.assertEqual(st, 405)
        st, r, _ = self.req("POST", "/api/state", body={})
        self.assertEqual(st, 405)
        self.assertIn("GET", r.getheader("Allow"))


class TestHostAndCsrf(WebCase):
    def test_host_header(self):
        for h in ("localhost", "localhost:80", "[::1]:8080", "piden", "piden.local:80", "router.lan", "a.home.arpa",
                  "192.168.4.1:8080"):
            st, data = self.j("GET", "/api/auth", host=h)
            self.assertEqual(st, 200, h)
        for h in ("evil.example.com", "evil.com:80", "a.b.c", "1.2.3", "piden.local.evil.com"):
            st, r, body = self.req("GET", "/api/auth", host=h)
            self.assertEqual(st, 421, h)
            self.assertEqual(json.loads(body)["error"].startswith("This address"), True)
            st, r, body = self.req("GET", "/", host=h)
            self.assertEqual(st, 421, h)
        # no Host header at all
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"GET /api/auth HTTP/1.1\r\nConnection: close\r\n\r\n")
        self.assertTrue(c.recv(100).startswith(b"HTTP/1.1 421"))
        c.close()

    def test_post_rules(self):
        body = {"id": "sm64"}
        self.set_state("menu\n")
        st, data = self.j("POST", "/api/launch", body, ctype="text/plain")
        self.assertEqual(st, 415)
        st, data = self.j("POST", "/api/launch", body, ctype="application/x-www-form-urlencoded")
        self.assertEqual(st, 415)
        st, data = self.j("POST", "/api/launch", body, ctype=None)
        self.assertEqual(st, 415)
        st, data = self.j("POST", "/api/launch", body, headers={"Origin": "http://evil.example"})
        self.assertEqual(st, 403)
        st, data = self.j("POST", "/api/launch", body, headers={"Origin": "null"})
        self.assertEqual(st, 403)
        st, data = self.j("POST", "/api/launch", body, headers={"Referer": "http://evil.example/x"})
        self.assertEqual(st, 403)
        st, data = self.j("POST", "/api/launch", body, headers={"Origin": "http://127.0.0.1:%d" % (self.port + 1)})
        self.assertEqual(st, 403)
        self.assertEqual(self.fifo_lines(), [])           # nothing reached the fifo
        origin = "http://127.0.0.1:%d" % self.port
        st, data = self.j("POST", "/api/launch", body, headers={"Origin": origin})
        self.assertEqual(st, 200, data)
        st, data = self.j("POST", "/api/launch", body, headers={"Referer": origin + "/page"})
        self.assertEqual(st, 200)
        st, data = self.j("POST", "/api/launch", body, ctype="application/json; charset=utf-8")
        self.assertEqual(st, 200)
        self.assertEqual(self.fifo_lines(), ["launch sm64"] * 3)

    def test_get_with_foreign_origin_refused(self):
        st, data = self.j("GET", "/api/state", headers={"Origin": "http://evil.example"})
        self.assertEqual(st, 403)

    def test_chunked_and_bad_lengths(self):
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"POST /api/pad HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                  b"Transfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n")
        self.assertTrue(c.recv(100).startswith(b"HTTP/1.1 501"))
        c.close()
        for cl in ("abc", "-1", "1e3"):
            c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
            c.sendall(("POST /api/pad HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                       "Content-Length: %s\r\n\r\n" % cl).encode())
            self.assertTrue(c.recv(100).startswith(b"HTTP/1.1 400"), cl)
            c.close()

    def test_body_limits(self):
        st, data = self.j("POST", "/api/pad", b"x" * (web.MAX_JSON + 10), raw_body=True)
        self.assertEqual(st, 413)
        st, data = self.j("POST", "/api/pad", b"{not json", raw_body=True)
        self.assertEqual(st, 400)
        st, data = self.j("POST", "/api/pad", b"[1,2]", raw_body=True)
        self.assertEqual(st, 400)
        st, data = self.j("POST", "/api/pad", b"\xff\xfe", raw_body=True)
        self.assertEqual(st, 400)
        # huge header
        st, r, body = self.req("GET", "/api/auth", headers={"X-Big": "a" * 7000, "X-Big2": "b" * 7000, "X-Big3": "c" * 7000})
        self.assertEqual(st, 431)
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"GET /" + b"a" * 9000 + b" HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        self.assertTrue(c.recv(100).startswith(b"HTTP/1.1 414"))
        c.close()

    def test_keep_alive_after_error(self):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        for i in range(3):
            c.request("POST", "/api/launch", body=b'{"id": 1}', headers={"Content-Type": "application/json"})
            r = c.getresponse()
            r.read()
            self.assertIn(r.status, (400, 404, 409, 503))
            c.request("GET", "/api/auth")
            r = c.getresponse()
            self.assertEqual(r.status, 200)
            r.read()
        c.close()

    def test_json_error_shape(self):
        st, r, body = self.req("GET", "/api/games/nope")
        self.assertEqual(st, 404)
        self.assertIn("application/json", r.getheader("Content-Type"))
        self.assertEqual(r.getheader("Cache-Control"), "no-store")
        self.assertEqual(r.getheader("X-Content-Type-Options"), "nosniff")
        self.assertEqual(list(json.loads(body)), ["error"])

    def test_web_disabled(self):
        self.set_cfg("web_enabled", "0")
        st, r, body = self.req("GET", "/")
        self.assertEqual(st, 503)
        self.assertIn(b"switched off", body)
        st, r, body = self.req("GET", "/api/state")
        self.assertEqual(st, 503)
        self.set_cfg("web_enabled", "1")
        self.assertEqual(self.req("GET", "/api/state")[0], 200)

    def test_error_text_is_not_reflected(self):
        payload = "<script>alert(1)</script>"
        st, r, body = self.req("GET", "/api/games/" + payload)
        self.assertEqual(st, 404)
        self.assertNotIn(b"<script>", body)
        st, data = self.j("POST", "/api/launch", {"id": payload})
        self.assertEqual(st, 404)
        self.assertNotIn("<script>", json.dumps(data))


class TestPin(WebCase):
    def test_flow(self):
        self.set_cfg("web_pin", "1234")
        st, data = self.j("GET", "/api/state")
        self.assertEqual((st, data["pin_required"]), (401, True))
        self.assertEqual(self.ok("GET", "/api/auth"), {"pin_required": True, "authed": False})
        self.assertEqual(self.req("GET", "/")[0], 200)                       # the page itself is open
        self.assertEqual(self.req("GET", "/app.js")[0], 200)
        self.assertEqual(self.req("GET", "/covers/sm64.png")[0], 401)
        for p in ("/api/games", "/api/config", "/api/frame.bmp", "/api/roms", "/api/wifi", "/api/sysinfo"):
            self.assertEqual(self.req("GET", p)[0], 401, p)
        for p in ("/api/launch", "/api/exit", "/api/pad", "/api/sys", "/api/upload?name=a.z64"):
            self.assertEqual(self.req("POST", p, body={})[0], 401, p)
        st, data = self.j("POST", "/api/login", {"pin": "nope"})
        self.assertEqual(st, 403)
        st, r, body = self.req("POST", "/api/login", body={"pin": "1234"})
        self.assertEqual(st, 200)
        cookie = r.getheader("Set-Cookie")
        self.assertIn("HttpOnly", cookie)
        self.assertIn("SameSite=Strict", cookie)
        self.assertIn("Path=/", cookie)
        tok = cookie.split(";")[0]
        self.assertGreater(len(tok.split("=")[1]), 20)
        h = {"Cookie": tok}
        self.assertEqual(self.ok("GET", "/api/auth", headers=h), {"pin_required": True, "authed": True})
        self.assertEqual(self.req("GET", "/api/state", headers=h)[0], 200)
        self.assertEqual(self.req("GET", "/covers/sm64.png", headers=h)[0], 200)
        self.assertEqual(self.req("GET", "/api/state", headers={"Cookie": "piden_session=forged"})[0], 401)
        # the config view never shows the PIN
        cfg = self.ok("GET", "/api/config", headers=h)
        self.assertTrue(cfg["pin_set"])
        self.assertNotIn("web_pin", cfg)
        self.assertNotIn("1234", json.dumps(cfg))
        # changing the PIN ends the old sessions and gives the changer a new one
        st, r, body = self.req("POST", "/api/config", body={"web_pin": "9999"}, headers=h)
        self.assertEqual(st, 200)
        new = r.getheader("Set-Cookie").split(";")[0]
        self.assertNotEqual(new, tok)
        self.assertEqual(self.req("GET", "/api/state", headers=h)[0], 401)
        self.assertEqual(self.req("GET", "/api/state", headers={"Cookie": new})[0], 200)
        # logout
        st, r, body = self.req("POST", "/api/logout", body={}, headers={"Cookie": new})
        self.assertEqual(st, 200)
        self.assertEqual(self.req("GET", "/api/state", headers={"Cookie": new})[0], 401)
        # removing the PIN opens everything again
        self.set_cfg("web_pin", "")
        self.assertEqual(self.req("GET", "/api/state")[0], 200)

    def test_lockout(self):
        self.set_cfg("web_pin", "4321")
        for i in range(4):
            self.assertEqual(self.j("POST", "/api/login", {"pin": "x%d" % i})[0], 403)
        st, r, body = self.req("POST", "/api/login", body={"pin": "x"})
        self.assertEqual(st, 429)
        self.assertEqual(int(r.getheader("Retry-After")), 60)
        # locked: the right PIN does not help, no cookie is given
        st, r, body = self.req("POST", "/api/login", body={"pin": "4321"})
        self.assertEqual(st, 429)
        self.assertIsNone(r.getheader("Set-Cookie"))
        self.assertEqual(self.req("GET", "/api/state")[0], 401)
        # time passes (the limiter's clock is injectable)
        self.app.auth.locked = {k: 0 for k in self.app.auth.locked}
        self.assertEqual(self.req("POST", "/api/login", body={"pin": "4321"})[0], 200)

    def test_login_without_pin_and_ws_needs_cookie(self):
        self.assertEqual(self.ok("POST", "/api/login", {"pin": "whatever"}), {"ok": True})
        self.set_cfg("web_pin", "1111")
        w = WS(self.port)
        self.assertEqual(w.status, 401)
        w.close()
        st, r, body = self.req("POST", "/api/login", body={"pin": "1111"})
        tok = r.getheader("Set-Cookie").split(";")[0]
        w = WS(self.port, extra="Cookie: %s\r\n" % tok)
        self.assertEqual(w.status, 101)
        w.close()


class TestState(WebCase):
    def test_menu_game_off(self):
        self.assertEqual(self.ok("GET", "/api/state")["screen"], "off")
        self.set_state("menu\n", "menu\n")
        st = self.ok("GET", "/api/state")
        self.assertEqual((st["screen"], st["game"]), ("menu", None))
        self.assertEqual(st["version"], "0.1.0 (fake000)")
        self.assertEqual(st["wifi"]["state"], "connected")
        self.assertEqual(st["temp"], "48.3")
        self.assertTrue(st["url"].startswith("http://192.168.1.42"))
        self.assertTrue(st["preview_enabled"])
        self.set_state("game sm64 4242\n", "sm64\n")
        st = self.ok("GET", "/api/state")
        self.assertEqual(st["screen"], "game")
        self.assertEqual(st["game"], {"id": "sm64", "name": "Super Test 64"})
        self.assertEqual(st["pid"], 4242)
        # only info
        os.unlink(os.path.join(self.run_dir, "state"))
        self.assertEqual(self.ok("GET", "/api/state")["game"]["id"], "sm64")
        self.write(os.path.join(self.run_dir, "info"), "../../etc\n")
        self.assertEqual(self.ok("GET", "/api/state")["screen"], "off")

    def test_dead_ui_pid_means_off(self):
        self.set_state("menu\n", "menu\n")
        p = subprocess.Popen(["true"])
        p.wait()
        self.write(os.path.join(self.run_dir, "ui.pid"), "%d\n" % p.pid)
        self.assertEqual(self.ok("GET", "/api/state")["screen"], "off")
        self.write(os.path.join(self.run_dir, "ui.pid"), "%d\n" % os.getpid())
        self.assertEqual(self.ok("GET", "/api/state")["screen"], "menu")

    def test_state_is_cheap(self):
        self.ok("GET", "/api/state")
        t = time.perf_counter()
        for i in range(20):
            self.ok("GET", "/api/state")
        per = (time.perf_counter() - t) / 20
        self.assertLess(per, 0.1)

    def test_sysinfo(self):
        d = self.ok("GET", "/api/sysinfo")
        keys = [r["key"] for r in d["info"]]
        self.assertIn("version", keys)
        self.assertIn("memory_total", keys)
        self.assertEqual(d["temp"], "48.3")


class TestGames(WebCase):
    def test_list_and_detail(self):
        d = self.ok("GET", "/api/games")
        self.assertEqual([g["id"] for g in d["games"]], ["sm64"])
        self.assertTrue(d["games"][0]["cover"])
        self.assertEqual(d["games"][0]["status"], "ready")
        d = self.ok("GET", "/api/games/sm64")
        self.assertEqual(d["game"]["name"], "Super Test 64")
        self.assertEqual(d["game"]["rom"], "")
        groups = {r["group"] for r in d["res"]}
        self.assertTrue({"native", "16:9", "4:3"} <= groups)
        self.assertEqual([m["id"] for m in d["mods"]], ["analog", "online"])
        self.assertFalse(d["mods"][1]["available"])

    def test_round_trip(self):
        d = self.ok("POST", "/api/games/sm64", {"res": "640x480", "filter": "nearest", "mod": "analog", "on": True})
        self.assertEqual(d["game"]["res"], "640x480")
        self.assertEqual(d["game"]["filter"], "nearest")
        self.assertTrue(d["mods"][0]["on"])
        self.assertTrue([r for r in d["res"] if r["value"] == "640x480"][0]["current"])
        from piden import games
        self.assertEqual(games.game_info("sm64")["res"], "640x480")
        self.assertIn("analog", games.game_env("sm64")["PIDEN_MODS"])
        self.ok("POST", "/api/games/sm64", {"mods": {"analog": False}})
        self.assertFalse(games.list_mods("sm64")[0]["on"])
        self.ok("POST", "/api/games/sm64", {"res": "native", "filter": "smooth"})
        self.assertEqual(games.game_info("sm64")["res"], "native")
        self.assertEqual(self.fifo_lines(), ["reload"] * 3)

    def test_errors(self):
        for body in ({"res": "99x99"}, {"filter": "blurry"}, {"mod": "nope", "on": True}, {"mod": "online", "on": True},
                     {"mod": "analog", "on": "yes"}, {}, {"res": 5}):
            st, data = self.j("POST", "/api/games/sm64", body)
            self.assertEqual(st, 400, body)
            self.assertTrue(data["error"])
        self.assertEqual(self.j("POST", "/api/games/nope", {"res": "native"})[0], 404)
        self.assertEqual(self.j("GET", "/api/games/Bad_ID")[0], 404)


class TestLaunchExit(WebCase):
    def test_launch(self):
        self.set_state("menu\n", "menu\n")
        self.assertEqual(self.ok("POST", "/api/launch", {"id": "sm64"}), {"ok": True, "game": "sm64"})
        self.assertEqual(self.fifo_lines(), ["launch sm64"])
        self.assertEqual(self.j("POST", "/api/launch", {"id": "nope"})[0], 404)
        self.assertEqual(self.j("POST", "/api/launch", {})[0], 400)
        self.assertEqual(self.j("POST", "/api/launch", {"id": "sm64\nq"})[0], 404)     # no line injection
        self.assertEqual(self.fifo_lines(), [])

    def test_launch_only_from_menu_and_when_ready(self):
        self.set_state("game sm64 77\n", "sm64\n")
        st, data = self.j("POST", "/api/launch", {"id": "sm64"})
        self.assertEqual(st, 409)
        self.assertIn("already running", data["error"])
        os.unlink(os.path.join(self.run_dir, "state"))
        os.unlink(os.path.join(self.run_dir, "info"))
        st, data = self.j("POST", "/api/launch", {"id": "sm64"})
        self.assertEqual(st, 503)
        self.set_state("menu\n")
        self.add_game("pw", name="Needs ROM", runtime="yes", binary="pw.bin")
        st, data = self.j("POST", "/api/launch", {"id": "pw"})
        self.assertEqual(st, 409)
        self.assertIn("not ready", data["error"])
        self.assertEqual(self.fifo_lines(), [])

    def test_launch_with_nobody_listening(self):
        self.set_state("menu\n")
        self.close_reader()
        st, data = self.j("POST", "/api/launch", {"id": "sm64"})
        self.assertEqual(st, 503)
        self.assertIn("not listening", data["error"])

    def test_exit_writes_q_and_signals_menu(self):
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        self.addCleanup(lambda: (child.kill(), child.wait()))
        exe = os.path.basename(os.path.realpath("/proc/%d/exe" % child.pid))
        self.write(os.path.join(self.run_dir, "ui.pid"), "%d\n" % child.pid)
        with mock.patch.object(web_remote, "UI_NAME", exe):
            d = self.ok("POST", "/api/exit", {})
        self.assertEqual(d, {"ok": True, "fifo": True, "signal": True})
        self.assertEqual(self.fifo_lines(), ["q"])
        self.assertEqual(child.wait(timeout=5), -signal.SIGUSR1)

    def test_exit_does_not_signal_other_processes(self):
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        self.addCleanup(lambda: (child.kill(), child.wait()))
        self.write(os.path.join(self.run_dir, "ui.pid"), "%d\n" % child.pid)
        d = self.ok("POST", "/api/exit", {})          # the process is not called piden-ui
        self.assertEqual((d["fifo"], d["signal"]), (True, False))
        time.sleep(0.2)
        self.assertIsNone(child.poll())
        # unsafe pid values are never signalled
        for bad in ("0", "1", "-1", "abc", "99999999999", ""):
            self.write(os.path.join(self.run_dir, "ui.pid"), bad + "\n")
            with mock.patch.object(web_remote, "pid_is_ui", lambda pid: True), mock.patch("os.kill") as k:
                self.ok("POST", "/api/exit", {})
                k.assert_not_called()

    def test_exit_when_only_signal_possible_and_nothing(self):
        self.close_reader()
        st, data = self.j("POST", "/api/exit", {})
        self.assertEqual(st, 503)
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        self.addCleanup(lambda: (child.kill(), child.wait()))
        exe = os.path.basename(os.path.realpath("/proc/%d/exe" % child.pid))
        self.write(os.path.join(self.run_dir, "ui.pid"), "%d\n" % child.pid)
        with mock.patch.object(web_remote, "UI_NAME", exe):
            d = self.ok("POST", "/api/exit", {})
        self.assertEqual((d["fifo"], d["signal"]), (False, True))

    def test_pid_is_ui_by_name(self):
        self.assertFalse(web_remote.pid_is_ui(os.getpid()))
        with mock.patch.object(web_remote, "UI_NAME", os.path.basename(os.path.realpath("/proc/self/exe"))):
            self.assertTrue(web_remote.pid_is_ui(os.getpid()))
        self.assertFalse(web_remote.pid_is_ui(2 ** 22 + 12345))


class TestPad(WebCase):
    def test_post_single_batch_release(self):
        self.ok("POST", "/api/pad", {"client": "t1", "pad": 0, "lx": 0.5, "ly": -0.5, "held": 129})
        self.assertEqual(self.fifo_lines(expect=1), ["p 0 0.500 -0.500 0.000 0.000 0.000 0.000 129"])
        self.ok("POST", "/api/pad", {"client": "t1", "pads": [{"pad": 1, "rt": 1, "held": 1}, {"pad": 2, "ry": 7}]})
        self.assertEqual(sorted(self.fifo_lines(expect=2)),
                         ["p 1 0.000 0.000 0.000 0.000 0.000 1.000 1", "p 2 0.000 0.000 0.000 1.000 0.000 0.000 0"])
        self.ok("POST", "/api/pad", {"client": "t1", "lines": ["p 3 0 0 0 0 0 0 4", "h"]})
        self.assertEqual(self.fifo_lines(expect=1), ["p 3 0.000 0.000 0.000 0.000 0.000 0.000 4"])
        self.ok("POST", "/api/pad/release", {"client": "t1", "pad": 0})
        self.assertEqual(self.fifo_lines(expect=1), ["P 0"])
        self.ok("POST", "/api/pad/release", {"client": "t1"})
        self.assertEqual(sorted(self.fifo_lines(expect=3)), ["P 1", "P 2", "P 3"])
        self.ok("POST", "/api/pad/release", {"client": "t1"})
        self.assertEqual(self.fifo_lines(), [])

    def test_validation(self):
        for body in ({"pad": 4}, {"pad": "x"}, {"pad": 0, "lx": "abc"}, {"pad": 0, "held": "x"}, {"lines": ["q"]},
                     {"lines": ["launch sm64"]}, {"lines": [5]}, {"lines": "p"}, {"pads": [1]}, {"client": "bad id!"},
                     {"lines": ["p 0 0 0 0 0 0 0 0\nq"]}, {"pads": [{"pad": 0}] * 65}):
            st, data = self.j("POST", "/api/pad", body)
            self.assertEqual(st, 400, body)
        self.assertEqual(self.j("POST", "/api/pad/release", {"pad": 9})[0], 400)
        self.assertEqual(self.fifo_lines(), [])

    def test_clamping_and_nan(self):
        self.ok("POST", "/api/pad", {"client": "c", "pad": 0, "lx": 9, "ly": -9, "lt": -3, "rt": 3, "held": 0xFFFFFF})
        self.assertEqual(self.fifo_lines(expect=1), ["p 0 1.000 -1.000 0.000 0.000 0.000 1.000 %d" % 0x7FFF])
        st, data = self.j("POST", "/api/pad", b'{"pad": 0, "lx": NaN}', raw_body=True)
        self.assertEqual(st, 200)
        self.assertEqual(self.fifo_lines(expect=1), ["p 0 0.000 0.000 0.000 0.000 0.000 0.000 0"])

    def test_silent_post_client_is_released(self):
        self.app.hub.silence = 0.3
        self.ok("POST", "/api/pad", {"client": "z", "pad": 2, "held": 1})
        self.assertEqual(self.fifo_lines(expect=1), ["p 2 0.000 0.000 0.000 0.000 0.000 0.000 1"])
        self.assertEqual(self.fifo_lines(expect=1, timeout=2), ["P 2"])

    def test_no_reader_is_not_an_error(self):
        self.close_reader()
        d = self.ok("POST", "/api/pad", {"client": "n", "pad": 0, "held": 1})
        self.assertEqual(d["delivered"], False)


class TestWebSocket(WebCase):
    def test_handshake(self):
        w = WS(self.port, key="dGhlIHNhbXBsZSBub25jZQ==")
        self.assertEqual(w.status, 101)
        self.assertIn("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", w.head)
        self.assertIn("Upgrade: websocket", w.head)
        w.close()

    def test_bad_handshakes(self):
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        self.assertTrue(c.recv(100).startswith(b"HTTP/1.1 400"))
        c.close()
        w = WS(self.port, key="short")
        self.assertEqual(w.status, 400)
        w.close()
        w = WS(self.port, host="evil.example.com")
        self.assertEqual(w.status, 421)
        w.close()
        w = WS(self.port, extra="Origin: http://evil.example\r\n")
        self.assertEqual(w.status, 403)
        w.close()
        w = WS(self.port, extra="Origin: http://127.0.0.1:%d\r\n" % self.port)
        self.assertEqual(w.status, 101)
        w.close()
        st, r, _ = self.req("POST", "/ws", body={})
        self.assertEqual(st, 405)

    def test_pad_lines_and_release_on_disconnect(self):
        w = WS(self.port)
        self.assertEqual(w.status, 101)
        w.text("p 0 0.5 0 0 0 0 0 1")
        self.assertEqual(self.fifo_lines(expect=1), ["p 0 0.500 0.000 0.000 0.000 0.000 0.000 1"])
        w.text("p 1 0 0 0 0 1 0 0\np 2 0 0 0 0 0 0 8")
        self.assertEqual(sorted(self.fifo_lines(expect=2)),
                         ["p 1 0.000 0.000 0.000 0.000 1.000 0.000 0", "p 2 0.000 0.000 0.000 0.000 0.000 0.000 8"])
        w.text("P 2")
        self.assertEqual(self.fifo_lines(expect=1), ["P 2"])
        w.close()                                           # dropped phone: no release sent by the client
        self.assertEqual(sorted(self.fifo_lines(expect=2)), ["P 0", "P 1"])

    def test_ping_pong_and_close(self):
        w = WS(self.port)
        w.send(9, b"abc")
        self.assertEqual(w.recv(), (10, b"abc"))
        w.send(10, b"")                                      # unsolicited pong is fine
        w.text("p 0 0 0 0 0 0 0 1")
        self.fifo_lines(expect=1)
        w.send(8, struct.pack("!H", 1000))
        op, payload = w.recv()
        self.assertEqual(op, 8)
        self.assertEqual(struct.unpack("!H", payload[:2])[0], 1000)
        self.assertEqual(self.fifo_lines(expect=1), ["P 0"])  # closing releases too
        w.close()

    def test_protocol_violations(self):
        cases = [
            ("oversize", lambda w: w.send(1, b"x" * 5000), 1009),
            ("unmasked", lambda w: w.send(1, b"p 0 0 0 0 0 0 0 1", mask=False), 1002),
            ("binary", lambda w: w.send(2, b"\x00"), 1003),
            ("fragment", lambda w: w.send(1, b"p 0", fin=False), 1003),
            ("continuation", lambda w: w.send(0, b"x"), 1003),
            ("bad utf8", lambda w: w.send(1, b"\xff\xfe"), 1007),
            ("long ping", lambda w: w.send(9, b"x" * 126), 1002),
            ("claims huge", lambda w: w.send(1, b"", length=1 << 30), 1009),
        ]
        for name, act, code in cases:
            w = WS(self.port)
            act(w)
            got = w.recv()
            self.assertIsNotNone(got, name)
            self.assertEqual(got[0], 8, name)
            self.assertEqual(struct.unpack("!H", got[1][:2])[0], code, name)
            w.close()
        self.assertEqual(self.fifo_lines(), [])

    def test_garbage_lines_are_not_forwarded(self):
        w = WS(self.port)
        w.text("q")
        w.text("launch sm64")
        w.text("p 9 0 0 0 0 0 0 0")
        w.text("p 0 0 0 0 0 0 0 2")
        self.assertEqual(self.fifo_lines(expect=1), ["p 0 0.000 0.000 0.000 0.000 0.000 0.000 2"])
        self.assertEqual(self.fifo_lines(wait=0.2), [])
        for i in range(25):
            w.text("junk")
        got = w.recv()
        self.assertEqual(struct.unpack("!H", got[1][:2])[0], 1008)
        w.close()

    def test_silence_releases(self):
        self.app.hub.silence = 0.3
        w = WS(self.port)
        w.text("p 3 0 0 0 0 0 0 1")
        self.assertEqual(self.fifo_lines(expect=1), ["p 3 0.000 0.000 0.000 0.000 0.000 0.000 1"])
        self.assertEqual(self.fifo_lines(expect=1, timeout=2), ["P 3"])
        w.close()

    def test_heartbeat_keeps_pad(self):
        self.app.hub.silence = 0.4
        w = WS(self.port)
        w.text("p 0 0 0 0 0 0 0 1")
        self.fifo_lines(expect=1)
        for i in range(6):
            time.sleep(0.15)
            w.text("h")
        self.assertEqual(self.fifo_lines(wait=0.05), [])
        self.assertEqual(self.fifo_lines(expect=1, timeout=2), ["P 0"])
        w.close()

    def test_rate_is_limited_but_last_state_arrives(self):
        w = WS(self.port)
        for i in range(150):
            w.text("p 0 %.3f 0 0 0 0 0 0" % (i / 300.0))
        w.text("p 0 0.9 0 0 0 0 0 7")
        lines = []
        end = time.time() + 3
        while time.time() < end:
            lines += self.fifo_lines(wait=0.1)
            if lines and lines[-1].endswith(" 7"):
                break
        self.assertTrue(lines[-1].startswith("p 0 0.900"))
        self.assertLess(len(lines), 80)
        w.close()

    def test_connection_limit(self):
        socks = [WS(self.port) for _ in range(web.MAX_WS)]
        self.assertTrue(all(s.status == 101 for s in socks))
        extra = WS(self.port)
        self.assertEqual(extra.status, 503)
        extra.close()
        for s in socks:
            s.close()
        deadline = time.time() + 3
        while time.time() < deadline and self.srv.ws_count:
            time.sleep(0.02)
        w = WS(self.port)
        self.assertEqual(w.status, 101)
        w.close()


class TestUpload(WebCase):
    def upload(self, name, data, ctype="application/octet-stream", headers=None):
        return self.j("POST", "/api/upload?name=" + urllib.parse.quote(name, safe="%"), data, ctype=ctype, raw_body=True, headers=headers)

    def leftovers(self):
        return [n for n in os.listdir(self.data) if n.startswith(".upload")]

    def test_rom_in_all_byte_orders(self):
        for order in ("z64", "v64", "n64"):
            data, be = make_rom(order, title="ORDER %s" % order.upper())
            st, d = self.upload("My Game %s.%s" % (order, order), data)
            self.assertEqual(st, 200, d)
            res = d["result"]
            self.assertEqual(res["kind"], "rom")
            self.assertEqual(res["sha1"], sha1(be))
            self.assertEqual(res["converted"], order != "z64")
            self.assertIn("not one PiDen knows", res["message"])
            stored = os.path.join(self.data, "roms", res["file"])
            with open(stored, "rb") as f:
                self.assertEqual(f.read(), be)           # stored big-endian
        self.assertEqual(self.leftovers(), [])
        self.assertEqual(self.fifo_lines(expect=3), ["reload"] * 3)
        roms = self.ok("GET", "/api/roms")["roms"]
        self.assertEqual(len(roms), 3)

    def test_known_rom_is_recognised(self):
        data, be = make_rom("v64", title="SUPER TEST 64")
        self.write(os.path.join(self.home, "games", "sm64", "game.ini"),
                   open(os.path.join(self.home, "games", "sm64", "game.ini")).read().replace("rom_sha1 = ", "rom_sha1 = " + sha1(be)))
        st, d = self.upload("whatever.v64", data)
        self.assertEqual(st, 200, d)
        self.assertEqual(d["result"]["game"], "sm64")
        self.assertIn("Recognised as Super Test 64", d["result"]["message"])
        self.assertEqual(d["result"]["file"], "sm64.z64")
        self.assertEqual(self.ok("GET", "/api/games/sm64")["game"]["rom"], "sm64.z64")

    def zip_of(self, entries):
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
            for name, data in entries:
                z.writestr(name, data)
        return buf.getvalue()

    def test_zip(self):
        data, be = make_rom("n64", title="ZIPPED")
        st, d = self.upload("pack.zip", self.zip_of([("readme.txt", b"hi"), ("dir/Game.n64", data), ("__MACOSX/._Game.n64", b"junk")]))
        self.assertEqual(st, 200, d)
        self.assertEqual(d["result"]["sha1"], sha1(be))
        self.assertEqual(self.leftovers(), [])
        two = self.zip_of([("a.z64", make_rom()[0]), ("b.z64", make_rom(title="OTHER")[0])])
        st, d = self.upload("two.zip", two)
        self.assertEqual(st, 400)
        self.assertIn("exactly one", d["error"])
        st, d = self.upload("none.zip", self.zip_of([("a.txt", b"x")]))
        self.assertEqual(st, 400)
        st, d = self.upload("bad.zip", b"this is not a zip")
        self.assertEqual(st, 400)
        self.assertIn("zip", d["error"])
        # a zip entry that tries to escape never decides the stored name
        st, d = self.upload("evil.zip", self.zip_of([("../../../evil.z64", make_rom(title="EVIL")[0])]))
        self.assertEqual(st, 200, d)
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "evil.z64")))
        self.assertEqual(self.leftovers(), [])

    def test_zip_bomb_guard(self):
        with mock.patch.object(web_api, "MAX_ZIPPED_ROM", 0x1000):
            st, d = self.upload("big.zip", self.zip_of([("a.z64", make_rom(size=0x4000)[0])]))
        self.assertEqual(st, 400)
        self.assertEqual(self.leftovers(), [])

    def test_package(self):
        pkg = tar_gz([("piden-package.ini", PKG_INI.encode()), ("game.bin", b"BIN")])
        st, d = self.upload("sm64-pkg.tar.gz", pkg)
        self.assertEqual(st, 200, d)
        self.assertEqual(d["result"]["kind"], "package")
        self.assertIn("Super Test 64", d["result"]["message"])
        self.assertTrue(os.path.isfile(os.path.join(self.data, "games", "sm64", "game.bin")))
        st, d = self.upload("p.tgz", pkg)
        self.assertEqual(st, 200, d)
        self.assertEqual(self.leftovers(), [])

    def test_rejections(self):
        data = make_rom()[0]
        for name in ("x.exe", "x.txt", "x", "x.z64.exe", "x.tar", "x.gz", ".z64x", ""):
            st, d = self.upload(name, data)
            self.assertEqual(st, 400, name)
        st, d = self.j("POST", "/api/upload", data, ctype="application/octet-stream", raw_body=True)
        self.assertEqual(st, 400)
        st, d = self.upload("x.z64", data, ctype="application/json")
        self.assertEqual(st, 415)
        st, d = self.upload("x.z64", data, ctype="text/html")
        self.assertEqual(st, 415)
        st, d = self.upload("x.z64", b"not a rom at all " * 10)
        self.assertEqual(st, 400)
        self.assertIn("Not an N64 ROM", d["error"])
        st, d = self.upload("tiny.z64", b"\x80\x37\x12\x40")
        self.assertEqual(st, 400)
        self.assertEqual(self.leftovers(), [])
        self.assertFalse(os.path.isdir(os.path.join(self.data, "roms")) and os.listdir(os.path.join(self.data, "roms")))
        self.assertEqual(self.fifo_lines(), [])

    def test_hostile_names(self):
        data, be = make_rom(title="NAMES")
        for name in ("../../evil.z64", "..%2F..%2Fevil.z64", "a/b/c.z64", "..\\..\\x.z64", "%00.z64"):
            st, d = self.upload(name.replace("\\", "%5C"), data)
            self.assertEqual(st, 200, (name, d))
            self.assertNotIn("/", d["result"]["file"])
            self.assertNotIn("..", d["result"]["file"])
        for root, dirs, files in os.walk(self.tmp):
            if "evil.z64" in files:
                self.assertEqual(root, os.path.join(self.data, "roms"))
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "evil.z64")))

    def test_size_limits_and_framing(self):
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(("POST /api/upload?name=a.z64 HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/octet-stream\r\n"
                   "Content-Length: %d\r\n\r\n" % (web_api.MAX_UPLOAD + 1)).encode())
        resp = c.recv(4096)
        self.assertTrue(resp.startswith(b"HTTP/1.1 413"))
        self.assertIn(b"Connection: close", resp)
        c.close()
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"POST /api/upload?name=a.z64 HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/octet-stream\r\n\r\n")
        self.assertTrue(c.recv(4096).startswith(b"HTTP/1.1 411"))
        c.close()
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"POST /api/upload?name=a.z64 HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/octet-stream\r\nContent-Length: 0\r\n\r\n")
        self.assertTrue(c.recv(4096).startswith(b"HTTP/1.1 400"))
        c.close()
        # not enough free space
        with mock.patch("shutil.disk_usage", return_value=mock.Mock(free=1000)):
            st, d = self.upload("a.z64", make_rom()[0])
        self.assertEqual(st, 507)
        # a cut-off upload leaves nothing behind and frees the slot
        c = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        c.sendall(b"POST /api/upload?name=a.z64 HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/octet-stream\r\nContent-Length: 5000\r\n\r\n" + b"x" * 100)
        c.close()
        time.sleep(0.5)
        deadline = time.time() + 3
        while time.time() < deadline and (self.leftovers() or self.app.upload_lock.locked()):
            time.sleep(0.05)
        self.assertEqual(self.leftovers(), [])
        self.assertFalse(self.app.upload_lock.locked())
        st, d = self.upload("ok.z64", make_rom()[0])
        self.assertEqual(st, 200)

    def test_streaming_not_buffered(self):
        # a body bigger than the JSON limit goes through (it is streamed to a file, not read into memory)
        data = bytearray(make_rom(size=3 * 1024 * 1024)[0])
        with mock.patch("piden.roms.install_rom", wraps=None) as m:
            m.return_value = {"kind": "rom", "file": "x.z64", "game": "", "label": "", "sha1": "0", "converted": False}
            seen = {}

            def fake_install(path):
                seen["size"] = os.path.getsize(path)
                seen["dir"] = os.path.dirname(path)
                return m.return_value
            with mock.patch("piden.roms.install", fake_install):
                st, d = self.upload("big.z64", bytes(data))
        self.assertEqual(st, 200, d)
        self.assertEqual(seen["size"], len(data))
        self.assertTrue(seen["dir"].startswith(self.data))          # temp file lives inside PIDEN_DATA
        self.assertFalse(os.path.exists(seen["dir"]))

    def test_slow_install_becomes_a_job(self):
        data, be = make_rom(title="SLOW")
        from piden import roms
        real = roms.install

        def slow(path):
            time.sleep(0.6)
            return real(path)
        with mock.patch("piden.roms.install", slow), mock.patch.object(web_api, "UPLOAD_WAIT", 0.05):
            st, d = self.upload("slow.z64", data)
            self.assertEqual(st, 202)
            self.assertEqual(d["state"], "running")
            st2, d2 = self.upload("second.z64", data)       # the slot is busy until the first finishes
            self.assertEqual(st2, 409)
            jid = d["id"]
            for i in range(100):
                st, d = self.j("GET", "/api/jobs/" + jid)
                if d["state"] != "running":
                    break
                time.sleep(0.05)
        self.assertEqual(d["state"], "done")
        self.assertEqual(d["result"]["sha1"], sha1(be))
        self.assertEqual(self.j("GET", "/api/jobs/j99999")[0], 404)
        self.assertEqual(self.leftovers(), [])

    def test_clean_upload_name(self):
        c = web_api.clean_upload_name
        self.assertEqual(c("Mario 64 (USA).Z64"), ("Mario_64_USA.z64", ".z64"))
        self.assertEqual(c("a.TAR.GZ"), ("a.tar.gz", ".tar.gz"))
        self.assertEqual(c("../../x.rom")[0], "x.rom")
        self.assertEqual(c("..z64")[0], "upload.z64")
        with self.assertRaises(web_api.ApiError):
            c("x" * 300 + ".z64")


class TestFrame(WebCase):
    def bmp(self, w=4, h=2, fill=7):
        row = bytes([fill]) * (w * 3)
        row += b"\0" * (-len(row) % 4)
        body = row * h
        return (b"BM" + struct.pack("<IHHI", 54 + len(body), 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(body), 0, 0, 0, 0) + body)

    def test_frame_and_ask(self):
        os.environ.pop("PIDEN_FAKE")
        frame = self.bmp()
        self.write(os.path.join(self.run_dir, "x"), "")
        with open(os.path.join(self.run_dir, "frame.bmp"), "wb") as f:
            f.write(frame)
        st, r, body = self.req("GET", "/api/frame.bmp")
        self.assertEqual(st, 200)
        self.assertEqual(r.getheader("Content-Type"), "image/bmp")
        self.assertEqual(r.getheader("Cache-Control"), "no-store")
        self.assertEqual(body, frame)
        self.assertEqual(self.fifo_lines(), ["s 320"])
        time.sleep(0.1)
        self.req("GET", "/api/frame.bmp?w=480")
        time.sleep(0.1)
        self.req("GET", "/api/frame.bmp?w=999")
        time.sleep(0.1)
        self.req("GET", "/api/frame.bmp?w=abc")
        self.assertEqual(self.fifo_lines(), ["s 480", "s 640", "s 320"])

    def test_waits_for_a_fresh_picture(self):
        os.environ.pop("PIDEN_FAKE")
        path = os.path.join(self.run_dir, "frame.bmp")
        old = self.bmp(fill=1)
        with open(path, "wb") as f:
            f.write(old)
        os.utime(path, (time.time() - 60, time.time() - 60))
        new = self.bmp(fill=9)

        def writer():
            time.sleep(0.1)
            tmp = path + ".tmp"
            with open(tmp, "wb") as f:
                f.write(new)
            os.replace(tmp, path)
        threading.Thread(target=writer).start()
        st, r, body = self.req("GET", "/api/frame.bmp")
        self.assertEqual(body, new)

    def test_no_picture(self):
        os.environ.pop("PIDEN_FAKE")
        t = time.time()
        st, data = self.j("GET", "/api/frame.bmp")
        self.assertEqual(st, 404)
        self.assertLess(time.time() - t, 2)
        with open(os.path.join(self.run_dir, "frame.bmp"), "wb") as f:
            f.write(b"not a bmp")
        self.assertEqual(self.j("GET", "/api/frame.bmp")[0], 404)

    def test_fake_mode_makes_a_test_picture(self):
        st, r, body = self.req("GET", "/api/frame.bmp?w=320")
        self.assertEqual(st, 200)
        self.assertEqual(body[:2], b"BM")
        self.assertEqual(struct.unpack("<ii", body[18:26]), (320, 180))

    def test_preview_switch(self):
        self.set_cfg("remote_preview", "0")
        st, data = self.j("GET", "/api/frame.bmp")
        self.assertEqual(st, 403)
        self.assertEqual(self.fifo_lines(), [])
        self.assertFalse(self.ok("GET", "/api/state")["preview_enabled"])


class TestUpdate(WebCase):
    def test_check_and_apply_with_log(self):
        d = self.ok("GET", "/api/update")
        self.assertTrue(d["data"]["available"])
        self.assertFalse(d["applying"])
        st, d = self.j("POST", "/api/update/apply", {})
        self.assertEqual(st, 202)
        st, d2 = self.j("POST", "/api/update/apply", {})
        self.assertEqual(st, 409)
        lines, since = [], 0
        for i in range(100):
            d = self.ok("GET", "/api/update/log?since=%d" % since)
            lines += d["lines"]
            since = d["next"]
            if not d["running"]:
                break
            time.sleep(0.1)
        self.assertEqual(lines[-1], "ok")
        self.assertTrue(d["ok"])
        self.assertIn("Fast-forwarding to fake001", lines)
        self.assertEqual(self.ok("GET", "/api/update/log?since=%d" % since)["lines"], [])
        self.assertFalse(self.ok("GET", "/api/update?fresh=1")["data"]["available"])

    def test_not_while_a_game_runs(self):
        self.set_state("game sm64 5\n")
        st, d = self.j("POST", "/api/update/apply", {})
        self.assertEqual(st, 409)
        self.assertIn("game", d["error"])

    def test_failed_update_is_reported(self):
        def failing():
            yield "step"
            yield "failed: no network"
        with mock.patch("piden.update.apply", failing):
            self.assertEqual(self.j("POST", "/api/update/apply", {})[0], 202)
            for i in range(50):
                d = self.ok("GET", "/api/update/log")
                if not d["running"]:
                    break
                time.sleep(0.05)
        self.assertFalse(d["ok"])
        self.assertEqual(d["lines"][-1], "failed: no network")


class TestSettingsApi(WebCase):
    def test_wifi(self):
        d = self.ok("GET", "/api/wifi")
        self.assertEqual(d["status"]["state"], "connected")
        self.assertEqual(d["networks"], [])
        d = self.ok("POST", "/api/wifi/scan", {})
        self.assertEqual(d["state"], "done")
        names = [n["ssid"] for n in d["result"]["networks"]]
        self.assertIn("Neighbour-5G", names)
        d = self.ok("GET", "/api/wifi")
        self.assertEqual(len(d["networks"]), len(names))
        self.assertFalse(d["scanning"])
        st, d = self.j("POST", "/api/wifi/connect", {"ssid": "Neighbour-5G", "psk": "wrongpass"})
        self.assertEqual(st, 400)
        self.assertTrue(d["error"])
        self.assertNotIn("wrongpass", json.dumps(d))
        d = self.ok("POST", "/api/wifi/connect", {"ssid": "Neighbour-5G", "psk": "goodpassword"})
        self.assertEqual(d["result"]["status"]["ssid"], "Neighbour-5G")
        self.assertNotIn("goodpassword", json.dumps(d))
        self.ok("POST", "/api/wifi/forget", {"ssid": "Neighbour-5G"})
        self.assertEqual(self.j("POST", "/api/wifi/connect", {})[0], 400)
        self.assertEqual(self.j("POST", "/api/wifi/connect", {"ssid": "x" * 100})[0], 400)

    def test_bluetooth(self):
        d = self.ok("GET", "/api/bt")
        self.assertTrue(d["devices"])
        mac = d["devices"][0]["mac"]
        st, d = self.j("POST", "/api/bt/scan", {"seconds": 4})
        self.assertIn(st, (200, 202))
        for i in range(60):
            d = self.ok("GET", "/api/bt")
            if not d["scanning"]:
                break
            time.sleep(0.1)
        self.assertTrue(d["found"])
        found = d["found"][0]["mac"]
        d = self.ok("POST", "/api/bt/pair", {"mac": found})
        self.assertEqual(d["state"], "done")
        self.ok("POST", "/api/bt/connect", {"mac": mac})
        self.ok("POST", "/api/bt/remove", {"mac": found})
        d = self.ok("POST", "/api/bt/power", {"on": False})
        self.assertFalse(d["status"]["powered"])
        self.ok("POST", "/api/bt/power", {"on": True})
        for bad in ({"mac": "nope"}, {"mac": "AA:BB:CC:DD:EE:FF;rm"}, {}):
            self.assertEqual(self.j("POST", "/api/bt/pair", bad)[0], 400)
        self.assertEqual(self.j("POST", "/api/bt/power", {"on": "yes"})[0], 400)
        self.assertEqual(self.j("POST", "/api/bt/scan", {"seconds": "x"})[0], 400)

    def test_config(self):
        d = self.ok("GET", "/api/config")
        self.assertEqual(sorted(d), sorted(["player_name", "home_combo", "home_hold_ms", "remote_preview", "ui_scale", "pin_set"]))
        d = self.ok("POST", "/api/config", {"player_name": "Ada", "home_combo": ["guide", "l+r+start"], "home_hold_ms": 2000, "remote_preview": False})
        self.assertEqual((d["player_name"], d["home_combo"], d["home_hold_ms"], d["remote_preview"]), ("Ada", "guide,l+r+start", "2000", "0"))
        from piden import config
        self.assertEqual(config.get("player_name"), "Ada")
        self.assertEqual(self.fifo_lines(), ["reload"])
        for bad in ({"player_name": ""}, {"home_hold_ms": 5}, {"home_combo": "nope"}, {"web_port": "81"}, {"web_enabled": "0"},
                    {"update_remote": "x"}, {"web_pin": "has space"}, {}, {"player_name": ["a"]}):
            st, data = self.j("POST", "/api/config", bad)
            self.assertEqual(st, 400, bad)
        self.assertEqual(config.get("web_port"), "80")
        self.assertEqual(self.fifo_lines(), [])
        d = self.ok("POST", "/api/config", {"web_pin": "abc"})
        self.assertTrue(d["pin_set"])
        self.assertNotIn("abc", json.dumps(d))

    def test_oc_bindings_sys(self):
        d = self.ok("GET", "/api/oc")
        self.assertEqual(d["current"], "stock")
        self.assertEqual([p["preset"] for p in d["presets"]], ["stock", "mild", "fast"])
        d = self.ok("POST", "/api/oc", {"preset": "mild"})
        self.assertTrue(d["reboot_required"])
        self.assertEqual(self.j("POST", "/api/oc", {"preset": "turbo"})[0], 400)
        d = self.ok("GET", "/api/bindings")
        self.assertEqual(d["scope"], "default")
        self.assertIn(["a", "pad:a"], [[b["action"], b["sources"]] for b in d["bindings"]])
        self.assertIn("key.start", [b["action"] for b in d["bindings"]])
        d = self.ok("POST", "/api/bindings", {"scope": "sm64", "action": "a", "sources": "pad:b"})
        self.assertIn(["a", "pad:b"], [[b["action"], b["sources"]] for b in d["bindings"]])
        d = self.ok("GET", "/api/bindings?scope=sm64")
        self.assertIn(["a", "pad:b"], [[b["action"], b["sources"]] for b in d["bindings"]])
        d = self.ok("POST", "/api/bindings", {"scope": "sm64", "reset": True})
        self.assertIn(["a", "pad:a"], [[b["action"], b["sources"]] for b in d["bindings"]])
        self.assertEqual(self.j("POST", "/api/bindings", {"scope": "nope", "action": "a", "sources": "pad:b"})[0], 404)
        self.assertEqual(self.j("POST", "/api/bindings", {"action": "zzz", "sources": "pad:b"})[0], 400)
        self.assertEqual(self.j("POST", "/api/bindings", {"action": "a", "sources": "bogus"})[0], 400)
        self.assertEqual(self.ok("POST", "/api/sys", {"action": "restart-ui"})["action"], "restart-ui")
        self.assertEqual(self.j("POST", "/api/sys", {"action": "format-disk"})[0], 400)
        self.assertEqual(self.j("POST", "/api/sys", {})[0], 400)

    def test_busy_exclusive_jobs(self):
        started = threading.Event()
        release = threading.Event()

        def slow(secs):
            started.set()
            release.wait(3)
            return []
        with mock.patch("piden.bt.scan", slow):
            st, d = self.j("POST", "/api/bt/scan", {"seconds": 3})
            self.assertEqual(st, 202)
            started.wait(2)
            st, d2 = self.j("POST", "/api/bt/scan", {"seconds": 3})
            self.assertEqual(st, 409)
            self.assertTrue(self.ok("GET", "/api/bt")["scanning"])
            self.assertEqual(self.ok("GET", "/api/state")["screen"], "off")      # other requests are not blocked
            release.set()
            for i in range(50):
                j = self.ok("GET", "/api/jobs/" + d["id"])
                if j["state"] != "running":
                    break
                time.sleep(0.05)
        self.assertEqual(j["state"], "done")

    def test_unexpected_error_is_500_and_json(self):
        with mock.patch("piden.games.list_games", side_effect=RuntimeError("boom <b>")), \
                mock.patch("traceback.print_exc"):
            st, r, body = self.req("GET", "/api/games")
        self.assertEqual(st, 500)
        self.assertNotIn(b"boom", body)
        self.assertEqual(self.req("GET", "/api/auth")[0], 200)

    def test_pidenerror_text_passes_through(self):
        with mock.patch("piden.system.sys_info", side_effect=web_api.PidenError("Nope: it broke")):
            st, data = self.j("GET", "/api/sysinfo")
        self.assertEqual((st, data["error"]), (400, "Nope: it broke"))
        from piden.errors import ToolMissing
        with mock.patch("piden.system.sys_info", side_effect=ToolMissing("nmcli is not installed")):
            st, data = self.j("GET", "/api/sysinfo")
        self.assertEqual(st, 503)


class TestServerProcess(Env):
    def free_port(self):
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        p = s.getsockname()[1]
        s.close()
        return p

    def test_bind_falls_back(self):
        from piden import config
        busy = socket.socket()
        busy.bind(("0.0.0.0", 0))
        busy.listen(1)
        self.addCleanup(busy.close)
        config.set("web_port", str(busy.getsockname()[1]))
        fallback_free = True
        try:
            probe = socket.socket()
            probe.bind(("0.0.0.0", web.FALLBACK_PORT))
            probe.close()
        except OSError:
            fallback_free = False
        srv = web.bind(web_api.App())
        if fallback_free:
            self.assertIsNotNone(srv)
            self.assertEqual(srv.server_address[1], web.FALLBACK_PORT)
        if srv:
            srv.server_close()

    def test_port_file(self):
        os.makedirs(self.run_dir, 0o700)
        web.write_port(8123)
        with open(os.path.join(self.run_dir, "web.port")) as f:
            self.assertEqual(f.read(), "8123\n")
        web.remove_port(9999)
        self.assertTrue(os.path.exists(os.path.join(self.run_dir, "web.port")))
        web.remove_port(8123)
        self.assertFalse(os.path.exists(os.path.join(self.run_dir, "web.port")))
        from piden import system
        os.environ["PIDEN_FAKE"] = "1"
        web.write_port(8124)
        self.assertTrue(system.web_url().endswith(":8124"))

    def test_main_starts_and_stops_on_sigterm(self):
        from piden import config
        port = self.free_port()
        config.set("web_port", str(port))
        env = dict(os.environ, PIDEN_FAKE="1", PYTHONPATH=ROOT)
        p = subprocess.Popen([sys.executable, "-s", "-m", "piden.web"], env=env, stderr=subprocess.PIPE)
        self.addCleanup(lambda: p.poll() is None and p.kill())
        portfile = os.path.join(self.run_dir, "web.port")
        deadline = time.time() + 10
        while time.time() < deadline and not os.path.exists(portfile):
            time.sleep(0.05)
        self.assertTrue(os.path.exists(portfile))
        self.assertEqual(open(portfile).read().strip(), str(port))
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        c.request("GET", "/api/auth")
        self.assertEqual(c.getresponse().status, 200)
        c.close()
        p.send_signal(signal.SIGTERM)
        self.assertEqual(p.wait(timeout=10), 0)
        self.assertFalse(os.path.exists(portfile))

    def test_sigterm_releases_pads(self):
        from piden import config
        os.makedirs(self.run_dir, 0o700)
        fifo = os.path.join(self.run_dir, "in")
        os.mkfifo(fifo)
        rfd = os.open(fifo, os.O_RDWR | os.O_NONBLOCK)
        self.addCleanup(os.close, rfd)
        port = self.free_port()
        config.set("web_port", str(port))
        env = dict(os.environ, PIDEN_FAKE="1", PYTHONPATH=ROOT)
        p = subprocess.Popen([sys.executable, "-s", "-m", "piden.web"], env=env, stderr=subprocess.PIPE)
        self.addCleanup(lambda: p.poll() is None and p.kill())
        portfile = os.path.join(self.run_dir, "web.port")
        deadline = time.time() + 10
        while time.time() < deadline and not os.path.exists(portfile):
            time.sleep(0.05)
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        c.request("POST", "/api/pad", body=json.dumps({"client": "k", "pad": 1, "held": 1}), headers={"Content-Type": "application/json"})
        c.getresponse().read()
        c.close()
        time.sleep(0.2)
        p.send_signal(signal.SIGTERM)
        p.wait(timeout=10)
        data = b""
        try:
            while True:
                data += os.read(rfd, 4096)
        except BlockingIOError:
            pass
        self.assertEqual(data.decode().split("\n")[:-1], ["p 1 0.000 0.000 0.000 0.000 0.000 0.000 1", "P 1"])


if __name__ == "__main__":
    unittest.main()
