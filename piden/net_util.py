"""IPv4 address listing (ip -4 -o addr), shared by wifi and system."""

import re

from . import sh
from .errors import PidenError

_ADDR = re.compile(r"^\d+:\s+(\S+)\s+inet\s+(\d+\.\d+\.\d+\.\d+)(?:/(\d+))?")


def parse_addr(text):
    """Parse `ip -4 -o addr` output -> [(iface, ipv4)] without lo, in the order printed."""
    out = []
    for line in text.splitlines():
        m = _ADDR.match(line.strip())
        if not m:
            continue
        iface = m.group(1).split("@")[0].rstrip(":")
        if iface == "lo":
            continue
        out.append((iface, m.group(2)))
    return out


def addresses():
    rc, out, err = sh.run(["ip", "-4", "-o", "addr"], timeout=5)
    if rc != 0:
        raise PidenError("Cannot list network addresses: %s" % (sh.last_line(err) or "ip failed"))
    return parse_addr(out)
