"""Web remote: the JSON API. Endpoint functions take (app, req, *url_groups) and return a dict, (status, dict)
or a Response. Errors are ApiError or PidenError."""

import os
import re
import shutil
import tempfile
import threading
import time
import traceback
import sys

from . import paths
from .errors import PidenError, ToolMissing
from . import web_remote as remote

MAX_UPLOAD = 600 * 1024 * 1024
MAX_ZIPPED_ROM = 128 * 1024 * 1024
UPLOAD_EXTS = (".tar.gz", ".tgz", ".z64", ".n64", ".v64", ".rom", ".zip")
ROM_EXTS = (".z64", ".n64", ".v64", ".rom")
UPLOAD_TYPES = ("application/octet-stream", "application/zip", "application/x-zip-compressed",
                "application/gzip", "application/x-gzip")
PUBLIC_CONFIG = ("player_name", "home_combo", "home_hold_ms", "remote_preview", "ui_scale")
EDITABLE_CONFIG = PUBLIC_CONFIG + ("web_pin",)
JOB_WAIT = 25.0
UPLOAD_WAIT = 20.0


class ApiError(Exception):
    def __init__(self, status, message, **extra):
        Exception.__init__(self, message)
        self.status = status
        self.message = message
        self.extra = extra


class Response:
    def __init__(self, body, ctype, status=200, headers=None):
        self.body, self.ctype, self.status, self.headers = body, ctype, status, headers or {}


# ---------------------------------------------------------------- helpers

class Cached:
    """A value refreshed in the background, so a slow tool never delays the cheap state poll."""

    def __init__(self, fn, ttl):
        self.fn, self.ttl = fn, ttl
        self.value, self.at, self.busy = None, None, False  # at None: never fetched
        self.lock = threading.Lock()

    def _run(self):
        try:
            v = self.fn()
        except Exception:
            v = None
        with self.lock:
            self.value, self.at, self.busy = v, time.monotonic(), False

    def get(self, first_wait=0.4):
        with self.lock:
            first = self.at is None
            stale = first or time.monotonic() - self.at > self.ttl
            start = stale and not self.busy
            if start:
                self.busy = True
        if start:
            t = threading.Thread(target=self._run, daemon=True)
            t.start()
            if first:
                t.join(first_wait)
        return self.value

    def reset(self):
        with self.lock:
            self.at = 0.0


class Job:
    def __init__(self, jid, kind):
        self.id, self.kind = jid, kind
        self.state, self.result, self.error = "running", None, ""
        self.started, self.finished = time.time(), 0.0
        self.done = threading.Event()

    def view(self):
        d = {"id": self.id, "kind": self.kind, "state": self.state}
        if self.state == "done":
            d["result"] = self.result
        if self.state == "error":
            d["error"] = self.error
        return d


class Jobs:
    MAX_RUNNING = 6

    def __init__(self):
        self.lock = threading.Lock()
        self.jobs = {}
        self.counter = 0

    def submit(self, kind, fn, exclusive=None):
        with self.lock:
            now = time.time()
            for k in [k for k, j in self.jobs.items() if j.done.is_set() and now - j.finished > 600]:
                del self.jobs[k]
            running = [j for j in self.jobs.values() if not j.done.is_set()]
            if exclusive and any(j.kind.split(":")[0] == exclusive for j in running):
                raise ApiError(409, "That is busy right now. Try again in a moment.")
            if len(running) >= self.MAX_RUNNING:
                raise ApiError(429, "Too many jobs are running")
            self.counter += 1
            job = Job("j%d" % self.counter, kind)
            self.jobs[job.id] = job
        threading.Thread(target=self._run, args=(job, fn), daemon=True).start()
        return job

    @staticmethod
    def _run(job, fn):
        try:
            job.result = fn()
            job.state = "done"
        except PidenError as e:
            job.error, job.state = e.message, "error"
        except ApiError as e:
            job.error, job.state = e.message, "error"
        except Exception:
            traceback.print_exc(file=sys.stderr)
            job.error, job.state = "Something went wrong inside the remote", "error"
        job.finished = time.time()
        job.done.set()

    def get(self, jid):
        with self.lock:
            return self.jobs.get(jid)

    def running(self, kind):
        with self.lock:
            return any(j.kind.split(":")[0] == kind and not j.done.is_set() for j in self.jobs.values())


