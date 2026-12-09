"""Game registry (games/<id>/game.ini, mods.ini), per-game settings and starting games."""

import os
import re

from . import config, ini, paths, roms
from .errors import PidenError

ID_RE = re.compile(r"[a-z0-9][a-z0-9_-]{0,31}")
MOD_RE = re.compile(r"[A-Za-z0-9_]{1,32}")
RES_RE = re.compile(r"[1-9][0-9]{1,4}x[1-9][0-9]{1,4}")

RES_PRESETS = (
    ("1280x720", "1280x720 (HD, sharpest, slowest)", "16:9"),
    ("960x540", "960x540", "16:9"),
    ("854x480", "854x480 (good balance)", "16:9"),
    ("640x360", "640x360", "16:9"),
    ("426x240", "426x240 (fastest, blocky)", "16:9"),
    ("960x720", "960x720", "4:3"),
    ("640x480", "640x480", "4:3"),
    ("480x360", "480x360", "4:3"),
    ("320x240", "320x240 (original look, fastest)", "4:3"),
)


def _gdir(game_id):
    return os.path.join(paths.games_dir(), game_id)


def _check_id(game_id):
    if not isinstance(game_id, str) or not ID_RE.fullmatch(game_id):
        raise PidenError("Unknown game: %s" % str(game_id)[:40])


def game_exists(game_id):
    return bool(ID_RE.fullmatch(game_id or "")) and os.path.isfile(os.path.join(_gdir(game_id), "game.ini"))


def _load(game_id):
    _check_id(game_id)
    p = os.path.join(_gdir(game_id), "game.ini")
    if not os.path.isfile(p):
        raise PidenError("Unknown game: %s" % game_id)
    return ini.read(p).get("", {})


def _builds(g):
    return [w for w in re.split(r"[,\s]+", g.get("build", "").lower()) if w and w != "none"]


def _flag(v):
    return str(v).strip().lower() in ("yes", "1", "true", "on")


def binary_path(game_id, g=None):
    g = g or _load(game_id)
    b = g.get("binary", "").strip()
    if not b or b.startswith("/") or ".." in b.split("/"):
        return ""
    return os.path.join(paths.game_data_dir(game_id), b)


def _status(game_id, g, rom):
    """-> (status, detail) per the contract; see docs/pidenctl.md for the exact rules."""
    label = g.get("rom_label", "")
    if not g.get("name") or not g.get("binary", "").strip() or not os.path.isfile(
        os.path.join(_gdir(game_id), "run.sh")
    ):
        return "unsupported", "This game is not set up correctly (game.ini or run.sh is missing)"
    builds = _builds(g)
    binp = binary_path(game_id, g)
    have_bin = bool(binp) and os.path.isfile(binp)
    runtime_rom = _flag(g.get("rom_at_runtime", "no"))
    need_rom_msg = "Copy your ROM: %s" % label if label else "Copy your ROM"
    if have_bin:
        if runtime_rom and not rom:
            return "need-rom", need_rom_msg
        return "ready", "Ready to play"
    if (runtime_rom or "pi" in builds) and not rom:
        return "need-rom", need_rom_msg
    if "pi" in builds:
        return "need-build", "Ready to build on this device (takes a while)"
    if "pc" in builds:
        return "need-build", "Build it on a PC with tools/pc-build.sh, then install the package"
    return "need-build", "Install the game package made on a PC"


def list_games():
    """-> [{id, name, status, detail}] sorted by game.ini `order` (a number, optional), then by id."""
    out = []
    gd = paths.games_dir()
    try:
        names = sorted(os.listdir(gd))
    except OSError:
        return out
    rom_list = None
    for gid in names:
        if not ID_RE.fullmatch(gid) or not os.path.isfile(os.path.join(gd, gid, "game.ini")):
            continue
        g = ini.read(os.path.join(gd, gid, "game.ini")).get("", {})
        if rom_list is None:
            rom_list = roms.identify_all()
        rom = roms.find_rom(roms._sha_list(g.get("rom_sha1", "")), rom_list)
        st, detail = _status(gid, g, rom)
        try:
            order = int(g.get("order", ""))
        except ValueError:
            order = 1000
        out.append((order, {"id": gid, "name": g.get("name", gid), "status": st, "detail": detail}))
    out.sort(key=lambda t: (t[0], t[1]["id"]))
    return [d for _, d in out]


def _state_path(game_id):
    return os.path.join(paths.config_dir(), "games", game_id + ".ini")


def _state(game_id):
    return ini.read(_state_path(game_id))


def current_res(game_id, g=None):
    g = g or _load(game_id)
    v = _state(game_id).get("game", {}).get("res", "")
    if v == "native" or RES_RE.fullmatch(v):
        return v
    d = g.get("res_default", "").strip()
    return d if RES_RE.fullmatch(d) else "native"


