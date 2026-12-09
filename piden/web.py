"""The PiDen web remote: `python3 -s -m piden.web`.

Standard-library HTTP server for the page in web/ and the JSON API (web_api.py), a hand-written WebSocket for
the low-latency pad path (web_ws.py) and the channel to the menu / game (web_remote.py). See docs/web-remote.md.
"""

import json
import os
import re
import signal
import socket
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qsl, urlsplit

from . import paths, web_api, web_auth, web_remote, web_ws
from .errors import PidenError, ToolMissing

MAX_JSON = 64 * 1024
MAX_HEADER_BYTES = 16 * 1024
MAX_CONNECTIONS = 40
MAX_WS = 8
FALLBACK_PORT = 8080

MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".ico": "image/x-icon",
    ".json": "application/json",
    ".webmanifest": "application/manifest+json",
    ".txt": "text/plain; charset=utf-8",
}

OFF_PAGE = (b"<!doctype html><html lang=en><head><meta charset=utf-8>"
            b"<meta name=viewport content='width=device-width,initial-scale=1'><title>PiDen remote</title>"
            b"<style>body{background:#101218;color:#C8CCD4;font:18px system-ui,sans-serif;display:grid;"
            b"place-items:center;min-height:100vh;margin:0;text-align:center}h1{color:#FFB347}</style></head>"
            b"<body><main><h1>The remote is switched off</h1>"
            b"<p>Turn it on again in the PiDen settings on the screen, or set web_enabled to 1.</p>"
            b"</main></body></html>")


def web_dir():
    return os.path.join(paths.home(), "web")


def build_static(root):
    """Allow-list: {'/name': (abs path, content type)} for the regular files under ROOT, built once."""
    out = {}
    ok_name = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,80}")

    def walk(d, prefix, depth):
        try:
            entries = sorted(os.scandir(d), key=lambda e: e.name)
        except OSError:
            return
        for e in entries:
            if not ok_name.fullmatch(e.name) or e.is_symlink():
                continue
            if e.is_dir(follow_symlinks=False) and depth < 3:
                walk(e.path, prefix + e.name + "/", depth + 1)
            elif e.is_file(follow_symlinks=False):
                ext = os.path.splitext(e.name)[1].lower()
                if ext in MIME:
                    out[prefix + e.name] = (e.path, MIME[ext])

    walk(root, "/", 0)
    if "/index.html" in out:
        out["/"] = out["/index.html"]
    return out


