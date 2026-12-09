"""pidenctl command line: thin wrappers over the library functions. Machine output is tab-separated."""

import sys

from .errors import PidenError

USAGE = """usage: pidenctl COMMAND [ARGS] [--json]
  games | game ID | res-list ID | set ID res|filter VALUE | mods ID | mod ID MODID on|off
  run ID | build ID | roms [rescan] | install FILE
  wifi status|scan|connect SSID [PSK] [--psk-stdin]|forget SSID|radio on|off | net
  bt status|devices|scan SECONDS|pair MAC|connect MAC|remove MAC|power on|off
  update check|apply | oc list|set PRESET | sys reboot|poweroff|restart-ui|restart-web|temp|version|info
  config get [KEY]|set KEY VALUE | bind list [ID]|set SCOPE ACTION SOURCES...|reset SCOPE
  padmap add LINE|list|remove GUID | web url"""


class Usage(Exception):
    pass


def _cell(v):
    if v is None:
        return ""
    if v is True:
        return "1"
    if v is False:
        return "0"
    return str(v).replace("\t", " ").replace("\r", " ").replace("\n", " ")


def _emit(rows, data, as_json, out):
    if as_json:
        import json

        out.write(json.dumps(rows if data is None else data, ensure_ascii=False) + "\n")
        return
    for r in rows:
        out.write("\t".join(_cell(c) for c in r) + "\n")


def _need(args, n, usage):
    if len(args) != n:
        raise Usage(usage)


def _onoff(v):
    if v not in ("on", "off"):
        raise Usage("expected on or off")
    return v == "on"


# Each handler returns (rows, data) -- data is what --json prints (None: the rows).

def c_games(a):
    _need(a, 0, "pidenctl games")
    from . import games

    g = games.list_games()
    return [(x["id"], x["name"], x["status"], x["detail"]) for x in g], g


def c_game(a):
    _need(a, 1, "pidenctl game ID")
    from . import games

    d = games.game_info(a[0])
    keys = ("name", "status", "detail", "res", "filter", "rom", "rom_label", "rom_sha1", "players",
            "description", "binary", "build")
    return [(k, d[k]) for k in keys], d


def c_res_list(a):
    _need(a, 1, "pidenctl res-list ID")
    from . import games

    r = games.res_list(a[0])
    return [(x["value"], x["label"], x["group"], x["current"]) for x in r], r


def c_set(a):
    if len(a) != 3:
        raise Usage("pidenctl set ID res|filter VALUE")
    from . import games

    if a[1] == "res":
        games.set_res(a[0], a[2])
    elif a[1] == "filter":
        games.set_filter(a[0], a[2])
    else:
        raise Usage("pidenctl set ID res|filter VALUE")
    return [], {}


def c_mods(a):
    _need(a, 1, "pidenctl mods ID")
    from . import games

    m = games.list_mods(a[0])
    return [(x["id"], "on" if x["on"] else "off", x["available"], x["name"], x["description"]) for x in m], m


def c_mod(a):
    _need(a, 3, "pidenctl mod ID MODID on|off")
    from . import games

    games.set_mod(a[0], a[1], _onoff(a[2]))
    return [], {}


def c_run(a):
    _need(a, 1, "pidenctl run ID")
    from . import games

    games.run_game(a[0])


def c_build(a):
    _need(a, 1, "pidenctl build ID")
    from . import games

    games.build_game(a[0])


def c_roms(a):
    from . import roms

    if a not in ([], ["rescan"]):
        raise Usage("pidenctl roms [rescan]")
    r = roms.identify_all(rescan=bool(a))
    return [(x["file"], x["sha1"], x["game"], x["label"]) for x in r], r


def c_install(a):
    _need(a, 1, "pidenctl install FILE")
    from . import roms

    r = roms.install(a[0])
    if r["kind"] == "rom":
        return [("rom", r["file"], r["game"], r["label"])], r
    return [("package", r["game"], r["version"], ",".join(r["features"]))], r


def c_wifi(a, ctx):
    from . import wifi

    if not a:
        raise Usage("pidenctl wifi status|scan|connect|forget|radio")
    cmd, rest = a[0], a[1:]
    if cmd == "status":
        s = wifi.status()
        return [(s["state"], s["ssid"], s["ip"], s["signal"])], s
    if cmd == "scan":
        n = wifi.scan()
        return [(x["ssid"], x["signal"], x["security"], x["known"], x["active"]) for x in n], n
    if cmd == "connect":
        psk = None
        if ctx["psk_stdin"]:
            if len(rest) != 1:
                raise Usage("pidenctl wifi connect SSID --psk-stdin")
            psk = sys.stdin.readline().rstrip("\r\n")
        elif len(rest) == 2:
            psk = rest[1]
        elif len(rest) != 1:
            raise Usage("pidenctl wifi connect SSID [PSK]")
        return [], wifi.connect(rest[0], psk)
    if cmd == "forget":
        _need(rest, 1, "pidenctl wifi forget SSID")
        wifi.forget(rest[0])
        return [], {}
    if cmd == "radio":
        _need(rest, 1, "pidenctl wifi radio on|off")
        return [], wifi.radio(_onoff(rest[0]))
    raise Usage("pidenctl wifi status|scan|connect|forget|radio")


def c_net(a):
    _need(a, 0, "pidenctl net")
    from . import system

    n = system.net()
    return [(i, ip) for i, ip in n], [{"iface": i, "ipv4": ip} for i, ip in n]


def _devrows(d):
    return [(x["mac"], x["name"], x["paired"], x["connected"], x["kind"]) for x in d], d


