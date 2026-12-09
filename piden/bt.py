"""Bluetooth through bluetoothctl (BlueZ 5.82). Scans use `bluetoothctl --timeout N scan on`; pairing drives
one bluetoothctl session so the NoInputNoOutput agent and discovery stay alive for the whole pair/trust/connect."""

import os
import re

from . import fake, paths, sh
from .errors import PidenError, ToolMissing

MAC_RE = re.compile(r"[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}")
_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b\][^\x07]*\x07")
_EVENT = re.compile(r"\[(NEW|CHG|DEL)\]\s+Device\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})\s*(.*)")

GAMEPAD_NAMES = (
    "wireless controller",
    "dualsense",
    "dualshock",
    "xbox",
    "pro controller",
    "joy-con",
    "joycon",
    "8bitdo",
    "gamepad",
    "controller",
    "joystick",
    "game pad",
    "stadia",
    "switch pro",
    "dualsense edge",
    "nintendo",
    "sn30",
    "sf30",
    "retro-bit",
    "gamesir",
    "flydigi",
    "hori",
)
AUDIO_NAMES = ("headphone", "headset", "speaker", "earbuds", "airpods", "buds", "soundbar", "jbl", "bose")

FAKE_DEFAULT = {
    "powered": True,
    "devices": {
        "E4:17:D8:12:34:56": {"name": "Wireless Controller", "kind": "gamepad", "paired": True, "connected": True},
    },
}
FAKE_NEARBY = (
    ("98:B6:E9:AA:BB:01", "Pro Controller", "gamepad"),
    ("2C:81:58:0C:DE:F0", "8BitDo Pro 2", "gamepad"),
    ("00:1A:7D:DA:71:13", "JBL Flip 5", "audio"),
    ("7C:2F:80:01:02:03", "Desk Keyboard", "other"),
)


# ---------------------------------------------------------------- parsing

def clean(text):
    return _ANSI.sub("", text).replace("\r", "")


def safe_name(s):
    return "".join(c for c in s if c >= " " and c != "\x7f").strip()


def parse_devices(text):
    """`bluetoothctl devices` output -> [(MAC, name)]."""
    out = []
    for line in clean(text).splitlines():
        m = re.search(r"Device\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})\s*(.*)$", line)
        if m and line.lstrip().startswith(("Device", "[NEW] Device")):
            out.append((m.group(1).upper(), safe_name(m.group(2))))
    return out


def parse_info(text):
    """`bluetoothctl info MAC` output -> dict (Name, Alias, Class, Icon, Paired, ..., 'UUIDs': [...])."""
    d = {"UUIDs": []}
    for line in clean(text).splitlines():
        m = re.match(r"^Device\s+([0-9A-Fa-f:]{17})", line)
        if m:
            d["mac"] = m.group(1).upper()
            continue
        m = re.match(r"^\s+([A-Za-z][A-Za-z ]*):\s*(.*)$", line)
        if m:
            k, v = m.group(1), m.group(2).strip()
            if k == "UUID":
                d["UUIDs"].append(v)
            else:
                d[k] = v
    return d


def parse_show(text):
    d = {}
    for line in clean(text).splitlines():
        m = re.match(r"^\s+([A-Za-z][A-Za-z ]*):\s*(.*)$", line)
        if m:
            d[m.group(1)] = m.group(2).strip()
    return d


def parse_scan_events(text):
    """Scan output -> {MAC: name or ''} of devices seen (NEW/CHG) and not removed (DEL) again."""
    seen = {}
    for line in clean(text).splitlines():
        m = _EVENT.search(line)
        if not m:
            continue
        kind, mac, rest = m.group(1), m.group(2).upper(), m.group(3).strip()
        if kind == "DEL":
            seen.pop(mac, None)
            continue
        name = seen.get(mac, "")
        if kind == "NEW":
            name = name or safe_name(rest)
        elif rest.startswith("Name:") or rest.startswith("Alias:"):
            name = safe_name(rest.split(":", 1)[1])
        seen[mac] = name
    return seen


def _yes(v):
    return str(v).strip().lower() == "yes"


def _num(v):
    try:
        return int(str(v).split()[0], 0)
    except (ValueError, IndexError):
        return None