class Req:
    """What an endpoint sees of a request."""

    def __init__(self, h, method, path, query):
        self.h = h
        self.method = method
        self.path = path
        self.query = query
        self.addr = h.client_address[0]
        self.token = web_auth.parse_cookie(h.headers.get("Cookie"))
        self.rfile = h.rfile
        self.cookies = []
        self._json = None
        self.content_length = h.body_length

    def body_done(self):
        self.h.body_left = 0

    def set_cookie(self, value, max_age=web_auth.SESSION_SECONDS):
        self.cookies.append("%s=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%d" % (web_auth.COOKIE, value, max_age))

    def json(self):
        if self._json is None:
            n = self.h.body_left or 0
            if n > MAX_JSON:
                raise web_api.ApiError(413, "The request is too big", close=True)
            raw = self.rfile.read(n) if n else b""
            self.h.body_left = 0
            if not raw.strip():
                self._json = {}
            else:
                try:
                    self._json = json.loads(raw.decode("utf-8"))
                except (ValueError, UnicodeDecodeError):
                    raise web_api.ApiError(400, "The request body is not valid JSON")
            if not isinstance(self._json, dict):
                raise web_api.ApiError(400, "The request body must be a JSON object")
        return self._json


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 30
    server_version = "PiDen"
    sys_version = ""

    def setup(self):
        super().setup()
        try:
            self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError:
            pass

    # quiet: errors go to stderr from handle_error, not one line per request
    def log_message(self, fmt, *args):
        pass

    @property
    def app(self):
        return self.server.app

    # ---- header limits
    def parse_request(self):
        self.body_left = 0
        self.body_length = None
        if not super().parse_request():
            return False
        if len(self.raw_requestline) > 8192:
            self.close_connection = True
            self.send_error(414)
            return False
        if sum(len(k) + len(v) + 4 for k, v in self.headers.items()) > MAX_HEADER_BYTES:
            self.close_connection = True
            self.send_error(431)
            return False
        return True

    def handle_one_request(self):
        try:
            super().handle_one_request()
        except (ConnectionError, TimeoutError, socket.timeout):
            self.close_connection = True

    # ---- verbs
    def do_GET(self):
        self._handle("GET")

    def do_HEAD(self):
        self._handle("HEAD")

    def do_POST(self):
        self._handle("POST")

    def do_PUT(self):
        self._handle("PUT")

    do_DELETE = do_PATCH = do_OPTIONS = do_PUT

    # ---- sending
    def _headers(self, ctype, length, api, extra=None, csp=True):
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(length))
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Cache-Control", "no-store" if api else "no-cache")
        if csp:
            host = self.headers.get("Host", "")
            ws = " ws://%s wss://%s" % (host, host) if web_auth.host_ok(host) else ""
            self.send_header(
                "Content-Security-Policy",
                "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data: blob:; "
                "connect-src 'self'%s; manifest-src 'self'; base-uri 'none'; form-action 'self'; "
                "frame-ancestors 'none'" % ws)
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        if self.close_connection:
            self.send_header("Connection", "close")

    def _send(self, status, body, ctype, api=True, extra=None, cookies=()):
        self.send_response(status)
        self._headers(ctype, len(body), api, extra)
        for c in cookies:
            self.send_header("Set-Cookie", c)
        self.end_headers()
        if self.command != "HEAD" and status not in (204, 304):
            self.wfile.write(body)

    def _json(self, status, obj, cookies=(), extra=None):
        self._send(status, json.dumps(obj, separators=(",", ":")).encode("utf-8"),
                   "application/json; charset=utf-8", True, extra, cookies)

    def _error(self, status, message, **extra):
        if extra.pop("close", False):
            self.close_connection = True
        hdr = {}
        if "retry_after" in extra:
            hdr["Retry-After"] = str(extra["retry_after"])
        if status == 405 and "allow" in extra:
            hdr["Allow"] = extra.pop("allow")
        body = {"error": message}
        body.update(extra)
        self._json(status, body, extra=hdr)

    # ---- request handling
    def _handle(self, method):
        try:
            self._dispatch(method)
        except web_api.ApiError as e:
            self._error(e.status, e.message, **e.extra)
        except ToolMissing as e:
            self._error(503, e.message)
        except PidenError as e:
            code = 404 if e.message.startswith("Unknown game") else 400
            self._error(code, e.message)
        except (ConnectionError, TimeoutError, socket.timeout):
            self.close_connection = True
        except Exception:
            import traceback
            traceback.print_exc(file=sys.stderr)
            try:
                self._error(500, "Something went wrong inside the remote")
            except Exception:
                self.close_connection = True
        finally:
            self._drain()

    def _drain(self):
        n = getattr(self, "body_left", 0)
        if n and not self.close_connection:
            if n > MAX_JSON:
                self.close_connection = True
                return
            try:
                self.rfile.read(n)
            except (OSError, ValueError):
                self.close_connection = True
            self.body_left = 0
        elif n:
            self.body_left = 0

    def _dispatch(self, method):
        app = self.app
        hdr = self.headers
        # body framing first, so every error path knows whether to close
        if "Transfer-Encoding" in hdr:
            self.close_connection = True
            raise web_api.ApiError(501, "Chunked requests are not supported", close=True)
        cl = hdr.get("Content-Length")
        if cl is not None:
            if not re.fullmatch(r"[0-9]{1,12}", cl.strip()):
                raise web_api.ApiError(400, "Bad Content-Length", close=True)
            self.body_length = self.body_left = int(cl)
        if not web_auth.host_ok(hdr.get("Host")):
            raise web_api.ApiError(421, "This address is not allowed. Use the IP address shown on the device.",
                                   close=True)
        sp = urlsplit(self.path)
        path = sp.path
        if not web_auth.origin_ok(hdr.get("Host"), hdr.get("Origin"), hdr.get("Referer")):
            raise web_api.ApiError(403, "Cross-site request refused", close=True)
        if app.cfg().get("web_enabled") == "0":
            self.close_connection = True
            self._send(503, OFF_PAGE, "text/html; charset=utf-8", api=True)
            return
        if path == "/ws":
            return self._ws(method)
        if path.startswith("/api/"):
            return self._api(method, path, sp.query)
        if method not in ("GET", "HEAD"):
            raise web_api.ApiError(405, "Method not allowed", allow="GET, HEAD")
        self._static(path)

    # ---- API
    def _api(self, method, path, qs):
        app = self.app
        found = web_api.find_route(method, path)
        if found is None:
            raise web_api.ApiError(404, "Unknown API call")
        if found[0] == "405":
            raise web_api.ApiError(405, "Method not allowed", allow=", ".join(found[1]))
        (fn, public), groups = found
        if method == "HEAD":
            method = "GET"
        pin = app.pin()
        req = Req(self, method, path, dict(parse_qsl(qs, keep_blank_values=True, max_num_fields=20)))
        if pin and not public and not app.auth.valid(req.token):
            raise web_api.ApiError(401, "PIN required", pin_required=True)
        if method == "POST":
            ctype = (hdr_type(self.headers.get("Content-Type")))
            allowed = web_api.UPLOAD_TYPES if fn is web_api.ep_upload else ("application/json",)
            if ctype not in allowed:
                raise web_api.ApiError(415, "Wrong content type", close=True)
            if fn is not web_api.ep_upload and (self.body_length or 0) > MAX_JSON:
                raise web_api.ApiError(413, "The request is too big", close=True)
        out = fn(app, req, *groups)
        status = 200
        if isinstance(out, tuple):
            status, out = out
        if isinstance(out, web_api.Response):
            self._send(out.status, out.body, out.ctype, True, out.headers)
        else:
            self._json(status, out, cookies=req.cookies)

    # ---- static
    def _static(self, path):
        app = self.app
        if "%" in path or ".." in path or "//" in path or "\\" in path or "\0" in path:
            raise web_api.ApiError(404, "Not found")
        if path == "/favicon.ico" and path not in app.static:
            self._send_empty()
            return
        if path.startswith("/covers/"):
            m = re.fullmatch(r"/covers/([a-z0-9][a-z0-9_-]{0,31})\.png", path)
            if not m:
                raise web_api.ApiError(404, "Not found")
            if app.pin() and not app.auth.valid(web_auth.parse_cookie(self.headers.get("Cookie"))):
                raise web_api.ApiError(401, "PIN required", pin_required=True)
            f = os.path.join(paths.games_dir(), m.group(1), "cover.png")
            entry = (f, "image/png") if os.path.isfile(f) and not os.path.islink(f) else None
        else:
            entry = app.static.get(path)
        if entry is None:
            raise web_api.ApiError(404, "Not found")
        try:
            st = os.stat(entry[0])
            etag = '"%x-%x"' % (st.st_mtime_ns, st.st_size)
            if self.headers.get("If-None-Match") == etag:
                self.send_response(304)
                self.send_header("ETag", etag)
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                return
            with open(entry[0], "rb") as f:
                body = f.read(4 * 1024 * 1024)
        except OSError:
            raise web_api.ApiError(404, "Not found")
        self._send(200, body, entry[1], api=False, extra={"ETag": etag})

    def _send_empty(self):
        self.send_response(204)
        self.send_header("Cache-Control", "max-age=86400")
        self.end_headers()

    # ---- WebSocket
    def _ws(self, method):
        app = self.app
        h = self.headers
        if method != "GET":
            raise web_api.ApiError(405, "Method not allowed", allow="GET")
        key = h.get("Sec-WebSocket-Key", "")
        if ("websocket" not in h.get("Upgrade", "").lower() or "upgrade" not in h.get("Connection", "").lower()
                or h.get("Sec-WebSocket-Version") != "13" or not web_ws.key_ok(key)):
            raise web_api.ApiError(400, "This address is for WebSocket connections", close=True)
        if app.pin() and not app.auth.valid(web_auth.parse_cookie(h.get("Cookie"))):
            raise web_api.ApiError(401, "PIN required", pin_required=True, close=True)
        with self.server.ws_lock:
            if self.server.ws_count >= MAX_WS:
                raise web_api.ApiError(503, "Too many controller connections", close=True)
            self.server.ws_count += 1
            self.server.ws_serial += 1
            cid = "ws%d/%s" % (self.server.ws_serial, self.client_address[0])
        try:
            self.close_connection = True
            self.send_response(101)
            self.send_header("Upgrade", "websocket")
            self.send_header("Connection", "Upgrade")
            self.send_header("Sec-WebSocket-Accept", web_ws.accept_key(key))
            self.end_headers()
            self.connection.settimeout(30)
            self._ws_loop(cid)
        finally:
            app.hub.disconnect(cid)
            with self.server.ws_lock:
                self.server.ws_count -= 1

    def _ws_close(self, code):
        try:
            self.wfile.write(web_ws.encode_frame(web_ws.OP_CLOSE, code.to_bytes(2, "big")))
        except OSError:
            pass

    def _ws_loop(self, cid):
        hub = self.app.hub
        bad = 0
        while True:
            try:
                op, payload, fin = web_ws.read_frame(self.rfile)
            except web_ws.WSError as e:
                if e.code:
                    self._ws_close(e.code)
                return
            except (OSError, ValueError):
                return
            try:
                if op == web_ws.OP_CLOSE:
                    self._ws_close(1000)
                    return
                if op == web_ws.OP_PING:
                    self.wfile.write(web_ws.encode_frame(web_ws.OP_PONG, payload))
                elif op == web_ws.OP_PONG:
                    pass
                elif op == web_ws.OP_TEXT and fin:
                    try:
                        text = payload.decode("utf-8")
                    except UnicodeDecodeError:
                        self._ws_close(1007)
                        return
                    lines = text.split("\n")
                    if len(lines) > 32:
                        self._ws_close(1009)
                        return
                    items = []
                    for ln in lines:
                        if not ln.strip():
                            continue
                        it = web_remote.parse_line(ln)
                        if it is None:
                            bad += 1
                        items.append(it)
                    if bad > 20:
                        self._ws_close(1008)
                        return
                    hub.submit(cid, items)
                else:
                    self._ws_close(1003)
                    return
            except OSError:
                return