class App:
    """Everything the endpoints share. One per server."""

    def __init__(self, fifo=None):
        self.fifo = fifo or remote.Fifo()
        self.hub = remote.PadHub(self.fifo)
        self.preview = remote.Preview(self.fifo)
        self.jobs = Jobs()
        from . import web_auth
        self.auth = web_auth.Auth()
        self.upload_lock = threading.Lock()
        self.last_preview_log = 0.0
        self._cfg = (0.0, None)
        self.wifi_scan = {"networks": [], "at": 0}
        self.bt_scan = {"devices": [], "at": 0}
        self.update_state = {"at": 0, "data": None}
        self.update_log = {"lines": [], "running": False, "ok": None, "lock": threading.Lock()}
        self.static = {}
        self.port = 0

        def lazy(modname, fn):
            def go():
                import importlib
                return getattr(importlib.import_module("piden." + modname), fn)()
            return go

        self.c_wifi = Cached(lazy("wifi", "status"), 10.0)
        self.c_temp = Cached(lazy("system", "sys_temp"), 5.0)
        self.c_url = Cached(lazy("system", "web_url"), 10.0)
        self.c_version = Cached(lazy("system", "sys_version"), 300.0)
        self.c_names = Cached(self._names, 30.0)

    @staticmethod
    def _names():
        from . import games
        return {g["id"]: g["name"] for g in games.list_games()}

    def cfg(self):
        from . import config
        t, v = self._cfg
        if v is None or time.monotonic() - t > 1.0:
            v = config.get_all()
            self._cfg = (time.monotonic(), v)
        return v

    def cfg_changed(self):
        self._cfg = (0.0, None)

    def pin(self):
        return self.cfg().get("web_pin", "")

    def reload_ui(self):
        self.fifo.write("reload\n")

    def wait_job(self, job, wait=JOB_WAIT):
        if job.done.wait(wait):
            if job.state == "error":
                raise ApiError(400, job.error)
            return 200, job.view()
        return 202, job.view()


# ---------------------------------------------------------------- body helpers

def _str(body, key, maxlen=200, required=True):
    v = body.get(key)
    if v is None or v == "":
        if required:
            raise ApiError(400, "Missing '%s'" % key)
        return ""
    if not isinstance(v, str):
        raise ApiError(400, "'%s' must be text" % key)
    if len(v) > maxlen:
        raise ApiError(400, "'%s' is too long" % key)
    return v


def _pad_no(v):
    try:
        n = int(v)
    except (TypeError, ValueError):
        raise ApiError(400, "The controller number must be 0 to 3")
    if not 0 <= n <= 3:
        raise ApiError(400, "The controller number must be 0 to 3")
    return n


# ---------------------------------------------------------------- auth

def ep_auth(app, req):
    pin = app.pin()
    return {"pin_required": bool(pin), "authed": (not pin) or app.auth.valid(req.token)}


def ep_login(app, req):
    body = req.json()
    pin = app.pin()
    if not pin:
        return {"ok": True}
    status, tok = app.auth.attempt(req.addr, _str(body, "pin", 64, False), pin)
    if status == "locked":
        raise ApiError(429, "Too many wrong PINs. Wait %d seconds." % tok, retry_after=tok)
    if status == "bad":
        raise ApiError(403, "That PIN is not right")
    req.set_cookie(tok)
    return {"ok": True}


def ep_logout(app, req):
    app.auth.revoke(req.token)
    req.set_cookie("", 0)
    return {"ok": True}


# ---------------------------------------------------------------- state

def ep_state(app, req):
    st = remote.read_state()
    cfg = app.cfg()
    names = app.c_names.get() or {}
    game = None
    if st["game"]:
        game = {"id": st["game"], "name": names.get(st["game"], st["game"])}
    ver = app.c_version.get() or {}
    return {
        "screen": st["screen"],
        "game": game,
        "pid": st["pid"],
        "url": app.c_url.get() or "",
        "version": ver.get("text", ""),
        "wifi": app.c_wifi.get(),
        "temp": app.c_temp.get(),
        "player_name": cfg["player_name"],
        "preview_enabled": cfg["remote_preview"] == "1",
        "input_ok": app.fifo.last_ok,
        "time": int(time.time()),
    }