def classify(info, name=""):
    """-> 'gamepad' | 'audio' | 'other' from Icon, Class, Appearance, then the name."""
    icon = info.get("Icon", "").lower()
    if icon == "input-gaming":
        return "gamepad"
    if icon.startswith("audio-") or icon.startswith("video-"):
        return "audio"
    if icon.startswith("input-") or icon in ("computer", "phone", "printer", "camera-photo"):
        return "other"
    cls = _num(info.get("Class", ""))
    if cls is not None:
        major = (cls >> 8) & 0x1F
        minor = (cls >> 2) & 0x0F
        if major == 5 and minor in (1, 2):
            return "gamepad"
        if major == 4:
            return "audio"
        if major == 5:
            return "other"
    app = _num(info.get("Appearance", ""))
    if app is not None:
        if (app >> 6) == 0x0F and (app & 0x3F) in (3, 4):
            return "gamepad"
        if (app >> 6) == 0x0F:
            return "other"
    n = (name or info.get("Alias", "") or info.get("Name", "")).lower()
    if any(k in n for k in GAMEPAD_NAMES):
        return "gamepad"
    if any(k in n for k in AUDIO_NAMES):
        return "audio"
    uu = " ".join(info.get("UUIDs", [])).lower()
    if "audio sink" in uu or "headset" in uu or "handsfree" in uu:
        return "audio"
    return "other"


def _device_from_info(mac, info, name_hint=""):
    name = safe_name(info.get("Alias") or info.get("Name") or name_hint or mac)
    return {
        "mac": mac.upper(),
        "name": name,
        "paired": _yes(info.get("Paired", "no")),
        "connected": _yes(info.get("Connected", "no")),
        "kind": classify(info, name),
    }


def bt_error(text):
    """Readable sentence from bluetoothctl output."""
    low = clean(text)
    m = re.search(r"Failed to (?:pair|connect|remove|start discovery|set power \w+)[^:]*:\s*(\S+)", low)
    code = m.group(1) if m else ""
    table = {
        "org.bluez.Error.AuthenticationFailed": "Pairing failed. Put the controller into pairing mode and try again",
        "org.bluez.Error.AuthenticationCanceled": "Pairing was cancelled",
        "org.bluez.Error.AuthenticationRejected": "The device rejected the pairing",
        "org.bluez.Error.AuthenticationTimeout": "Pairing timed out. Put the controller into pairing mode and try again",
        "org.bluez.Error.ConnectionAttemptFailed": "Could not reach the device. Is it switched on and close by?",
        "org.bluez.Error.AlreadyExists": "Already paired",
        "org.bluez.Error.InProgress": "Bluetooth is busy, try again in a moment",
        "org.bluez.Error.NotReady": "Bluetooth is switched off",
        "org.bluez.Error.NotAvailable": "The device is not available",
        "org.bluez.Error.Failed": "Bluetooth refused (try again)",
        "org.bluez.Error.NotSupported": "This device is not supported",
        "org.bluez.Error.Rejected": "The device refused the connection",
    }
    if code in table:
        return table[code]
    if "not available" in low.lower():
        return "Device not found. Put it into pairing mode and scan again"
    if "No default controller" in low or "no default controller" in low:
        return "No Bluetooth adapter found"
    if "org.bluez.Error.AlreadyConnected" in low or "Already Connected" in low:
        return "Already connected"
    line = sh.last_line(low)
    return (line or "Bluetooth failed")[:140]


# ---------------------------------------------------------------- bluetoothctl calls

def _ctl(args, timeout=15, timeout_opt=None):
    cmd = [sh.bluetoothctl_cmd()]
    if timeout_opt:
        cmd += ["--timeout", str(timeout_opt)]
    rc, out, err = sh.run(cmd + list(args), timeout=timeout)
    return rc, clean(out + ("\n" + err if err else ""))


def _check_mac(mac):
    if not isinstance(mac, str) or not MAC_RE.fullmatch(mac):
        raise PidenError("That is not a Bluetooth address (expected AA:BB:CC:DD:EE:FF)")
    return mac.upper()


def _no_adapter(text):
    return "No default controller" in text or "no default controller" in text


def info(mac):
    """-> device dict or None when BlueZ does not know it."""
    mac = _check_mac(mac)
    rc, out = _ctl(["info", mac], timeout=10)
    if "not available" in out or "Device" not in out:
        return None
    return _device_from_info(mac, parse_info(out))


def _powered():
    rc, out = _ctl(["show"], timeout=10)
    if _no_adapter(out):
        raise PidenError("No Bluetooth adapter found")
    return _yes(parse_show(out).get("Powered", "no"))


def _ensure_power():
    if not _powered():
        rc, out = _ctl(["power", "on"], timeout=10)
        if "succeeded" not in out:
            raise PidenError(bt_error(out) if "Failed" in out else "Bluetooth is switched off and could not be turned on")