def c_bt(a):
    from . import bt

    if not a:
        raise Usage("pidenctl bt status|devices|scan|pair|connect|remove|power")
    cmd, rest = a[0], a[1:]
    if cmd == "status":
        s = bt.status()
        return [(s["powered"], s["discovering"])], s
    if cmd == "devices":
        return _devrows(bt.devices())
    if cmd == "scan":
        _need(rest, 1, "pidenctl bt scan SECONDS")
        return _devrows(bt.scan(rest[0]))
    if cmd in ("pair", "connect", "remove"):
        _need(rest, 1, "pidenctl bt %s MAC" % cmd)
        r = getattr(bt, cmd)(rest[0])
        return [], r if r is not None else {}
    if cmd == "power":
        _need(rest, 1, "pidenctl bt power on|off")
        return [], bt.power(_onoff(rest[0]))
    raise Usage("pidenctl bt status|devices|scan|pair|connect|remove|power")


def c_update(a, as_json=False):
    from . import update

    if a == ["check"]:
        r = update.check()
        return [(r["current"], r["latest"], r["available"])], r
    if a == ["apply"]:
        last = ""
        for line in update.apply():
            last = line
            sys.stdout.write(line.replace("\t", " ") + "\n")
            sys.stdout.flush()
        if not last.startswith("ok"):
            return "FAILED"
        return None
    raise Usage("pidenctl update check|apply")


def c_oc(a):
    from . import system

    if a == ["list"]:
        r = system.oc_list()
        return [(x["preset"], x["label"], x["detail"], x["current"]) for x in r], r
    if len(a) == 2 and a[0] == "set":
        return [], system.oc_set(a[1])
    raise Usage("pidenctl oc list|set PRESET")


def c_sys(a):
    from . import system

    if len(a) != 1:
        raise Usage("pidenctl sys reboot|poweroff|restart-ui|restart-web|temp|version|info")
    cmd = a[0]
    if cmd == "temp":
        t = system.sys_temp()
        return [(t,)], {"temp": t}
    if cmd == "version":
        v = system.sys_version()
        return [(v["text"],)], v
    if cmd == "info":
        rows = system.sys_info()
        return rows, dict(rows)
    if cmd in ("reboot", "poweroff", "restart-ui", "restart-web"):
        system.sys_power(cmd)
        return [], {}
    raise Usage("pidenctl sys reboot|poweroff|restart-ui|restart-web|temp|version|info")


def c_config(a):
    from . import config

    if a and a[0] == "get" and len(a) in (1, 2):
        if len(a) == 1:
            d = config.get_all()
            return [(k, d[k]) for k in config.KEYS], d
        v = config.get(a[1])
        return [(v,)], {a[1]: v}
    if len(a) == 3 and a[0] == "set":
        v = config.set(a[1], a[2])
        return [], {a[1]: v}
    raise Usage("pidenctl config get [KEY] | config set KEY VALUE")


def c_bind(a):
    from . import bindings

    if a and a[0] == "list" and len(a) in (1, 2):
        e = bindings.effective(a[1] if len(a) == 2 else None)
        return e, dict(e)
    if len(a) >= 4 and a[0] == "set":
        v = bindings.set_binding(a[1], a[2], ", ".join(a[3:]))
        return [], {a[2]: v}
    if len(a) == 3 and a[0] == "set":  # empty source list: unbind
        v = bindings.set_binding(a[1], a[2], "")
        return [], {a[2]: v}
    if len(a) == 2 and a[0] == "reset":
        bindings.reset(a[1])
        return [], {}
    raise Usage("pidenctl bind list [ID] | bind set SCOPE ACTION SOURCES | bind reset SCOPE")


def c_padmap(a):
    from . import bindings

    if a == ["list"]:
        r = bindings.padmap_list()
        return [(x["guid"], x["name"]) for x in r], r
    if len(a) == 2 and a[0] == "add":
        return [], bindings.padmap_add(a[1])
    if len(a) == 2 and a[0] == "remove":
        bindings.padmap_remove(a[1])
        return [], {}
    raise Usage("pidenctl padmap add \"SDL mapping\" | padmap list | padmap remove GUID")


def c_web(a):
    if a != ["url"]:
        raise Usage("pidenctl web url")
    from . import system

    u = system.web_url()
    return ([(u,)] if u else []), {"url": u}


SIMPLE = {
    "games": c_games, "game": c_game, "res-list": c_res_list, "set": c_set, "mods": c_mods, "mod": c_mod,
    "run": c_run, "build": c_build, "roms": c_roms, "install": c_install, "net": c_net, "bt": c_bt,
    "oc": c_oc, "sys": c_sys, "config": c_config, "bind": c_bind, "padmap": c_padmap, "web": c_web,
}


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    as_json = "--json" in argv
    psk_stdin = "--psk-stdin" in argv
    args = [x for x in argv if x not in ("--json", "--psk-stdin")]
    out = sys.stdout
    try:
        if not args or args[0] in ("-h", "--help", "help"):
            (out if args else sys.stderr).write(USAGE + "\n")
            return 0 if args else 2
        cmd, rest = args[0], args[1:]
        try:
            from . import paths

            paths.ensure_run()
        except PidenError:
            pass
        if cmd == "wifi":
            res = c_wifi(rest, {"psk_stdin": psk_stdin})
        elif cmd == "update":
            res = c_update(rest)
            if res == "FAILED":
                return 1
            if res is None:
                return 0
        elif cmd in SIMPLE:
            res = SIMPLE[cmd](rest)
        else:
            raise Usage("unknown command '%s'\n%s" % (cmd[:30], USAGE))
        if res is not None:
            _emit(res[0], res[1], as_json, out)
        out.flush()
        return 0
    except Usage as e:
        sys.stderr.write(str(e) + "\n")
        return 2
    except PidenError as e:
        sys.stderr.write(e.message + "\n")
        return 1
    except BrokenPipeError:
        return 0
    except KeyboardInterrupt:
        return 130