def ep_sysinfo(app, req):
    from . import system
    out = {"info": [{"key": k, "value": v} for k, v in system.sys_info()]}
    try:
        out["temp"] = system.sys_temp()
    except PidenError:
        out["temp"] = None
    out["version"] = system.sys_version()["text"]
    return out


# ---------------------------------------------------------------- games

def _game_or_404(gid):
    from . import games
    if not games.game_exists(gid):
        raise ApiError(404, "Unknown game")
    return games


def _cover(gid):
    return os.path.isfile(os.path.join(paths.games_dir(), gid, "cover.png"))


def ep_games(app, req):
    from . import games
    out = games.list_games()
    for g in out:
        g["cover"] = _cover(g["id"])
    return {"games": out}


def ep_game(app, req, gid):
    games = _game_or_404(gid)
    info = games.game_info(gid)
    info["rom"] = os.path.basename(info["rom"]) if info["rom"] else ""
    info["cover"] = _cover(gid)
    return {"game": info, "res": games.res_list(gid), "mods": games.list_mods(gid)}


def ep_game_set(app, req, gid):
    games = _game_or_404(gid)
    body = req.json()
    changed = False
    if "res" in body:
        games.set_res(gid, _str(body, "res", 20))
        changed = True
    if "filter" in body:
        games.set_filter(gid, _str(body, "filter", 10))
        changed = True
    mods = {}
    if isinstance(body.get("mods"), dict):
        mods.update(body["mods"])
    if "mod" in body:
        mods[_str(body, "mod", 40)] = body.get("on")
    for mid, on in mods.items():
        if not isinstance(on, bool):
            raise ApiError(400, "A mod is switched with true or false")
        games.set_mod(gid, mid, on)
        changed = True
    if not changed:
        raise ApiError(400, "Nothing to change (send res, filter or mod)")
    app.reload_ui()
    return ep_game(app, req, gid)


def ep_launch(app, req):
    body = req.json()
    gid = _str(body, "id", 40)
    games = _game_or_404(gid)
    st = remote.read_state()
    if st["screen"] == "game":
        raise ApiError(409, "A game is already running. Go back to the menu first.")
    if st["screen"] != "menu":
        raise ApiError(503, "The menu is not running on the device")
    info = games.game_info(gid)
    if info["status"] != "ready":
        raise ApiError(409, "%s is not ready: %s" % (info["name"], info["detail"]))
    if not app.fifo.write("launch %s\n" % gid):
        raise ApiError(503, "The menu is not listening")
    return {"ok": True, "game": gid}


def ep_exit(app, req):
    wrote, sig = remote.leave(app.fifo)
    if not wrote and not sig:
        raise ApiError(503, "Nothing on the device is listening")
    return {"ok": True, "fifo": wrote, "signal": sig}


# ---------------------------------------------------------------- pad

def _num(v):
    if isinstance(v, bool):
        return float(v)
    try:
        return float(v)
    except (TypeError, ValueError):
        raise ApiError(400, "Axis values must be numbers")


def _pad_obj(o):
    if not isinstance(o, dict):
        raise ApiError(400, "A pad state must be an object")
    n = _pad_no(o.get("pad", 0))
    try:
        held = int(o.get("held", 0))
    except (TypeError, ValueError):
        raise ApiError(400, "held must be a whole number")
    line = remote.format_pad(n, _num(o.get("lx", 0)), _num(o.get("ly", 0)), _num(o.get("rx", 0)),
                             _num(o.get("ry", 0)), _num(o.get("lt", 0)), _num(o.get("rt", 0)), held)
    return remote.parse_line(line)


def _client_key(req, body):
    cid = body.get("client", "")
    if not isinstance(cid, str) or not re.fullmatch(r"[A-Za-z0-9_-]{0,32}", cid):
        raise ApiError(400, "Bad client id")
    return "%s/%s" % (req.addr, cid)