def status():
    """-> {powered, discovering, available}."""
    if paths.fake():
        s = fake.load("bt", FAKE_DEFAULT)
        return {"powered": bool(s["powered"]), "discovering": False, "available": True}
    try:
        rc, out = _ctl(["show"], timeout=10)
    except ToolMissing:
        return {"powered": False, "discovering": False, "available": False}
    if _no_adapter(out):
        return {"powered": False, "discovering": False, "available": False}
    d = parse_show(out)
    return {"powered": _yes(d.get("Powered", "no")), "discovering": _yes(d.get("Discovering", "no")), "available": True}


def _sorted(devs):
    return sorted(devs, key=lambda d: (d["kind"] != "gamepad", d["name"].lower()))


def devices():
    """Paired devices -> [{mac, name, paired, connected, kind}], gamepads first."""
    if paths.fake():
        s = fake.load("bt", FAKE_DEFAULT)
        return _sorted(
            [
                {"mac": m, "name": d["name"], "paired": True, "connected": bool(d["connected"]), "kind": d["kind"]}
                for m, d in s["devices"].items()
                if d["paired"]
            ]
        )
    rc, out = _ctl(["devices", "Paired"], timeout=10)
    if _no_adapter(out):
        raise PidenError("No Bluetooth adapter found")
    listed = parse_devices(out)
    if not listed and rc != 0:  # older BlueZ without the filter argument
        rc, out = _ctl(["devices"], timeout=10)
        listed = parse_devices(out)
    res = []
    for mac, name in listed[:40]:
        i = info(mac)
        if i and i["paired"]:
            res.append(i)
    return _sorted(res)


def scan(seconds):
    """Scan for SECONDS (1-60). -> unpaired, named devices seen during the scan, gamepads first."""
    try:
        n = int(seconds)
    except (TypeError, ValueError):
        raise PidenError("Give the scan time in seconds")
    n = max(1, min(60, n))
    if paths.fake():
        import time

        time.sleep(n / 4.0)
        s = fake.load("bt", FAKE_DEFAULT)
        res = []
        for mac, name, kind in FAKE_NEARBY:
            d = s["devices"].get(mac)
            if d and d["paired"]:
                continue
            res.append({"mac": mac, "name": name, "paired": False, "connected": False, "kind": kind})
        return _sorted(res)
    _ensure_power()
    rc, out = _ctl(["scan", "on"], timeout=n + 20, timeout_opt=n)
    if "Failed to start discovery" in out:
        raise PidenError(bt_error(out))
    seen = parse_scan_events(out)
    try:
        _ctl(["scan", "off"], timeout=8)
    except PidenError:
        pass
    res = []
    for mac, name in list(seen.items())[:30]:
        i = info(mac)
        if i is None or i["paired"]:
            continue
        if not name and i["name"].upper().replace("-", ":") == mac:
            continue  # nameless advertiser (beacon etc.)
        if i["name"].upper().replace("-", ":") == mac:
            continue
        res.append(i)
    return _sorted(res)


class _Session:
    """One interactive bluetoothctl process driven through a pipe, with an expect-style reader."""

    def __init__(self):
        import subprocess

        try:
            self.p = subprocess.Popen(
                [sh.bluetoothctl_cmd()],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                env=sh.env(),
            )
        except FileNotFoundError:
            raise ToolMissing("bluetoothctl is not installed")
        self.buf = b""
        self.lines = []
        self.log = []

    def send(self, line):
        try:
            self.p.stdin.write((line + "\n").encode())
            self.p.stdin.flush()
        except OSError:
            raise PidenError("bluetoothctl stopped unexpectedly")

    def expect(self, patterns, timeout):
        """-> (index, match) of the first matching line, or None on timeout / exit."""
        import select
        import time

        deadline = time.monotonic() + timeout
        fd = self.p.stdout.fileno()
        eof = False
        while True:
            while self.lines:
                line = self.lines.pop(0)
                self.log.append(line)
                for i, pat in enumerate(patterns):
                    m = pat.search(line)
                    if m:
                        return i, m
            left = deadline - time.monotonic()
            if left <= 0 or eof:
                return None
            r, _, _ = select.select([fd], [], [], min(left, 0.5))
            if r:
                chunk = os.read(fd, 4096)
                if not chunk:
                    eof = True
                    continue
                self.buf += chunk
                parts = self.buf.replace(b"\r", b"\n").split(b"\n")
                self.buf = parts.pop()
                for p in parts:
                    t = clean(p.decode("utf-8", "replace")).strip()
                    if t:
                        self.lines.append(t)
            elif self.p.poll() is not None:
                eof = True

    def close(self):
        try:
            self.send("quit")
        except PidenError:
            pass
        try:
            self.p.wait(timeout=2)
        except Exception:
            self.p.kill()
            self.p.wait()
        for f in (self.p.stdin, self.p.stdout):
            try:
                f.close()
            except OSError:
                pass


