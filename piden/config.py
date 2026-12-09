"""piden.ini ([piden] section): defaults, validation, atomic writes."""

import os
import re

from . import ini, paths
from .errors import PidenError

HOME_COMBOS = ("guide", "start+back", "l+r+start")

KEYS = (
    "player_name",
    "update_branch",
    "update_remote",
    "web_enabled",
    "web_port",
    "web_pin",
    "home_hold_ms",
    "home_combo",
    "ui_scale",
    "remote_preview",
)

_STATIC_DEFAULTS = {
    "update_branch": "main",
    "update_remote": "https://github.com/munden/PiDen.git",
    "web_enabled": "1",
    "web_port": "80",
    "web_pin": "",
    "home_hold_ms": "1500",
    "home_combo": "guide,start+back",
    "ui_scale": "1.0",
    "remote_preview": "1",
}


def path():
    return os.path.join(paths.config_dir(), "piden.ini")


def _hostname_name():
    import socket

    try:
        name = socket.gethostname()
    except OSError:
        name = ""
    name = "".join(c for c in name if " " <= c <= "~")[:15].strip()
    return name or "PiDen"


def defaults():
    d = dict(_STATIC_DEFAULTS)
    d["player_name"] = _hostname_name()
    return d


def _int(key, value, lo, hi):
    if not re.fullmatch(r"[0-9]{1,9}", value):
        raise PidenError("%s must be a whole number from %d to %d" % (key, lo, hi))
    n = int(value)
    if n < lo or n > hi:
        raise PidenError("%s must be a whole number from %d to %d" % (key, lo, hi))
    return str(n)


def validate(key, value):
    """Return the normalised string to store, or raise PidenError."""
    if key not in KEYS:
        raise PidenError("Unknown setting: %s" % key)
    value = "" if value is None else str(value)
    if key == "player_name":
        value = value.strip()
        value = "".join(c if " " <= c <= "~" else ("?" if ord(c) > 126 else "") for c in value)
        value = value.strip()[:15].strip()
        if not value:
            raise PidenError("player_name cannot be empty")
        return value
    value = value.strip()
    if key == "update_branch":
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._/-]{0,99}", value):
            raise PidenError("update_branch must be a git branch name (letters, digits, . _ - /)")
        return value
    if key == "update_remote":
        if not value or re.search(r"\s", value) or value.startswith("-") or len(value) > 300:
            raise PidenError("update_remote must be a git URL without spaces")
        if not re.match(r"(https?://|git://|ssh://|git@|/)", value):
            raise PidenError("update_remote must start with https://, http://, git://, ssh://, git@ or /")
        return value
    if key in ("web_enabled", "remote_preview"):
        if value not in ("0", "1"):
            raise PidenError("%s must be 0 or 1" % key)
        return value
    if key == "web_port":
        return _int(key, value, 1, 65535)
    if key == "web_pin":
        if value and not re.fullmatch(r"[\x21-\x7e]{1,16}", value):
            raise PidenError("web_pin must be empty or 1 to 16 printable characters without spaces")
        return value
    if key == "home_hold_ms":
        return _int(key, value, 300, 10000)
    if key == "home_combo":
        parts = [p.strip() for p in value.split(",") if p.strip()]
        if not parts:
            raise PidenError("home_combo needs at least one of: %s" % ", ".join(HOME_COMBOS))
        for p in parts:
            if p not in HOME_COMBOS:
                raise PidenError("home_combo: unknown entry '%s' (allowed: %s)" % (p, ", ".join(HOME_COMBOS)))
        seen = []
        for p in parts:
            if p not in seen:
                seen.append(p)
        return ",".join(seen)
    if key == "ui_scale":
        if not re.fullmatch(r"[0-9]{1,2}(\.[0-9]{1,2})?", value) or not 0.5 <= float(value) <= 3.0:
            raise PidenError("ui_scale must be a number from 0.5 to 3.0")
        return value
    raise PidenError("Unknown setting: %s" % key)


def get_all():
    """Effective settings: {key: value} for every known key (defaults overlaid with piden.ini)."""
    out = defaults()
    stored = ini.read(path()).get("piden", {})
    for k in KEYS:
        if k in stored:
            out[k] = stored[k]
    if not out["player_name"].strip():
        out["player_name"] = defaults()["player_name"]
    return out


def get(key):
    if key not in KEYS:
        raise PidenError("Unknown setting: %s" % key)
    return get_all()[key]


def set(key, value):
    """Validate and store; returns the stored (normalised) value."""
    v = validate(key, value)
    ini.set_values(path(), "piden", {key: v})
    return v
