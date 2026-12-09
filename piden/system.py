"""Overclock presets, sys (temp, version, info, power) and net/web url."""

import os
import re

from . import config, fake, net_util, paths, sh
from .errors import PidenError, ToolMissing

OC_BEGIN = "# >>> piden overclock"
OC_END = "# <<< piden overclock"

OC_PRESETS = (
    (
        "stock",
        "Stock (1.0 GHz)",
        "The standard speed. Nothing is changed in the system settings. Choose this if a game crashes or the board gets hot.",
        {},
    ),
    (
        "mild",
        "Mild (1.2 GHz)",
        "1.2 GHz with a little extra voltage. Usually fine with a heat sink; the board runs warmer. Raising the voltage can void the warranty.",
        {"arm_freq": "1200", "over_voltage": "2"},
    ),
    (
        "fast",
        "Fast (1.3 GHz)",
        "1.3 GHz. Needs good cooling; may be unstable on some boards. Raising the voltage can void the warranty.",
        {"arm_freq": "1300", "over_voltage": "4"},
    ),
)
FAKE_FAMILY = {"commit": "fake000"}


# ---------------------------------------------------------------- net / web url

def net():
    """-> [(iface, ipv4)] for every interface with an address, not lo."""
    if paths.fake():
        s = fake.load("wifi", {"radio": True, "connected": "PiDen-Home", "known": ["PiDen-Home"]})
        return [("wlan0", "192.168.1.42")] if s["radio"] and s["connected"] else []
    return net_util.addresses()


def web_url():
    """'http://<ip>[:port]' for the web remote, or '' (no address / web disabled)."""
    cfg = config.get_all()
    if cfg["web_enabled"] != "1":
        return ""
    try:
        addrs = net()
    except PidenError:
        return ""
    pick = ""
    for iface, ip in addrs:
        if ip.startswith("169.254."):
            continue
        if iface.startswith(("wlan", "wlp", "wlx", "eth", "en")):
            pick = ip
            break
    if not pick:
        return ""
    port = cfg["web_port"]
    try:
        with open(os.path.join(paths.run_dir(), "web.port"), "r") as f:
            v = f.read().strip()
        if re.fullmatch(r"[0-9]{1,5}", v) and 1 <= int(v) <= 65535:
            port = str(int(v))
    except OSError:
        pass
    return "http://%s%s" % (pick, "" if port == "80" else ":" + port)


# ---------------------------------------------------------------- overclock

def oc_parse_block(text):
    """Settings inside the piden block of a config.txt text: None when there is no block, else
    {key: value} (empty dict = block present but empty)."""
    inside = False
    found = False
    vals = {}
    for raw in text.splitlines():
        line = raw.strip()
        if line == OC_BEGIN:
            inside, found = True, True
            continue
        if line == OC_END:
            inside = False
            continue
        if inside and line and not line.startswith("#") and "=" in line:
            k, v = line.split("=", 1)
            vals[k.strip()] = v.strip()
    return vals if found else None


def oc_current():
    """-> 'stock' | 'mild' | 'fast' | 'custom'."""
    if paths.fake():
        return fake.load("oc", {"preset": "stock"})["preset"]
    try:
        with open(paths.boot_config(), "r", encoding="utf-8", errors="replace") as f:
            vals = oc_parse_block(f.read())
    except OSError:
        return "stock"
    if not vals:
        return "stock"
    for name, _, _, want in OC_PRESETS:
        if want and vals == want:
            return name
    return "custom"


def oc_list():
    """-> [{preset, label, detail, current}]."""
    cur = oc_current()
    return [{"preset": n, "label": l, "detail": d, "current": n == cur} for n, l, d, _ in OC_PRESETS]


def oc_set(preset):
    """Select a preset (takes effect after a reboot). -> {preset, reboot_required}."""
    if preset not in [p[0] for p in OC_PRESETS]:
        raise PidenError("Unknown overclock preset '%s' (stock, mild, fast)" % str(preset)[:20])
    if paths.fake():
        fake.save("oc", {"preset": preset})
        return {"preset": preset, "reboot_required": True}
    rc, out, err = sh.run_root(["oc", preset], timeout=30)
    if rc != 0:
        raise PidenError(sh.last_line(err or out) or "Could not change the overclock setting")
    return {"preset": preset, "reboot_required": True}