def current_filter(game_id):
    v = _state(game_id).get("game", {}).get("filter", "")
    return v if v in ("smooth", "nearest") else "smooth"


def game_info(game_id):
    """-> dict: id, name, status, detail, res, filter, rom, rom_label, rom_sha1, players, description,
    binary, build (+ year, upstream, rom_at_runtime)."""
    g = _load(game_id)
    shas = roms._sha_list(g.get("rom_sha1", ""))
    rom = roms.find_rom(shas)
    st, detail = _status(game_id, g, rom)
    return {
        "id": game_id,
        "name": g.get("name", game_id),
        "status": st,
        "detail": detail,
        "res": current_res(game_id, g),
        "filter": current_filter(game_id),
        "rom": rom["path"] if rom else "",
        "rom_label": g.get("rom_label", ""),
        "rom_sha1": ",".join(shas),
        "players": g.get("players", ""),
        "description": g.get("description", ""),
        "binary": g.get("binary", ""),
        "build": g.get("build", ""),
        "year": g.get("year", ""),
        "upstream": g.get("upstream", ""),
        "rom_at_runtime": "yes" if _flag(g.get("rom_at_runtime", "no")) else "no",
    }


# ---------------------------------------------------------------- render size / filter

def screen_size():
    """(w, h) of the connected display, or None. PIDEN_SCREEN=WxH overrides (tests)."""
    v = os.environ.get("PIDEN_SCREEN", "")
    if RES_RE.fullmatch(v):
        w, h = v.split("x")
        return int(w), int(h)
    try:
        base = "/sys/class/drm"
        for name in sorted(os.listdir(base)):
            d = os.path.join(base, name)
            try:
                with open(os.path.join(d, "status")) as f:
                    if f.read().strip() != "connected":
                        continue
                with open(os.path.join(d, "modes")) as f:
                    m = f.readline().strip()
            except OSError:
                continue
            m = m.rstrip("ip")
            if RES_RE.fullmatch(m):
                w, h = m.split("x")
                return int(w), int(h)
    except OSError:
        pass
    return None


def res_list(game_id):
    """-> [{value, label, group, current}]; 'native' first, then 16:9 and 4:3 sizes that fit the screen."""
    g = _load(game_id)
    cur = current_res(game_id, g)
    scr = screen_size()
    out = [
        {
            "value": "native",
            "label": "Native (%dx%d, the screen's own size)" % scr if scr else "Native (the screen's own size)",
            "group": "native",
            "current": cur == "native",
        }
    ]
    for value, label, group in RES_PRESETS:
        w, h = (int(x) for x in value.split("x"))
        if scr and (h > scr[1] or w > scr[0]):
            continue
        out.append({"value": value, "label": label, "group": group, "current": cur == value})
    return out


def set_res(game_id, value):
    _load(game_id)
    value = (value or "").strip()
    if value != "native" and value not in [v for v, _, _ in RES_PRESETS]:
        allowed = [r["value"] for r in res_list(game_id)]
        raise PidenError("Unknown render size '%s' (choose one of: %s)" % (value[:20], ", ".join(allowed)))
    if value != "native" and value not in [r["value"] for r in res_list(game_id)]:
        raise PidenError("%s is bigger than the screen" % value)
    ini.set_values(_state_path(game_id), "game", {"res": value})


def set_filter(game_id, value):
    _load(game_id)
    if value not in ("smooth", "nearest"):
        raise PidenError("filter must be smooth or nearest")
    ini.set_values(_state_path(game_id), "game", {"filter": value})


# ---------------------------------------------------------------- mods

def features(game_id):
    try:
        with open(os.path.join(paths.game_data_dir(game_id), "features"), "r", encoding="utf-8") as f:
            return [l.strip() for l in f if l.strip()]
    except OSError:
        return []


def _mod_defs(game_id):
    _check_id(game_id)
    sections = ini.read(os.path.join(_gdir(game_id), "mods.ini"))
    return [(k, v) for k, v in sections.items() if k and MOD_RE.fullmatch(k)]


def list_mods(game_id):
    """-> [{id, on, available, name, description, requires}]."""
    _load(game_id)
    feats = features(game_id)
    stored = _state(game_id).get("mods", {})
    out = []
    for mid, m in _mod_defs(game_id):
        req = m.get("requires", "").strip()
        on = stored.get(mid, "on" if _flag(m.get("default", "off")) else "off")
        out.append(
            {
                "id": mid,
                "on": _flag(on),
                "available": not req or req in feats,
                "name": m.get("name", mid),
                "description": m.get("description", ""),
                "requires": req,
            }
        )
    return out