def ep_pad(app, req):
    body = req.json()
    key = _client_key(req, body)
    items = []
    if "pad" in body:
        items.append(_pad_obj(body))
    pads = body.get("pads", [])
    lines = body.get("lines", [])
    if not isinstance(pads, list) or not isinstance(lines, list) or len(pads) > 64 or len(lines) > 64:
        raise ApiError(400, "pads and lines must be lists of at most 64 entries")
    for o in pads:
        items.append(_pad_obj(o))
    for s in lines:
        item = remote.parse_line(s) if isinstance(s, str) and len(s) < 200 else None
        if item is None:
            raise ApiError(400, "Not a controller line")
        items.append(item)
    app.hub.submit(key, items)
    return {"ok": True, "delivered": app.fifo.last_ok}


def ep_pad_release(app, req):
    body = req.json()
    key = _client_key(req, body)
    pad = body.get("pad", "all")
    app.hub.release(key, None if pad == "all" else _pad_no(pad))
    return {"ok": True}


# ---------------------------------------------------------------- frame

def ep_frame(app, req):
    if app.cfg()["remote_preview"] != "1":
        raise ApiError(403, "The preview is switched off in the settings")
    try:
        w = int(req.query.get("w", "320"))
    except ValueError:
        w = 320
    w = min(remote.PREVIEW_WIDTHS, key=lambda x: abs(x - w))
    data = app.preview.get(w)
    if data is None:
        raise ApiError(404, "No picture yet")
    return Response(data, "image/bmp")


# ---------------------------------------------------------------- roms and upload

def ep_roms(app, req):
    from . import roms
    names = app.c_names.get() or {}
    out = []
    for r in roms.identify_all():
        out.append({"file": r["file"], "sha1": r["sha1"], "game": r["game"] if r["game"] not in (None, "-") else "",
                    "game_name": names.get(r["game"] or "", ""), "label": r["label"]})
    return {"roms": out}


def clean_upload_name(name):
    """-> a safe file name with an allowed extension, or raises ApiError."""
    if not isinstance(name, str) or not name or len(name) > 200:
        raise ApiError(400, "Give the file name (name=...)")
    base = name.replace("\\", "/").rsplit("/", 1)[-1]
    low = base.lower()
    ext = next((e for e in UPLOAD_EXTS if low.endswith(e)), None)
    if ext is None:
        raise ApiError(400, "Only .z64 .n64 .v64 .rom .zip .tar.gz and .tgz files can be uploaded")
    stem = base[:len(base) - len(ext)]
    stem = re.sub(r"[^A-Za-z0-9._-]+", "_", stem).strip("._") or "upload"
    return stem[:80] + ext, ext


def _copy_limited(src, dst, limit):
    total = 0
    while True:
        chunk = src.read(65536)
        if not chunk:
            return total
        total += len(chunk)
        if total > limit:
            raise PidenError("The file inside the zip is too big to be a ROM")
        dst.write(chunk)


def unpack_zip(path, tmpdir):
    import zipfile
    try:
        with zipfile.ZipFile(path) as zf:
            cands = []
            for i in zf.infolist():
                parts = i.filename.replace("\\", "/").split("/")
                base = parts[-1]
                if i.is_dir() or "__MACOSX" in parts or base.startswith("."):
                    continue
                if base.lower().endswith(ROM_EXTS):
                    cands.append(i)
            if len(cands) != 1:
                raise PidenError("The zip must contain exactly one ROM file (it has %d)" % len(cands))
            info = cands[0]
            if info.file_size > MAX_ZIPPED_ROM:
                raise PidenError("The file inside the zip is too big to be a ROM")
            name, _ext = clean_upload_name(info.filename)
            out = os.path.join(tmpdir, "unzipped-" + name)
            with zf.open(info) as src, open(out, "wb") as dst:
                _copy_limited(src, dst, MAX_ZIPPED_ROM)
            return out
    except zipfile.BadZipFile:
        raise PidenError("That is not a readable zip file")
    except (RuntimeError, NotImplementedError):
        raise PidenError("That zip is encrypted or uses a format that cannot be opened here")
    except ApiError as e:
        raise PidenError(e.message)


