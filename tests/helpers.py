import contextlib
import io
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

SM64_SHA = None  # filled by make_rom


def make_rom(order="z64", size=0x1000, title="TEST GAME", fill=0x11):
    """A tiny synthetic ROM with a valid magic. Returns (bytes in the requested order, big-endian bytes)."""
    be = bytearray([fill]) * size
    be[0:4] = b"\x80\x37\x12\x40"
    t = title.encode("ascii")[:20].ljust(20, b" ")
    be[0x20:0x34] = t
    for i in range(0x40, size):
        be[i] = (i * 7 + 3) & 0xFF
    be = bytes(be)
    if order == "z64":
        return be, be
    b = bytearray(be)
    if order == "v64":
        b[0::2], b[1::2] = be[1::2], be[0::2]
    else:
        b[0::4], b[1::4], b[2::4], b[3::4] = be[3::4], be[2::4], be[1::4], be[0::4]
    return bytes(b), be


def sha1(data):
    import hashlib

    return hashlib.sha1(data).hexdigest()


GAME_INI = """\
id = {id}
name = {name}
year = 1996
players = 2
description = A test game. Two sentences.
rom_label = {label}
rom_sha1 = {sha}      # comma list allowed
rom_at_runtime = {runtime}
binary = {binary}
build = {build}
res_default = 854x480
upstream = https://example.invalid/x
"""


class Env(unittest.TestCase):
    """Temp PIDEN_* directories and a clean environment for every test."""

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="piden-test-")
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.home = os.path.join(self.tmp, "home")
        self.config = os.path.join(self.tmp, "config")
        self.data = os.path.join(self.tmp, "data")
        self.run_dir = os.path.join(self.tmp, "run")
        os.makedirs(os.path.join(self.home, "games"))
        patcher = mock.patch.dict(
            os.environ,
            {
                "PIDEN_HOME": self.home,
                "PIDEN_CONFIG": self.config,
                "PIDEN_DATA": self.data,
                "PIDEN_RUN": self.run_dir,
                "PIDEN_COMPAT_LINK": "",
                "PIDEN_SCREEN": "1920x1080",
            },
        )
        patcher.start()
        self.addCleanup(patcher.stop)
        for k in ("PIDEN_FAKE", "PIDEN_NMCLI", "PIDEN_BLUETOOTHCTL", "PIDEN_ROOT_HELPER", "PIDEN_BOOT_CONFIG",
                  "DISPLAY", "WAYLAND_DISPLAY", "SDL_VIDEODRIVER"):
            os.environ.pop(k, None)

    def fake(self):
        os.environ["PIDEN_FAKE"] = "1"

    def write(self, path, text, mode=None):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)
        if mode:
            os.chmod(path, mode)
        return path

    def add_game(self, gid="sm64", name="Super Test 64", sha="", runtime="no", binary="game.bin", build="pc,pi",
                 label="Super Test 64 (USA)", mods=None, run_sh=True):
        d = os.path.join(self.home, "games", gid)
        self.write(os.path.join(d, "game.ini"), GAME_INI.format(
            id=gid, name=name, sha=sha, runtime=runtime, binary=binary, build=build, label=label))
        if run_sh:
            self.write(os.path.join(d, "run.sh"), "#!/bin/sh\nexit 0\n", 0o755)
        if mods is not None:
            self.write(os.path.join(d, "mods.ini"), mods)
        return d

    def put_rom(self, name, data):
        p = os.path.join(self.data, "roms", name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
        return p

    def put_binary(self, gid="sm64", binary="game.bin"):
        p = os.path.join(self.data, "games", gid, binary)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(b"x")

    def cli(self, *args, stdin=None):
        """-> (exit code, stdout, stderr) of pidenctl in-process."""
        from piden import cli

        out, err = io.StringIO(), io.StringIO()
        old_in = sys.stdin
        if stdin is not None:
            sys.stdin = io.StringIO(stdin)
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = cli.main(list(args))
        finally:
            sys.stdin = old_in
        return code, out.getvalue(), err.getvalue()

    def rows(self, *args):
        code, out, err = self.cli(*args)
        self.assertEqual(code, 0, err)
        return [l.split("\t") for l in out.splitlines()]


def script(path, body):
    with open(path, "w") as f:
        f.write("#!/bin/sh\n" + body)
    os.chmod(path, 0o755)
    return path