def set_mod(game_id, mod_id, on):
    mods = {m["id"]: m for m in list_mods(game_id)}
    if mod_id not in mods:
        raise PidenError("%s has no mod called %s" % (game_id, mod_id[:30]))
    if on and not mods[mod_id]["available"]:
        raise PidenError(
            "%s is not available in this build of the game (it needs '%s')" % (mods[mod_id]["name"], mods[mod_id]["requires"])
        )
    ini.set_values(_state_path(game_id), "mods", {mod_id: "on" if on else "off"})


# ---------------------------------------------------------------- run / build

def game_env(game_id):
    """The variables `pidenctl run` adds to the environment (dict of str)."""
    g = _load(game_id)
    cfg = config.get_all()
    gdata = paths.game_data_dir(game_id)
    rom = roms.find_rom(roms._sha_list(g.get("rom_sha1", "")))
    res = current_res(game_id, g)
    res = "" if res == "native" else res
    filt = "nearest" if current_filter(game_id) == "nearest" else ""
    mods_on = [m for m in list_mods(game_id) if m["on"] and m["available"]]
    defs = dict(_mod_defs(game_id))
    args = []
    extra = {}
    for m in mods_on:
        d = defs[m["id"]]
        for tok in d.get("env", "").split():
            if "=" in tok:
                k, v = tok.split("=", 1)
                if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", k):
                    extra[k] = v
        if d.get("args", "").strip():
            args.append(d["args"].strip())
    e = {
        "PIDEN_HOME": paths.home(),
        "PIDEN_CONFIG": paths.config_dir(),
        "PIDEN_DATA": paths.data_dir(),
        "PIDEN_RUN": paths.run_dir(),
        "PIDEN_GAME": game_id,
        "PIDEN_GAME_DIR": gdata,
        "PIDEN_ROM": rom["path"] if rom else "",
        "PIDEN_BIN": binary_path(game_id, g),
        "PIDEN_RES": res,
        "PIDEN_FILTER": filt,
        "PIDEN_MODS": ",".join(m["id"] for m in mods_on),
        "PIDEN_ARGS": " ".join(args),
        "PIDEN_PLAYER_NAME": cfg["player_name"],
        "PIDEN_BINDINGS": os.path.join(paths.config_dir(), "bindings.ini"),
        "PIDEN_HOME_HOLD_MS": cfg["home_hold_ms"],
        "PIDEN_HOME_COMBO": cfg["home_combo"],
        "PG_REMOTE": "1",
        "PG_RENDER_RES": res,
        "PG_RENDER_FILTER": filt,
    }
    e.update(extra)
    for m in mods_on:
        e["PIDEN_MOD_" + re.sub(r"[^A-Z0-9]", "_", m["id"].upper())] = "1"
    db = os.path.join(paths.config_dir(), "gamecontrollerdb.txt")
    if os.path.isfile(db):
        e["SDL_GAMECONTROLLERCONFIG_FILE"] = db
    if not os.environ.get("DISPLAY") and not os.environ.get("WAYLAND_DISPLAY") and not os.environ.get(
        "SDL_VIDEODRIVER"
    ):
        e["SDL_VIDEODRIVER"] = "kmsdrm"
    return e


def _exec(script, argv_extra, env):
    import sys

    sys.stdout.flush()
    sys.stderr.flush()
    if os.access(script, os.X_OK):
        argv = [script] + argv_extra
        prog = script
    else:
        argv = ["/bin/sh", script] + argv_extra
        prog = "/bin/sh"
    try:
        os.execve(prog, argv, env)
    except OSError as e:
        raise PidenError("Cannot start %s: %s" % (script, e.strerror or e))


def run_game(game_id):
    """Replace this process with games/<id>/run.sh. Does not return."""
    _load(game_id)
    script = os.path.join(_gdir(game_id), "run.sh")
    if not os.path.isfile(script):
        raise PidenError("%s has no run.sh" % game_id)
    add = game_env(game_id)
    try:
        os.makedirs(add["PIDEN_GAME_DIR"], exist_ok=True)
    except OSError as e:
        raise PidenError("Cannot create %s: %s" % (add["PIDEN_GAME_DIR"], e.strerror or e))
    env = dict(os.environ)
    env.update(add)
    _exec(script, [], env)


def build_game(game_id):
    """Replace this process with games/<id>/build.sh --on-pi (only for games that build on the device)."""
    g = _load(game_id)
    if "pi" not in _builds(g):
        raise PidenError(
            "%s is built on a PC with tools/pc-build.sh, then installed here as a package" % g.get("name", game_id)
        )
    script = os.path.join(_gdir(game_id), "build.sh")
    if not os.path.isfile(script):
        raise PidenError("%s has no build.sh" % game_id)
    add = game_env(game_id)
    try:
        os.makedirs(add["PIDEN_GAME_DIR"], exist_ok=True)
    except OSError as e:
        raise PidenError("Cannot create %s: %s" % (add["PIDEN_GAME_DIR"], e.strerror or e))
    env = dict(os.environ)
    env.update(add)
    _exec(script, ["--on-pi"], env)
