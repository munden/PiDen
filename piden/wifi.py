"""Wi-Fi through nmcli (terse mode). Read-only queries run nmcli directly; changes go through piden-root.

Passphrase handling: `nmcli --ask device wifi connect SSID` with the passphrase written to nmcli's stdin
(through sudo and piden-root, which only exec nmcli). It is never on any command line."""

import re

from . import fake, net_util, paths, sh
from .errors import PidenError, ToolMissing

NMCLI_BASE = ["-t", "--escape", "yes"]

FAKE_NETWORKS = (
    ("PiDen-Home", 82, "wpa"),
    ("Neighbour-5G", 54, "wpa"),
    ("Cafe: Guest", 41, "open"),
    ("Living Room TV", 33, "wpa"),
    ("OfficeNet", 22, "wpa3"),
)
FAKE_DEFAULT = {"radio": True, "connected": "PiDen-Home", "known": ["PiDen-Home"]}


# ---------------------------------------------------------------- parsing

def split_terse(line):
    """Split one line of `nmcli -t --escape yes` output; handles \\: and \\\\ escapes."""
    fields, cur, i, n = [], [], 0, len(line)
    while i < n:
        c = line[i]
        if c == "\\" and i + 1 < n:
            cur.append(line[i + 1])
            i += 2
            continue
        if c == ":":
            fields.append("".join(cur))
            cur = []
        else:
            cur.append(c)
        i += 1
    fields.append("".join(cur))
    return fields


def _field(s):
    return s.replace("\t", " ").replace("\n", " ").replace("\r", " ")


def map_security(sec):
    """nmcli SECURITY column -> 'open' | 'wep' | 'wpa' | 'wpa3' | 'owe' | '802.1x'."""
    s = (sec or "").strip().upper()
    if s in ("", "--"):
        return "open"
    if "802.1X" in s:
        return "802.1x"
    toks = set(s.replace("/", " ").split())
    if toks & {"WPA3", "SAE"} and not toks & {"WPA1", "WPA2", "WPA"}:
        return "wpa3"
    if "WPA" in s:
        return "wpa"
    if "OWE" in s:
        return "owe"
    if "WEP" in s:
        return "wep"
    return s.lower().split()[0]


def parse_scan(text, known_ssids=()):
    """Parse `-f IN-USE,SSID,SIGNAL,SECURITY device wifi list` output into the merged network list:
    [{ssid, signal, security, known, active}] (empty SSIDs dropped, duplicates merged keeping the
    strongest, active first, then by signal)."""
    best = {}
    known = set(known_ssids)
    for line in text.splitlines():
        if not line.strip():
            continue
        f = split_terse(line)
        if len(f) < 4:
            continue
        in_use, ssid, sig, sec = f[0].strip(), _field(f[1]), f[2].strip(), f[3]
        if not ssid.strip():
            continue
        try:
            signal = max(0, min(100, int(sig)))
        except ValueError:
            signal = 0
        cur = best.get(ssid)
        active = in_use == "*"
        if cur is None:
            best[ssid] = {
                "ssid": ssid,
                "signal": signal,
                "security": map_security(sec),
                "known": ssid in known,
                "active": active,
            }
        else:
            if signal > cur["signal"]:
                cur["signal"] = signal
                cur["security"] = map_security(sec)
            cur["active"] = cur["active"] or active
    out = list(best.values())
    out.sort(key=lambda n: (not n["active"], -n["signal"], n["ssid"].lower()))
    return out


def nm_error(text):
    """Turn nmcli's stderr into a sentence for the player."""
    t = text.strip()
    line = sh.last_line(t) or "unknown error"
    low = t.lower()
    if "secrets were required" in low or "wrong password" in low or "(7)" in low and "secret" in low:
        return "Wrong password"
    if "no network with ssid" in low:
        return "Network not found (out of range?)"
    if "timeout expired" in low or "timed out" in low:
        return "The connection timed out"
    if "not authorized" in low or "insufficient privileges" in low:
        return "Not allowed to change Wi-Fi settings"
    if "no suitable device" in low or "no wi-fi device" in low:
        return "No Wi-Fi adapter found"
    if "wi-fi is disabled" in low or "wifi is disabled" in low:
        return "Wi-Fi is switched off"
    if line.lower().startswith("error:"):
        line = line[6:].strip()
    return line[:140]


