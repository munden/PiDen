"""bindings.ini (defaults < game's bindings.default < [default] < [game id]) and gamecontrollerdb.txt (padmap)."""

import os
import re

from . import games, ini, paths
from .errors import PidenError

PAD_NAMES = (
    "a b x y back guide start leftstick rightstick leftshoulder rightshoulder dpup dpdown dpleft dpright "
    "leftx lefty rightx righty lefttrigger righttrigger"
).split()
PAD_AXES = ("leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger")

# Canonical order of everything pidenctl lists.
DEFAULTS = (
    ("a", "pad:a"),
    ("b", "pad:x, pad:b"),
    ("z", "pad:lefttrigger, pad:leftshoulder"),
    ("l", "pad:back"),
    ("r", "pad:righttrigger, pad:rightshoulder"),
    ("start", "pad:start"),
    ("dup", "pad:dpup"),
    ("ddown", "pad:dpdown"),
    ("dleft", "pad:dpleft"),
    ("dright", "pad:dpright"),
    ("cup", "pad:-righty"),
    ("cdown", "pad:+righty"),
    ("cleft", "pad:-rightx"),
    ("cright", "pad:+rightx, pad:y"),
    ("stick_x", "pad:leftx"),
    ("stick_y", "pad:lefty"),
    ("deadzone", "12"),
    ("key.a", "key:X"),
    ("key.b", "key:C"),
    ("key.z", "key:Z"),
    ("key.l", "key:A"),
    ("key.r", "key:S"),
    ("key.start", "key:Return"),
    ("key.dup", "key:T"),
    ("key.ddown", "key:G"),
    ("key.dleft", "key:F"),
    ("key.dright", "key:H"),
    ("key.cup", "key:I"),
    ("key.cdown", "key:K"),
    ("key.cleft", "key:J"),
    ("key.cright", "key:L"),
    ("key.stick_up", "key:Up"),
    ("key.stick_down", "key:Down"),
    ("key.stick_left", "key:Left"),
    ("key.stick_right", "key:Right"),
)
ACTIONS = tuple(a for a, _ in DEFAULTS)
_SPLIT = re.compile(r",\s*(?=(?:pad|key):)")


def path():
    return os.path.join(paths.config_dir(), "bindings.ini")


def split_sources(value):
    value = value.strip()
    if not value:
        return []
    return [p.strip() for p in _SPLIT.split(value)]


def validate_source(src):
    """Check one source ('pad:a', 'pad:-righty', 'key:Left Shift'); returns it normalised."""
    src = src.strip()
    if src.startswith("pad:"):
        name = src[4:]
        sign = ""
        if name[:1] in "+-" and name:
            sign, name = name[0], name[1:]
        if name not in PAD_NAMES:
            raise PidenError("'%s' is not a controller button or axis name (%s)" % (src[:40], " ".join(PAD_NAMES)))
        if sign and name not in PAD_AXES:
            raise PidenError("'%s': + and - only apply to axes" % src[:40])
        return src
    if src.startswith("key:"):
        name = src[4:].strip()
        if not name or any(ord(c) < 32 or ord(c) == 127 for c in name) or len(name) > 40:
            raise PidenError("'%s' is not a key name" % src[:40])
        return "key:" + name
    raise PidenError("A source must look like pad:a or key:X, not '%s'" % src[:40])


def validate(action, value):
    """Return the stored text for ACTION = VALUE or raise PidenError."""
    if action not in ACTIONS:
        raise PidenError("Unknown action '%s'" % action[:30])
    value = value.strip()
    if action == "deadzone":
        if not re.fullmatch(r"[0-9]{1,2}", value) or int(value) > 50:
            raise PidenError("deadzone is a percentage from 0 to 50")
        return str(int(value))
    srcs = split_sources(value)
    return ", ".join(validate_source(s) for s in srcs)


def _check_scope(scope):
    if scope == "default":
        return "default"
    if not games.game_exists(scope):
        raise PidenError("Unknown game: %s" % str(scope)[:40])
    return scope