def describe_install(res):
    from . import games
    if res.get("kind") == "package":
        name = res["game"]
        try:
            name = games.game_info(res["game"])["name"]
        except PidenError:
            pass
        res["game_name"] = name
        res["message"] = "Installed the package for %s (version %s)." % (name, res.get("version") or "unknown")
        return res
    gid = res.get("game") or ""
    if gid == "-":
        gid = ""
        res["game"] = ""
    name = ""
    if gid:
        try:
            name = games.game_info(gid)["name"]
        except PidenError:
            name = gid
    res["game_name"] = name
    if gid:
        res["message"] = "Recognised as %s (%s). Saved as %s." % (name, res.get("label") or "ROM", res.get("file"))
    else:
        res["message"] = ("This ROM is not one PiDen knows, but it is a valid N64 ROM. Saved as %s."
                          % res.get("file"))
    if res.get("converted"):
        res["message"] += " Its byte order was converted."
    return res


def ep_upload(app, req):
    from . import roms
    name, ext = clean_upload_name(req.query.get("name"))
    length = req.content_length
    if length is None:
        raise ApiError(411, "Content-Length is required for an upload", close=True)
    if length <= 0:
        raise ApiError(400, "The file is empty", close=True)
    if length > MAX_UPLOAD:
        raise ApiError(413, "The file is bigger than 600 MB", close=True)
    data = paths.data_dir()
    try:
        os.makedirs(data, exist_ok=True)
        free = shutil.disk_usage(data).free
    except OSError as e:
        raise ApiError(500, "Cannot use the data folder: %s" % (e.strerror or e), close=True)
    if free < length + 64 * 1024 * 1024:
        raise ApiError(507, "There is not enough free space on the device for this file", close=True)
    if not app.upload_lock.acquire(blocking=False):
        raise ApiError(409, "Another upload is still being processed", close=True)
    tmpdir = None
    try:
        tmpdir = tempfile.mkdtemp(prefix=".upload-", dir=data)
        path = os.path.join(tmpdir, name)
        left = length
        with open(path, "wb") as f:
            while left:
                chunk = req.rfile.read(min(65536, left))
                if not chunk:
                    raise ApiError(400, "The upload was cut off", close=True)
                f.write(chunk)
                left -= len(chunk)
        req.body_done()

        td = tmpdir

        def work():
            try:
                src = path
                if ext == ".zip":
                    src = unpack_zip(path, td)
                res = describe_install(roms.install(src))
                app.reload_ui()
                return res
            finally:
                shutil.rmtree(td, ignore_errors=True)
                app.upload_lock.release()

        job = app.jobs.submit("install", work)
        tmpdir = None
    except BaseException:
        if tmpdir:
            shutil.rmtree(tmpdir, ignore_errors=True)
            app.upload_lock.release()
        raise
    return app.wait_job(job, UPLOAD_WAIT)


def ep_job(app, req, jid):
    job = app.jobs.get(jid)
    if not job:
        raise ApiError(404, "Unknown job")
    return job.view()


# ---------------------------------------------------------------- wifi

def ep_wifi(app, req):
    from . import wifi
    st = wifi.status()
    return {"status": st, "networks": app.wifi_scan["networks"], "scanned_at": app.wifi_scan["at"],
            "scanning": app.jobs.running("wifi-scan")}


def ep_wifi_scan(app, req):
    from . import wifi

    def work():
        nets = wifi.scan("yes")
        app.wifi_scan = {"networks": nets, "at": int(time.time())}
        return {"networks": nets}
    return app.wait_job(app.jobs.submit("wifi-scan", work, exclusive="wifi-scan"), 15.0)


def ep_wifi_connect(app, req):
    from . import wifi
    body = req.json()
    ssid = _str(body, "ssid", 64)
    psk = _str(body, "psk", 128, False) or None

    def work():
        st = wifi.connect(ssid, psk)
        return {"status": st}
    return app.wait_job(app.jobs.submit("wifi-connect", work, exclusive="wifi-connect"))


def ep_wifi_forget(app, req):
    from . import wifi
    wifi.forget(_str(req.json(), "ssid", 64))
    return {"ok": True}


# ---------------------------------------------------------------- bluetooth

def ep_bt(app, req):
    from . import bt
    return {"status": bt.status(), "devices": bt.devices(), "found": app.bt_scan["devices"],
            "scanned_at": app.bt_scan["at"], "scanning": app.jobs.running("bt-scan")}


