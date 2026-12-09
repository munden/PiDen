"""Web remote: request checks (Host header, Origin), PIN sessions and the PIN rate limit.

Pure functions and one small class; no sockets in here so tests can drive them directly.
"""

import hmac
import ipaddress
import re
import secrets
import threading
import time
from urllib.parse import urlsplit

COOKIE = "piden_session"
SESSION_SECONDS = 7 * 24 * 3600
FAIL_LIMIT = 5
FAIL_WINDOW = 60.0
LOCKOUT = 60.0

_LABEL = re.compile(r"[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?")
_PORT = re.compile(r"[0-9]{1,5}")


def parse_hostport(value):
    """'host', 'host:80', '[::1]:80' -> (host, port or None), or None when malformed."""
    if not isinstance(value, str) or not value or len(value) > 261 or not value.isascii():
        return None
    if any(c <= " " or c == "\x7f" for c in value):
        return None
    port = None
    if value.startswith("["):
        end = value.find("]")
        if end < 0:
            return None
        host, rest = value[1:end], value[end + 1:]
        if rest:
            if not rest.startswith(":"):
                return None
            port = rest[1:]
        if "%" in host:
            return None
        host = "[" + host + "]"
    else:
        if value.count(":") > 1:
            return None
        host, sep, p = value.partition(":")
        if sep:
            port = p
    if port is not None:
        if not _PORT.fullmatch(port) or not 0 < int(port) < 65536:
            return None
    return host, port


def host_ok(value):
    """True for an IPv4/IPv6 literal, localhost, a single-label name, or *.local / *.lan / *.home.arpa.

    Anything else (a public DNS name) is refused: it is how DNS rebinding reaches a LAN service.
    """
    hp = parse_hostport(value)
    if hp is None:
        return False
    host = hp[0].lower()
    if host.startswith("["):
        try:
            ipaddress.IPv6Address(host[1:-1])
        except ValueError:
            return False
        return True
    try:
        ipaddress.IPv4Address(host)
        return True
    except ValueError:
        pass
    if host == "localhost":
        return True
    if len(host) > 253 or host.endswith(".") or host.startswith("."):
        return False
    labels = host.split(".")
    if not all(_LABEL.fullmatch(l) for l in labels):
        return False
    if len(labels) == 1:
        return not labels[0].isdigit()
    return host.endswith((".local", ".lan", ".home.arpa")) and not labels[0].isdigit()


def _netloc(url):
    try:
        sp = urlsplit(url)
    except ValueError:
        return None
    if sp.scheme not in ("http", "https") or not sp.netloc or "@" in sp.netloc:
        return None
    return sp.netloc.lower()


def origin_ok(host_header, origin, referer):
    """Same-origin test for Origin (or, when there is none, Referer). Absent headers pass: they only come
    from non-browser clients, which are not subject to CSRF."""
    host = (host_header or "").lower()
    for value in (origin, referer):
        if value is None:
            continue
        if value == "":
            return False
        loc = _netloc(value)
        return loc is not None and loc == host
    return True


def parse_cookie(header, name=COOKIE):
    if not header:
        return ""
    for part in header.split(";"):
        k, sep, v = part.strip().partition("=")
        if sep and k == name:
            return v.strip()
    return ""


class Auth:
    """Session tokens kept in memory and a per-address failure limiter."""

    def __init__(self, clock=time.monotonic):
        self.clock = clock
        self.lock = threading.Lock()
        self.sessions = {}      # token -> expiry
        self.fails = {}         # addr -> [timestamps]
        self.locked = {}        # addr -> until

    # -- sessions
    def new_session(self):
        tok = secrets.token_urlsafe(24)
        now = self.clock()
        with self.lock:
            if len(self.sessions) > 64:
                for k in [k for k, e in self.sessions.items() if e < now]:
                    del self.sessions[k]
                while len(self.sessions) > 64:
                    self.sessions.pop(next(iter(self.sessions)))
            self.sessions[tok] = now + SESSION_SECONDS
        return tok

    def valid(self, token):
        if not token:
            return False
        with self.lock:
            exp = self.sessions.get(token)
            if exp is None:
                return False
            if exp < self.clock():
                del self.sessions[token]
                return False
            return True

    def revoke(self, token):
        with self.lock:
            self.sessions.pop(token, None)

    def revoke_all(self):
        with self.lock:
            self.sessions.clear()

    # -- PIN attempts
    def retry_after(self, addr):
        """Seconds left of a lockout for ADDR, or 0."""
        now = self.clock()
        with self.lock:
            until = self.locked.get(addr)
            if until is None:
                return 0
            if until <= now:
                del self.locked[addr]
                return 0
            return int(until - now) + 1

    def attempt(self, addr, given, real):
        """-> ('ok', token) | ('bad', None) | ('locked', seconds)."""
        wait = self.retry_after(addr)
        if wait:
            return "locked", wait
        ok = hmac.compare_digest(str(given).encode("utf-8", "replace"), str(real).encode("utf-8", "replace"))
        now = self.clock()
        if ok and real:
            with self.lock:
                self.fails.pop(addr, None)
            return "ok", self.new_session()
        with self.lock:
            if len(self.fails) > 256:
                self.fails.clear()
            lst = [t for t in self.fails.get(addr, []) if now - t < FAIL_WINDOW]
            lst.append(now)
            self.fails[addr] = lst
            if len(lst) >= FAIL_LIMIT:
                del self.fails[addr]
                if len(self.locked) > 256:
                    self.locked.clear()
                self.locked[addr] = now + LOCKOUT
                return "locked", int(LOCKOUT)
        return "bad", None