def effective(scope=None):
    """-> [(action, sources)] in canonical order.

    Built-in defaults < the game's own bindings.default < [default] < [scope], the same order the bridge uses.
    """
    if scope in (None, "", "default"):
        scope = None
    else:
        _check_scope(scope)
    sections = ini.read(path())
    vals = dict(DEFAULTS)
    layers = []
    if scope:
        layers.append(ini.read(os.path.join(paths.games_dir(), scope, "bindings.default")).get("default", {}))
    layers.append(sections.get("default", {}))
    if scope:
        layers.append(sections.get(scope, {}))
    for layer in layers:
        for k, v in layer.items():
            if k in vals:
                vals[k] = v
    return [(a, vals[a]) for a in ACTIONS]


def set_binding(scope, action, sources):
    """Store ACTION = SOURCES (string; '' unbinds) in SCOPE ('default' or a game id)."""
    _check_scope(scope)
    v = validate(action, sources)
    ini.set_values(path(), scope, {action: v})
    return v


def reset(scope):
    """Remove every override of SCOPE."""
    _check_scope(scope)
    if os.path.exists(path()):
        ini.remove_section(path(), scope)


# ---------------------------------------------------------------- padmap

_GUID = re.compile(r"[0-9a-fA-F]{32}")
_KV = re.compile(r"[+\-]?[A-Za-z0-9_]+:[^,\s]+")


def padmap_path():
    return os.path.join(paths.config_dir(), "gamecontrollerdb.txt")


def validate_mapping(line):
    """-> (guid lowercase, name, normalised line) for an SDL mapping string, or PidenError."""
    line = line.strip()
    if "\n" in line or "\r" in line or "\t" in line:
        raise PidenError("A mapping is a single line without tabs")
    parts = line.split(",")
    if len(parts) < 3:
        raise PidenError("Not an SDL mapping: expected GUID,name,button:value,...")
    guid, name = parts[0].strip(), parts[1].strip()
    if not _GUID.fullmatch(guid):
        raise PidenError("The mapping must start with a 32-digit hexadecimal GUID")
    if not name or any(ord(c) < 32 for c in name):
        raise PidenError("The mapping needs a controller name")
    pairs = [p.strip() for p in parts[2:] if p.strip()]
    if not pairs:
        raise PidenError("The mapping has no button assignments")
    for p in pairs:
        if not _KV.fullmatch(p):
            raise PidenError("Bad mapping entry '%s' (expected key:value)" % p[:30])
    return guid.lower(), name, ",".join([guid.lower(), name] + pairs) + ","


def _padmap_lines():
    return ini.read_text(padmap_path()).splitlines()


def padmap_list():
    """-> [{guid, name, mapping}] from gamecontrollerdb.txt."""
    out = []
    for line in _padmap_lines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        p = s.split(",")
        if len(p) >= 3 and _GUID.fullmatch(p[0].strip()):
            out.append({"guid": p[0].strip().lower(), "name": p[1].strip(), "mapping": s})
    return out


def padmap_add(mapping):
    """Add or replace (same GUID) a mapping. -> {guid, name, replaced}."""
    guid, name, norm = validate_mapping(mapping)
    lines = _padmap_lines()
    out, replaced = [], False
    for line in lines:
        p = line.strip().split(",")
        if p and p[0].strip().lower() == guid and not line.strip().startswith("#"):
            if not replaced:
                out.append(norm)
                replaced = True
            continue
        out.append(line)
    if not replaced:
        out.append(norm)
    paths.atomic_write(padmap_path(), "\n".join(out) + "\n")
    return {"guid": guid, "name": name, "replaced": replaced}


def padmap_remove(guid):
    guid = guid.strip().lower()
    if not _GUID.fullmatch(guid):
        raise PidenError("A GUID has 32 hexadecimal digits")
    lines = _padmap_lines()
    out = [l for l in lines if l.strip().startswith("#") or l.strip().split(",")[0].strip().lower() != guid]
    if len(out) == len(lines):
        raise PidenError("No mapping with that GUID")
    paths.atomic_write(padmap_path(), "\n".join(out) + ("\n" if out else ""))