def hdr_type(value):
    return (value or "").split(";")[0].strip().lower()


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True
    request_queue_size = 32

    def __init__(self, addr, app):
        self.app = app
        self.slots = threading.BoundedSemaphore(MAX_CONNECTIONS)
        self.ws_lock = threading.Lock()
        self.ws_count = 0
        self.ws_serial = 0
        super().__init__(addr, Handler)

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            try:
                request.sendall(b"HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            except OSError:
                pass
            self.shutdown_request(request)
            return
        super().process_request(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.slots.release()

    def handle_error(self, request, client_address):
        exc = sys.exc_info()[1]
        if isinstance(exc, (ConnectionError, TimeoutError, socket.timeout)):
            return
        super().handle_error(request, client_address)


def make_server(host="0.0.0.0", port=0, app=None):
    app = app or web_api.App()
    app.static = build_static(web_dir())
    srv = Server((host, port), app)
    app.port = srv.server_address[1]
    return srv


def write_port(port):
    try:
        paths.ensure_run()
        paths.atomic_write(os.path.join(paths.run_dir(), "web.port"), "%d\n" % port, 0o644)
    except PidenError as e:
        print("piden-web: %s" % e.message, file=sys.stderr)


def remove_port(port):
    p = os.path.join(paths.run_dir(), "web.port")
    try:
        with open(p) as f:
            if f.read().strip() == str(port):
                os.unlink(p)
    except OSError:
        pass


def bind(app):
    """Bind the configured port; fall back to 8080 when it is not allowed or taken."""
    from . import config
    try:
        want = int(config.get("web_port"))
    except (PidenError, ValueError):
        want = 80
    tried = []
    for port in (want, FALLBACK_PORT):
        if port in tried:
            continue
        tried.append(port)
        try:
            return make_server("0.0.0.0", port, app)
        except OSError as e:
            print("piden-web: cannot use port %d: %s" % (port, e.strerror or e), file=sys.stderr)
    return None


def main():
    threading.stack_size(1024 * 1024)
    app = web_api.App()
    srv = bind(app)
    if srv is None:
        return 1
    write_port(app.port)
    print("piden-web: listening on port %d" % app.port, file=sys.stderr)

    def stop(signum, frame):
        threading.Thread(target=srv.shutdown, daemon=True).start()

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    try:
        srv.serve_forever(poll_interval=0.5)
    finally:
        app.hub.close()
        srv.server_close()
        remove_port(app.port)
    return 0


if __name__ == "__main__":
    sys.exit(main())
