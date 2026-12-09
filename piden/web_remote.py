"""Web remote: the channel to whoever owns the screen (the fifo PIDEN_RUN/in), state files, the way back to
the menu, preview pictures and the virtual-controller hub (throttling, release on silence or disconnect)."""

import errno
import math
import os
import re
import signal
import stat
import threading
import time

from . import paths

ID_RE = re.compile(r"[a-z0-9][a-z0-9_-]{0,31}")
UI_NAME = "piden-ui"          # tests change this
PAD_MASK = 0x7FFF
PREVIEW_WIDTHS = (320, 480, 640)


def _read(path, limit=512):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read(limit)
    except OSError:
        return ""


# ---------------------------------------------------------------- fifo

class Fifo:
    """Serialised, non-blocking writes to PIDEN_RUN/in. Opened per write: a new reader is a new open."""

    def __init__(self):
        self.lock = threading.Lock()
        self.last_ok = None

    def path(self):
        return os.path.join(paths.run_dir(), "in")

    def write(self, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        with self.lock:
            try:
                fd = os.open(self.path(), os.O_WRONLY | os.O_NONBLOCK | os.O_CLOEXEC)
            except OSError:
                self.last_ok = False          # ENXIO: nobody reads; ENOENT: no fifo
                return False
            try:
                if not stat.S_ISFIFO(os.fstat(fd).st_mode):
                    self.last_ok = False
                    return False
                try:
                    os.write(fd, data)
                except OSError as e:
                    if e.errno == errno.EAGAIN:
                        return False          # pipe full: the reader is busy, drop
                    self.last_ok = False
                    return False
                self.last_ok = True
                return True
            finally:
                os.close(fd)


# ---------------------------------------------------------------- state

def pid_alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except OSError:
        return True
    return True


def read_ui_pid():
    v = _read(os.path.join(paths.run_dir(), "ui.pid")).strip()
    if re.fullmatch(r"[0-9]{1,9}", v) and int(v) > 1:
        return int(v)
    return 0


def read_state():
    """-> {screen: menu|game|off, game: id|'', pid: int}. 'off' = nobody owns the screen."""
    run = paths.run_dir()
    parts = _read(os.path.join(run, "state")).split()
    info = _read(os.path.join(run, "info")).strip()
    screen, game, pid = "off", "", 0
    if parts and parts[0] == "menu":
        screen = "menu"
    elif len(parts) >= 2 and parts[0] == "game" and ID_RE.fullmatch(parts[1]):
        screen, game = "game", parts[1]
        if len(parts) > 2 and parts[2].isdigit():
            pid = int(parts[2])
    elif info == "menu":
        screen = "menu"
    elif ID_RE.fullmatch(info):
        screen, game = "game", info
    ui = read_ui_pid()
    if ui and not pid_alive(ui):
        screen, game, pid = "off", "", 0
    return {"screen": screen, "game": game, "pid": pid}


def pid_is_ui(pid):
    """True when /proc/PID is the menu program (exe or argv[0] has the name UI_NAME)."""
    try:
        exe = os.readlink("/proc/%d/exe" % pid)
        if os.path.basename(exe.replace(" (deleted)", "")) == UI_NAME:
            return True
    except OSError:
        pass
    try:
        with open("/proc/%d/cmdline" % pid, "rb") as f:
            argv = f.read(4096).split(b"\0")
        return bool(argv) and os.path.basename(argv[0].decode("utf-8", "replace")) == UI_NAME
    except OSError:
        return False


def leave(fifo):
    """The way back to the menu: 'q' on the fifo and SIGUSR1 to the verified menu process.
    -> (wrote, signalled)."""
    wrote = fifo.write("q\n")
    signalled = False
    pid = read_ui_pid()
    if pid > 1 and pid != os.getpid() and pid_is_ui(pid):
        try:
            os.kill(pid, signal.SIGUSR1)
            signalled = True
        except OSError:
            pass
    return wrote, signalled


# ---------------------------------------------------------------- preview

def _fake_bmp(w):
    h = w * 9 // 16
    row = bytearray()
    for x in range(w):
        row += bytes((40 + x * 120 // w, 60 + 100 * x // w, 140 - x * 80 // w))
    row += b"\0" * (-len(row) % 4)
    body = b"".join(bytes(row) for _ in range(h))
    head = b"BM" + (54 + len(body)).to_bytes(4, "little") + b"\0\0\0\0" + (54).to_bytes(4, "little")
    dib = (40).to_bytes(4, "little") + w.to_bytes(4, "little") + h.to_bytes(4, "little") + \
        (1).to_bytes(2, "little") + (24).to_bytes(2, "little") + b"\0" * 24
    return head + dib + body


class Preview:
    MAX_AGE = 1.5

    def __init__(self, fifo):
        self.fifo = fifo
        self.gate = threading.Semaphore(2)
        self.lock = threading.Lock()
        self.last_ask = 0.0

    def frame_path(self):
        return os.path.join(paths.run_dir(), "frame.bmp")

    def get(self, width):
        """Ask for the next picture and return the latest one (bytes) or None."""
        if width not in PREVIEW_WIDTHS:
            width = 320
        if not self.gate.acquire(timeout=1.0):
            return None
        try:
            with self.lock:
                now = time.monotonic()
                ask = now - self.last_ask >= 0.08
                if ask:
                    self.last_ask = now
            if ask:
                self.fifo.write("s %d\n" % width)
            path = self.frame_path()
            try:
                before = os.stat(path).st_mtime_ns
            except OSError:
                before = None
            if before is None or time.time() - before / 1e9 > self.MAX_AGE:
                deadline = time.monotonic() + 0.35
                while time.monotonic() < deadline:
                    time.sleep(0.025)
                    try:
                        if os.stat(path).st_mtime_ns != before:
                            break
                    except OSError:
                        pass
            try:
                with open(path, "rb") as f:
                    data = f.read(4 * 1024 * 1024)
                if data[:2] == b"BM":
                    return data
            except OSError:
                pass
            if paths.fake():
                return _fake_bmp(width)
            return None
        finally:
            self.gate.release()


# ---------------------------------------------------------------- virtual controllers

_NUM = r"-?[0-9]+(?:\.[0-9]+)?"
_P_RE = re.compile(r"p ([0-3]) (%s) (%s) (%s) (%s) (%s) (%s) ([0-9]{1,9})" % ((_NUM,) * 6))
_REL_RE = re.compile(r"P ([0-3])")


def _f(v, lo, hi):
    v = float(v)
    if not math.isfinite(v):
        v = 0.0
    return lo if v < lo else hi if v > hi else v


def format_pad(n, lx=0, ly=0, rx=0, ry=0, lt=0, rt=0, held=0):
    return "p %d %.3f %.3f %.3f %.3f %.3f %.3f %d" % (
        n, _f(lx, -1, 1), _f(ly, -1, 1), _f(rx, -1, 1), _f(ry, -1, 1), _f(lt, 0, 1), _f(rt, 0, 1),
        int(held) & PAD_MASK)


def parse_line(line):
    """One text line -> ('p', n, normalised line) | ('P', n, 'P n') | ('h', 0, '') | None when invalid."""
    line = line.strip()
    if line == "h":
        return ("h", 0, "")
    m = _REL_RE.fullmatch(line)
    if m:
        return ("P", int(m.group(1)), "P %s" % m.group(1))
    m = _P_RE.fullmatch(line)
    if m:
        g = m.groups()
        n = int(g[0])
        return ("p", n, format_pad(n, *[float(x) for x in g[1:7]], int(g[7])))
    return None


def neutral(line):
    parts = line.split()
    return all(float(x) == 0 for x in parts[2:8]) and int(parts[8]) == 0


class _Client:
    def __init__(self, now, burst):
        self.pads = set()
        self.pending = {}
        self.tokens = float(burst)
        self.refill = now
        self.seen = now


class PadHub:
    """Everything the browsers say about virtual controllers goes through here.

    - at most `rate` lines per second per client; the newest state of a pad is never dropped, it waits
      (coalesced) until a token is free, so a button can never stay stuck because of throttling;
    - a client that goes silent for `silence` seconds, or disconnects, has `P N` sent for each of its pads;
    - one scheduler thread, asleep whenever there is nothing to do.
    """

    def __init__(self, fifo, rate=60.0, burst=6, silence=2.0, clock=time.monotonic):
        self.fifo = fifo
        self.rate = rate
        self.burst = burst
        self.silence = silence
        self.clock = clock
        self.cond = threading.Condition()
        self.clients = {}
        self.owner = {}
        self.closed = False
        self.thread = None

    # -- public
    def submit(self, key, parsed):
        """PARSED: list from parse_line (None entries skipped)."""
        out = []
        with self.cond:
            if self.closed:
                return
            now = self.clock()
            c = self._client(key, now)
            c.seen = now
            self._refill(c, now)
            for item in parsed:
                if item is None:
                    continue
                kind, n, line = item
                if kind == "h":
                    continue
                if kind == "P":
                    out.extend(self._release(key, c, n))
                    continue
                c.pads.add(n)
                self.owner[n] = key
                if c.tokens >= 1.0 and not c.pending:
                    c.tokens -= 1.0
                    out.append(line)
                else:
                    c.pending[n] = line
            self._drop_if_idle(key, c)
            self._ensure_thread()
            self.cond.notify()
        self._send(out)

    def release(self, key, pad=None):
        with self.cond:
            c = self.clients.get(key)
            if not c:
                return
            out = []
            for n in ([pad] if pad is not None else sorted(c.pads)):
                out.extend(self._release(key, c, n))
            self._drop_if_idle(key, c)
        self._send(out)

    def disconnect(self, key):
        self.release(key)
        with self.cond:
            self.clients.pop(key, None)

    def close(self):
        with self.cond:
            keys = list(self.clients)
        for k in keys:
            self.disconnect(k)
        with self.cond:
            self.closed = True
            self.cond.notify_all()

    def active_pads(self):
        with self.cond:
            return {n: k for n, k in self.owner.items()}

    # -- internals (cond held)
    def _client(self, key, now):
        c = self.clients.get(key)
        if c is None:
            if len(self.clients) >= 64:
                oldest = min(self.clients, key=lambda k: self.clients[k].seen)
                self.clients.pop(oldest)
            c = self.clients[key] = _Client(now, self.burst)
        return c

    def _refill(self, c, now):
        c.tokens = min(float(self.burst), c.tokens + (now - c.refill) * self.rate)
        c.refill = now

    def _release(self, key, c, n):
        c.pending.pop(n, None)
        if n not in c.pads:
            return []
        c.pads.discard(n)
        if self.owner.get(n) == key:
            del self.owner[n]
            return ["P %d" % n]
        return []

    def _drop_if_idle(self, key, c):
        if not c.pads and not c.pending:
            self.clients.pop(key, None)

    def _send(self, lines):
        if lines:
            self.fifo.write("".join(l + "\n" for l in lines))

    def _ensure_thread(self):
        if self.thread is None or not self.thread.is_alive():
            self.thread = threading.Thread(target=self._run, name="pad-hub", daemon=True)
            self.thread.start()

    def _next_deadline(self, now):
        best = None
        for c in self.clients.values():
            if c.pending:
                need = max(0.0, (1.0 - c.tokens) / self.rate)
                t = now + need
                best = t if best is None else min(best, t)
            if c.pads:
                t = c.seen + self.silence
                best = t if best is None else min(best, t)
        return best

    def _run(self):
        while True:
            out = []
            with self.cond:
                if self.closed:
                    return
                now = self.clock()
                for key in list(self.clients):
                    c = self.clients[key]
                    if c.pads and now - c.seen >= self.silence:
                        for n in sorted(c.pads):
                            out.extend(self._release(key, c, n))
                    if c.pending:
                        self._refill(c, now)
                        for n in list(c.pending):
                            if c.tokens >= 1.0:
                                c.tokens -= 1.0
                                out.append(c.pending.pop(n))
                    self._drop_if_idle(key, c)
                dl = self._next_deadline(self.clock())
                if not out:
                    if dl is None:
                        self.cond.wait(30.0)
                        if not self.clients:
                            self.thread = None
                            return
                    else:
                        self.cond.wait(max(0.005, dl - self.clock()))
            self._send(out)