def _rx(p):
    return re.compile(p)


def pair(mac):
    """Pair, trust and connect MAC (agent NoInputNoOutput, no PIN). -> device dict."""
    mac = _check_mac(mac)
    if paths.fake():
        s = fake.load("bt", FAKE_DEFAULT)
        d = s["devices"].get(mac)
        if d is None:
            near = next((n for n in FAKE_NEARBY if n[0] == mac), None)
            if near is None:
                raise PidenError("Device not found. Put it into pairing mode and scan again")
            d = {"name": near[1], "kind": near[2], "paired": False, "connected": False}
        d["paired"] = True
        d["connected"] = True
        s["devices"][mac] = d
        fake.save("bt", s)
        return {"mac": mac, "name": d["name"], "paired": True, "connected": True, "kind": d["kind"]}
    _ensure_power()
    cached = any(m == mac for m, _ in parse_devices(_ctl(["devices"], timeout=10)[1]))
    s = _Session()
    try:
        for c in ("power on", "agent NoInputNoOutput", "default-agent", "pairable on", "scan on"):
            s.send(c)
        seen = s.expect([_rx(re.escape(mac) + r"|" + re.escape(mac.replace(":", "_")))], 12)
        if seen is None and not cached:
            raise PidenError("Device not found. Put it into pairing mode and try again")
        cur = info(mac)
        if not cur or not cur["paired"]:
            s.send("pair " + mac)
            r = s.expect(
                [
                    _rx(r"Pairing successful"),
                    _rx(r"Failed to pair:\s*(\S+)"),
                    _rx(r"Device " + re.escape(mac) + r" not available"),
                    _rx(re.escape(mac) + r"\s+Paired:\s*yes"),
                ],
                35,
            )
            if r is None:
                raise PidenError("Pairing timed out. Put the controller into pairing mode and try again")
            if r[0] == 1 and "AlreadyExists" not in r[1].group(1):
                raise PidenError(bt_error(r[1].group(0)))
            if r[0] == 2:
                raise PidenError("Device not found. Put it into pairing mode and scan again")
        s.send("trust " + mac)
        s.expect([_rx(r"trust succeeded"), _rx(r"Failed to trust")], 6)
        cur = info(mac)
        if not cur or not cur["connected"]:
            s.send("connect " + mac)
            r = s.expect(
                [_rx(r"Connection successful"), _rx(r"Failed to connect:\s*(\S+)"), _rx(r"Connected:\s*yes")], 25
            )
            if r is None:
                raise PidenError("Paired, but the connection timed out. Switch the controller off and on again")
            if r[0] == 1 and "AlreadyConnected" not in r[1].group(1):
                raise PidenError("Paired, but could not connect: " + bt_error(r[1].group(0)))
        s.send("scan off")
    finally:
        s.close()
    res = info(mac)
    if res is None or not res["paired"]:
        raise PidenError("Pairing did not finish")
    return res


def connect(mac):
    """Connect an already paired device. -> device dict."""
    mac = _check_mac(mac)
    if paths.fake():
        s = fake.load("bt", FAKE_DEFAULT)
        d = s["devices"].get(mac)
        if not d or not d["paired"]:
            raise PidenError("Device not found. Pair it first")
        d["connected"] = True
        fake.save("bt", s)
        return {"mac": mac, "name": d["name"], "paired": True, "connected": True, "kind": d["kind"]}
    _ensure_power()
    rc, out = _ctl(["connect", mac], timeout=35, timeout_opt=25)
    if "Connection successful" not in out and "Already connected" not in out:
        raise PidenError(bt_error(out))
    res = info(mac)
    if res is None:
        raise PidenError("Device not found")
    return res


def remove(mac):
    """Unpair and forget MAC."""
    mac = _check_mac(mac)
    if paths.fake():
        s = fake.load("bt", FAKE_DEFAULT)
        if mac not in s["devices"]:
            raise PidenError("Device not found")
        del s["devices"][mac]
        fake.save("bt", s)
        return
    rc, out = _ctl(["remove", mac], timeout=15)
    if "has been removed" not in out and "removed" not in out:
        raise PidenError(bt_error(out))


def power(on):
    """Switch the adapter on or off. -> status() dict."""
    if paths.fake():
        s = fake.load("bt", FAKE_DEFAULT)
        s["powered"] = bool(on)
        if not on:
            for d in s["devices"].values():
                d["connected"] = False
        fake.save("bt", s)
        return status()
    rc, out = _ctl(["power", "on" if on else "off"], timeout=10)
    if "succeeded" not in out:
        raise PidenError(bt_error(out))
    return status()