# ---------------------------------------------------------------- sys

def _read(path, default=""):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return default


def sys_temp():
    """CPU temperature in degrees C as text with one decimal, e.g. '48.3'."""
    if paths.fake():
        return "48.3"
    raw = _read(os.environ.get("PIDEN_THERMAL", "/sys/class/thermal/thermal_zone0/temp")).strip()
    try:
        return "%.1f" % (int(raw) / 1000.0)
    except ValueError:
        raise PidenError("The temperature is not available on this machine")


def sys_version():
    """-> {version, commit, text} ('0.1.0 (abc1234)')."""
    from . import update

    return update.current_version()


def _human_uptime(sec):
    sec = int(sec)
    d, r = divmod(sec, 86400)
    h, r = divmod(r, 3600)
    m = r // 60
    if d:
        return "%d d %d h" % (d, h)
    if h:
        return "%d h %d min" % (h, m)
    return "%d min" % m


THROTTLE_BITS = (
    (0, "under-voltage now"),
    (1, "frequency capped now"),
    (2, "throttled now"),
    (3, "temperature limit now"),
    (16, "under-voltage happened"),
    (17, "frequency cap happened"),
    (18, "throttling happened"),
    (19, "temperature limit happened"),
)


def decode_throttled(value):
    n = int(value, 0)
    names = [name for bit, name in THROTTLE_BITS if n & (1 << bit)]
    return ", ".join(names) if names else "none"


def _kb(meminfo, key):
    m = re.search(r"^%s:\s+(\d+) kB" % key, meminfo, re.M)
    return int(m.group(1)) if m else None


def sys_info():
    """-> [(key, value)] ordered: version, model, os, kernel, memory_total, memory_free, throttled, uptime."""
    if paths.fake():
        from . import update

        return [
            ("version", update.current_version()["text"]),
            ("model", "Raspberry Pi Zero 2 W Rev 1.0 (fake)"),
            ("os", "Debian GNU/Linux 13 (trixie)"),
            ("kernel", "6.12.25+rpt-rpi-v8 aarch64"),
            ("memory_total", "416 MB"),
            ("memory_free", "212 MB"),
            ("throttled", "none"),
            ("uptime", "2 h 5 min"),
        ]
    from . import update

    rows = [("version", update.current_version()["text"])]
    model = _read("/proc/device-tree/model").replace("\x00", "").strip()
    rows.append(("model", model or "unknown"))
    osr = _read("/etc/os-release")
    m = re.search(r'^PRETTY_NAME="?([^"\n]*)"?', osr, re.M)
    rows.append(("os", m.group(1) if m else "unknown"))
    u = os.uname()
    rows.append(("kernel", "%s %s" % (u.release, u.machine)))
    mem = _read("/proc/meminfo")
    tot, free = _kb(mem, "MemTotal"), _kb(mem, "MemAvailable")
    if tot:
        rows.append(("memory_total", "%d MB" % (tot // 1024)))
    if free is not None:
        rows.append(("memory_free", "%d MB" % (free // 1024)))
    try:
        rc, out, err = sh.run(["vcgencmd", "get_throttled"], timeout=5)
        mm = re.search(r"throttled=(0x[0-9a-fA-F]+)", out)
        if rc == 0 and mm:
            rows.append(("throttled", decode_throttled(mm.group(1))))
    except PidenError:
        pass
    up = _read("/proc/uptime").split()
    if up:
        try:
            rows.append(("uptime", _human_uptime(float(up[0]))))
        except ValueError:
            pass
    return rows


def sys_power(action):
    """reboot | poweroff | restart-ui | restart-web, through piden-root."""
    if action not in ("reboot", "poweroff", "restart-ui", "restart-web"):
        raise PidenError("Unknown action '%s' (reboot, poweroff, restart-ui, restart-web)" % str(action)[:20])
    if paths.fake():
        return
    rc, out, err = sh.run_root([action], timeout=30)
    if rc != 0:
        raise PidenError(sh.last_line(err or out) or "The system refused: %s" % action)