def _mac(body):
    mac = _str(body, "mac", 17)
    if not re.fullmatch(r"([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", mac):
        raise ApiError(400, "That is not a Bluetooth address")
    return mac


def ep_bt_scan(app, req):
    from . import bt
    body = req.json()
    try:
        secs = int(body.get("seconds", 8))
    except (TypeError, ValueError):
        raise ApiError(400, "seconds must be a number")
    secs = max(2, min(30, secs))

    def work():
        devs = bt.scan(secs)
        app.bt_scan = {"devices": devs, "at": int(time.time())}
        return {"devices": devs}
    return app.wait_job(app.jobs.submit("bt-scan", work, exclusive="bt-scan"), 1.0)


def _bt_op(name):
    def ep(app, req):
        from . import bt
        mac = _mac(req.json())

        def work():
            getattr(bt, name)(mac)
            return {"ok": True}
        return app.wait_job(app.jobs.submit("bt-" + name, work, exclusive="bt-" + name))
    return ep


def ep_bt_power(app, req):
    from . import bt
    on = req.json().get("on")
    if not isinstance(on, bool):
        raise ApiError(400, "'on' must be true or false")
    return {"status": bt.power(on)}


# ---------------------------------------------------------------- update

def ep_update(app, req):
    from . import update
    log = app.update_log
    if log["running"]:
        return {"applying": True, "data": app.update_state["data"]}
    now = time.time()
    if req.query.get("fresh") or app.update_state["data"] is None or now - app.update_state["at"] > 60:
        app.update_state = {"at": now, "data": update.check()}
    return {"applying": False, "data": app.update_state["data"]}


def ep_update_apply(app, req):
    from . import update
    if remote.read_state()["screen"] == "game":
        raise ApiError(409, "A game is running. Go back to the menu before updating.")
    log = app.update_log
    with log["lock"]:
        if log["running"]:
            raise ApiError(409, "An update is already running")
        log["running"], log["ok"] = True, None
        log["lines"] = []

    def work():
        try:
            for line in update.apply():
                with log["lock"]:
                    log["lines"].append(str(line)[:300])
                    del log["lines"][:-500]
            last = log["lines"][-1] if log["lines"] else ""
            log["ok"] = last == "ok"
        except Exception as e:
            with log["lock"]:
                log["lines"].append("failed: %s" % (getattr(e, "message", None) or "unexpected error"))
            log["ok"] = False
        finally:
            log["running"] = False
            app.update_state = {"at": 0, "data": None}
    threading.Thread(target=work, daemon=True).start()
    return 202, {"ok": True}


def ep_update_log(app, req):
    log = app.update_log
    try:
        since = max(0, int(req.query.get("since", "0")))
    except ValueError:
        since = 0
    with log["lock"]:
        lines = list(log["lines"])
        return {"lines": lines[since:], "next": len(lines), "running": log["running"], "ok": log["ok"]}


# ---------------------------------------------------------------- config, oc, bindings, sys

def _config_view(app):
    cfg = dict(app.cfg())
    out = {k: cfg[k] for k in PUBLIC_CONFIG}
    out["pin_set"] = bool(cfg.get("web_pin"))
    return out


def ep_config(app, req):
    return _config_view(app)


def ep_config_set(app, req):
    from . import config
    body = req.json()
    unknown = [k for k in body if k not in EDITABLE_CONFIG]
    if unknown:
        raise ApiError(400, "Cannot change '%s' here" % unknown[0][:30])
    if not body:
        raise ApiError(400, "Nothing to change")
    clean = {}
    for k, v in body.items():
        if k == "home_combo" and isinstance(v, list):
            v = ",".join(str(x) for x in v)
        if isinstance(v, bool):
            v = "1" if v else "0"
        elif isinstance(v, (int, float)):
            v = str(v)
        elif not isinstance(v, str):
            raise ApiError(400, "'%s' has a wrong value" % k)
        clean[k] = config.validate(k, v)
    for k, v in clean.items():
        config.set(k, v)
    app.cfg_changed()
    if "web_pin" in clean:
        app.auth.revoke_all()
        if clean["web_pin"]:
            req.set_cookie(app.auth.new_session())
        else:
            req.set_cookie("", 0)
    app.reload_ui()
    return _config_view(app)