# ---------------------------------------------------------------- nmcli calls

def _nm(args, timeout=20):
    rc, out, err = sh.run([sh.nmcli_cmd()] + NMCLI_BASE + list(args), timeout=timeout)
    if rc != 0:
        raise PidenError(nm_error(err or out))
    return out


def _nm_root(args, input=None, timeout=60):
    rc, out, err = sh.run_root(["nmcli"] + list(args), input=input, timeout=timeout)
    if rc != 0:
        raise PidenError(nm_error(err or out))
    return out


def known_connections():
    """-> [{name, uuid, ssid}] for the saved Wi-Fi networks."""
    out = _nm(["-f", "NAME,UUID,TYPE", "connection", "show"])
    res = []
    for line in out.splitlines():
        f = split_terse(line)
        if len(f) >= 3 and f[2] in ("802-11-wireless", "wifi"):
            res.append({"name": f[0], "uuid": f[1], "ssid": f[0]})
    for c in res[:20]:
        try:
            o = _nm(["-f", "802-11-wireless.ssid", "connection", "show", "uuid", c["uuid"]])
        except PidenError:
            continue
        for line in o.splitlines():
            f = split_terse(line)
            if len(f) >= 2 and f[0] == "802-11-wireless.ssid" and f[1]:
                c["ssid"] = f[1]
    return res


def _wifi_device():
    out = _nm(["-f", "DEVICE,TYPE,STATE,CONNECTION", "device", "status"])
    for line in out.splitlines():
        f = split_terse(line)
        if len(f) >= 4 and f[1] == "wifi":
            return f[0], f[2], f[3]
    return None


# ---------------------------------------------------------------- public API

def status():
    """-> {state, ssid, ip, signal}. state: connected|disconnected|off|unavailable. Fast (2-3 nmcli calls)."""
    if paths.fake():
        s = fake.load("wifi", FAKE_DEFAULT)
        if not s["radio"]:
            return {"state": "off", "ssid": "", "ip": "", "signal": None}
        if s["connected"]:
            sig = next((n[1] for n in FAKE_NETWORKS if n[0] == s["connected"]), 60)
            return {"state": "connected", "ssid": s["connected"], "ip": "192.168.1.42", "signal": sig}
        return {"state": "disconnected", "ssid": "", "ip": "", "signal": None}
    empty = {"ssid": "", "ip": "", "signal": None}
    try:
        dev = _wifi_device()
        if dev is None:
            return dict(empty, state="unavailable")
        name, st, conn = dev
        if st == "unavailable":
            radio = _nm(["radio", "wifi"]).strip().lower()
            return dict(empty, state="off" if radio.startswith("disabled") else "unavailable")
        if not st.startswith("connected"):
            return dict(empty, state="disconnected")
        ssid, signal = conn, None
        try:
            out = _nm(["-f", "IN-USE,SSID,SIGNAL", "device", "wifi", "list", "ifname", name, "--rescan", "no"])
            for line in out.splitlines():
                f = split_terse(line)
                if len(f) >= 3 and f[0].strip() == "*":
                    ssid = f[1] or ssid
                    try:
                        signal = int(f[2])
                    except ValueError:
                        pass
                    break
        except PidenError:
            pass
        ip = ""
        try:
            for iface, addr in net_util.addresses():
                if iface == name:
                    ip = addr
                    break
        except PidenError:
            pass
        return {"state": "connected", "ssid": _field(ssid), "ip": ip, "signal": signal}
    except ToolMissing:
        return dict(empty, state="unavailable")


def scan(rescan="auto"):
    """-> [{ssid, signal, security, known, active}]. RESCAN: 'auto' (nmcli decides), 'yes' or 'no'."""
    if paths.fake():
        s = fake.load("wifi", FAKE_DEFAULT)
        if not s["radio"]:
            raise PidenError("Wi-Fi is switched off")
        out = [
            {
                "ssid": n[0],
                "signal": n[1],
                "security": n[2],
                "known": n[0] in s["known"],
                "active": n[0] == s["connected"],
            }
            for n in FAKE_NETWORKS
        ]
        out.sort(key=lambda n: (not n["active"], -n["signal"]))
        return out
    args = ["-f", "IN-USE,SSID,SIGNAL,SECURITY", "device", "wifi", "list", "--rescan"]
    try:
        text = _nm(args + [rescan], timeout=30)
    except ToolMissing:
        raise
    except PidenError:
        if rescan == "no":
            raise
        text = _nm(args + ["no"], timeout=15)
    try:
        known = {c["ssid"] for c in known_connections()}
    except PidenError:
        known = set()
    return parse_scan(text, known)