def ep_oc(app, req):
    from . import system
    return {"presets": system.oc_list(), "current": system.oc_current()}


def ep_oc_set(app, req):
    from . import system
    return system.oc_set(_str(req.json(), "preset", 20))


def ep_bindings(app, req):
    from . import bindings
    scope = req.query.get("scope", "") or "default"
    return {"scope": scope, "bindings": [{"action": a, "sources": s} for a, s in bindings.effective(scope)]}


def ep_bindings_set(app, req):
    from . import bindings
    body = req.json()
    scope = _str(body, "scope", 40, False) or "default"
    if body.get("reset") is True:
        bindings.reset(scope)
    else:
        bindings.set_binding(scope, _str(body, "action", 40), _str(body, "sources", 300, False))
    return ep_bindings(app, type("R", (), {"query": {"scope": scope}})())


def ep_sys(app, req):
    from . import system
    action = _str(req.json(), "action", 20)
    if action not in ("reboot", "poweroff", "restart-ui"):
        raise ApiError(400, "Unknown action (reboot, poweroff, restart-ui)")
    system.sys_power(action)
    return {"ok": True, "action": action}


# ---------------------------------------------------------------- routes

# (method, pattern, function, public)
ROUTES = [
    ("GET", r"/api/auth", ep_auth, True),
    ("POST", r"/api/login", ep_login, True),
    ("POST", r"/api/logout", ep_logout, True),
    ("GET", r"/api/state", ep_state, False),
    ("GET", r"/api/sysinfo", ep_sysinfo, False),
    ("GET", r"/api/games", ep_games, False),
    ("GET", r"/api/games/([a-z0-9][a-z0-9_-]{0,31})", ep_game, False),
    ("POST", r"/api/games/([a-z0-9][a-z0-9_-]{0,31})", ep_game_set, False),
    ("POST", r"/api/launch", ep_launch, False),
    ("POST", r"/api/exit", ep_exit, False),
    ("POST", r"/api/pad", ep_pad, False),
    ("POST", r"/api/pad/release", ep_pad_release, False),
    ("GET", r"/api/frame\.bmp", ep_frame, False),
    ("POST", r"/api/upload", ep_upload, False),
    ("GET", r"/api/roms", ep_roms, False),
    ("GET", r"/api/jobs/(j[0-9]{1,9})", ep_job, False),
    ("GET", r"/api/wifi", ep_wifi, False),
    ("POST", r"/api/wifi/scan", ep_wifi_scan, False),
    ("POST", r"/api/wifi/connect", ep_wifi_connect, False),
    ("POST", r"/api/wifi/forget", ep_wifi_forget, False),
    ("GET", r"/api/bt", ep_bt, False),
    ("POST", r"/api/bt/scan", ep_bt_scan, False),
    ("POST", r"/api/bt/pair", _bt_op("pair"), False),
    ("POST", r"/api/bt/connect", _bt_op("connect"), False),
    ("POST", r"/api/bt/remove", _bt_op("remove"), False),
    ("POST", r"/api/bt/power", ep_bt_power, False),
    ("GET", r"/api/update", ep_update, False),
    ("POST", r"/api/update/apply", ep_update_apply, False),
    ("GET", r"/api/update/log", ep_update_log, False),
    ("GET", r"/api/config", ep_config, False),
    ("POST", r"/api/config", ep_config_set, False),
    ("GET", r"/api/oc", ep_oc, False),
    ("POST", r"/api/oc", ep_oc_set, False),
    ("GET", r"/api/bindings", ep_bindings, False),
    ("POST", r"/api/bindings", ep_bindings_set, False),
    ("POST", r"/api/sys", ep_sys, False),
]
ROUTES = [(m, re.compile(p), f, pub) for m, p, f, pub in ROUTES]


def find_route(method, path):
    """-> (route, groups) | ('405', allowed) | None"""
    allowed = []
    for m, rx, fn, pub in ROUTES:
        mt = rx.fullmatch(path)
        if mt:
            if m == method:
                return (fn, pub), mt.groups()
            allowed.append(m)
    if allowed:
        return "405", allowed
    return None