def _check_ssid(ssid):
    if not isinstance(ssid, str) or not ssid:
        raise PidenError("Give the name of the network")
    if len(ssid.encode("utf-8")) > 32:
        raise PidenError("A network name is at most 32 bytes")
    if any(ord(c) < 32 or ord(c) == 127 for c in ssid):
        raise PidenError("The network name contains control characters")


def check_psk(psk):
    if "\n" in psk or "\r" in psk or "\x00" in psk:
        raise PidenError("The password cannot contain line breaks")
    if re.fullmatch(r"[0-9A-Fa-f]{64}", psk):
        return
    n = len(psk.encode("utf-8"))
    if n < 8 or n > 63:
        raise PidenError("A Wi-Fi password has 8 to 63 characters")


def connect(ssid, psk=None):
    """Connect to SSID (saved network, open network, or with PSK). -> status() dict afterwards."""
    _check_ssid(ssid)
    if psk is not None:
        psk = psk if psk != "" else None
    if psk is not None:
        check_psk(psk)
    if paths.fake():
        s = fake.load("wifi", FAKE_DEFAULT)
        if not s["radio"]:
            raise PidenError("Wi-Fi is switched off")
        net = next((n for n in FAKE_NETWORKS if n[0] == ssid), None)
        if net is None:
            raise PidenError("Network not found (out of range?)")
        if ssid not in s["known"]:
            if net[2] != "open":
                if psk is None:
                    raise PidenError("This network needs a password")
                if psk == "wrongpass":
                    raise PidenError("Wrong password")
            s["known"].append(ssid)
        s["connected"] = ssid
        fake.save("wifi", s)
        return status()
    known = [c for c in known_connections() if c["ssid"] == ssid]
    if known and psk is None:
        _nm_root(["--wait", "30", "connection", "up", "uuid", known[0]["uuid"]], timeout=50)
        return status()
    seen = None
    try:
        seen = next((n for n in scan("no") if n["ssid"] == ssid), None)
    except PidenError as e:
        if isinstance(e, ToolMissing):
            raise
    if seen is not None and seen["security"] == "802.1x":
        raise PidenError("Enterprise (802.1X) networks cannot be set up here")
    secured = seen is None or seen["security"] != "open"
    if psk is None and seen is not None and secured:
        raise PidenError("This network needs a password")
    for c in known:  # a new password replaces the saved profile
        _nm_root(["connection", "delete", "uuid", c["uuid"]])
    args = ["--wait", "30"]
    stdin = None
    if psk is not None and secured:
        args.append("--ask")
        stdin = psk + "\n"
    args += ["device", "wifi", "connect", ssid]
    if seen is None and psk is not None:
        args += ["hidden", "yes"]
    try:
        _nm_root(args, input=stdin, timeout=60)
    except PidenError:
        if not known:
            try:
                for c in known_connections():
                    if c["ssid"] == ssid:
                        _nm_root(["connection", "delete", "uuid", c["uuid"]])
            except PidenError:
                pass
        raise
    return status()


def forget(ssid):
    """Delete the saved network SSID."""
    _check_ssid(ssid)
    if paths.fake():
        s = fake.load("wifi", FAKE_DEFAULT)
        if ssid not in s["known"]:
            raise PidenError("%s is not a saved network" % ssid)
        s["known"].remove(ssid)
        if s["connected"] == ssid:
            s["connected"] = None
        fake.save("wifi", s)
        return
    found = [c for c in known_connections() if c["ssid"] == ssid]
    if not found:
        raise PidenError("%s is not a saved network" % ssid)
    for c in found:
        _nm_root(["connection", "delete", "uuid", c["uuid"]])


def radio(on):
    """Switch the Wi-Fi radio on or off. -> status() dict."""
    if paths.fake():
        s = fake.load("wifi", FAKE_DEFAULT)
        s["radio"] = bool(on)
        if not on:
            s["connected"] = None
        elif s["connected"] is None and s["known"]:
            s["connected"] = s["known"][0]
        fake.save("wifi", s)
        return status()
    _nm_root(["radio", "wifi", "on" if on else "off"])
    return status()
