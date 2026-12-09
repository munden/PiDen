import os
import unittest

from helpers import Env, make_rom, sha1, script

MODS = """\
[online]
name = Online lobby
description = Play against others.
default = off
env = GE_NET_HOST=pi.example GE_NET_PORT=27007
args = --net
requires = net

[hd]
name = HD textures
description = Sharper.
default = on
args = --hd --x
"""


class StatusTests(Env):
    def status(self, gid="sm64"):
        g = [x for x in __import__("piden.games", fromlist=["x"]).list_games() if x["id"] == gid][0]
        return g["status"], g["detail"]

    def test_need_rom_when_no_binary_and_build_on_pi(self):
        self.add_game(sha="a" * 40)
        self.assertEqual(self.status(), ("need-rom", "Copy your ROM: Super Test 64 (USA)"))

    def test_need_build_with_rom(self):
        raw, be = make_rom()
        self.add_game(sha=sha1(be))
        self.put_rom("x.z64", raw)
        st, detail = self.status()
        self.assertEqual(st, "need-build")
        self.assertIn("device", detail)

    def test_pc_only_build_without_rom_is_need_build(self):
        self.add_game(build="pc", sha="a" * 40)
        st, detail = self.status()
        self.assertEqual(st, "need-build")
        self.assertIn("pc-build.sh", detail)

    def test_build_none_wants_package(self):
        self.add_game(build="none", sha="a" * 40)
        st, detail = self.status()
        self.assertEqual((st, detail), ("need-build", "Install the game package made on a PC"))

    def test_ready_without_rom_when_not_needed_at_runtime(self):
        self.add_game(sha="a" * 40, runtime="no")
        self.put_binary()
        self.assertEqual(self.status()[0], "ready")

    def test_runtime_rom_missing(self):
        self.add_game(sha="a" * 40, runtime="yes")
        self.put_binary()
        self.assertEqual(self.status()[0], "need-rom")

    def test_runtime_rom_present(self):
        raw, be = make_rom()
        self.add_game(sha=sha1(be) + ", " + "b" * 40, runtime="yes")
        self.put_binary()
        self.put_rom("r.z64", raw)
        self.assertEqual(self.status()[0], "ready")

    def test_rom_under_other_byte_order_matches(self):
        raw, be = make_rom("n64")
        self.add_game(sha=sha1(be), runtime="yes")
        self.put_binary()
        self.put_rom("r.n64", raw)
        self.assertEqual(self.status()[0], "ready")

    def test_unsupported_without_run_sh_or_binary_key(self):
        self.add_game(run_sh=False)
        self.assertEqual(self.status()[0], "unsupported")
        self.add_game("g2", binary="")
        self.assertEqual(self.status("g2")[0], "unsupported")

    def test_binary_path_escape_is_not_a_binary(self):
        self.add_game(binary="../../etc/passwd", sha="a" * 40, build="none")
        self.assertEqual(self.status()[0], "need-build")

    def test_list_skips_folders_without_game_ini(self):
        self.add_game()
        os.makedirs(os.path.join(self.home, "games", "empty"))
        from piden import games

        self.assertEqual([g["id"] for g in games.list_games()], ["sm64"])

    def test_cli_games_tsv(self):
        self.add_game(sha="a" * 40)
        self.add_game("conker", name="Test Squirrel", binary="c.bin", build="none")
        self.assertEqual(
            self.rows("games"),
            [["conker", "Test Squirrel", "need-build", "Install the game package made on a PC"],
             ["sm64", "Super Test 64", "need-rom", "Copy your ROM: Super Test 64 (USA)"]],
        )

    def test_unknown_game(self):
        code, out, err = self.cli("game", "nope")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("Unknown game", err)
        code, out, err = self.cli("game", "../etc")
        self.assertEqual(code, 1)


class GameInfoTests(Env):
    def test_game_keys_and_defaults(self):
        raw, be = make_rom()
        self.add_game(sha=sha1(be))
        p = self.put_rom("r.z64", raw)
        rows = self.rows("game", "sm64")
        self.assertEqual([r[0] for r in rows], ["name", "status", "detail", "res", "filter", "rom", "rom_label",
                                                  "rom_sha1", "players", "description", "binary", "build"])
        d = dict((r[0], r[1]) for r in rows)
        self.assertEqual(d["res"], "854x480")
        self.assertEqual(d["filter"], "smooth")
        self.assertEqual(d["rom"], p)
        self.assertEqual(d["rom_sha1"], sha1(be))
        self.assertEqual(d["players"], "2")
        self.assertEqual(d["build"], "pc,pi")

    def test_res_list_shape_and_screen_limit(self):
        self.add_game()
        rows = self.rows("res-list", "sm64")
        self.assertEqual(rows[0][0], "native")
        self.assertEqual(rows[0][2], "native")
        self.assertEqual([r[0] for r in rows[1:6]], ["1280x720", "960x540", "854x480", "640x360", "426x240"])
        self.assertTrue(all(r[2] == "16:9" for r in rows[1:6]))
        self.assertTrue(all(r[2] == "4:3" for r in rows[6:]))
        self.assertEqual([r[3] for r in rows if r[3] == "1"], ["1"])
        self.assertEqual(rows[3][3], "1")  # res_default 854x480 is current
        os.environ["PIDEN_SCREEN"] = "800x480"
        vals = [r[0] for r in self.rows("res-list", "sm64")]
        self.assertNotIn("1280x720", vals)
        self.assertNotIn("960x540", vals)
        self.assertIn("640x360", vals)
        self.assertIn("640x480", vals)
        self.assertNotIn("960x720", vals)

    def test_set_res_and_filter_persist(self):
        self.add_game()
        self.assertEqual(self.cli("set", "sm64", "res", "640x480")[0], 0)
        self.assertEqual(self.cli("set", "sm64", "filter", "nearest")[0], 0)
        d = dict((r[0], r[1]) for r in self.rows("game", "sm64"))
        self.assertEqual((d["res"], d["filter"]), ("640x480", "nearest"))
        self.cli("set", "sm64", "res", "native")
        self.assertEqual(dict((r[0], r[1]) for r in self.rows("game", "sm64"))["res"], "native")
        self.assertTrue(os.path.exists(os.path.join(self.config, "games", "sm64.ini")))

    def test_set_validation(self):
        self.add_game()
        for args in (("res", "123x45"), ("res", "bogus"), ("filter", "blurry"), ("size", "1")):
            code, out, err = self.cli("set", "sm64", *args)
            self.assertNotEqual(code, 0, args)
            self.assertEqual(len(err.splitlines()), 1)
        os.environ["PIDEN_SCREEN"] = "800x480"
        self.assertEqual(self.cli("set", "sm64", "res", "1280x720")[0], 1)


class ModTests(Env):
    def test_mods_listing(self):
        self.add_game(mods=MODS)
        rows = self.rows("mods", "sm64")
        self.assertEqual(rows[0], ["online", "off", "0", "Online lobby", "Play against others."])
        self.assertEqual(rows[1], ["hd", "on", "1", "HD textures", "Sharper."])

    def test_requires_feature(self):
        self.add_game(mods=MODS)
        self.write(os.path.join(self.data, "games", "sm64", "features"), "net\n")
        self.assertEqual(self.rows("mods", "sm64")[0][2], "1")

    def test_toggle(self):
        self.add_game(mods=MODS)
        self.assertEqual(self.cli("mod", "sm64", "hd", "off")[0], 0)
        self.assertEqual(self.rows("mods", "sm64")[1][1], "off")
        self.assertEqual(self.cli("mod", "sm64", "online", "on")[0], 1)  # unavailable
        self.write(os.path.join(self.data, "games", "sm64", "features"), "net\n")
        self.assertEqual(self.cli("mod", "sm64", "online", "on")[0], 0)
        self.assertEqual(self.cli("mod", "sm64", "nope", "on")[0], 1)
        self.assertEqual(self.cli("mod", "sm64", "hd", "maybe")[0], 2)

    def test_no_mods_file(self):
        self.add_game()
        self.assertEqual(self.rows("mods", "sm64"), [])


class EnvTests(Env):
    def test_environment(self):
        from piden import config, games

        raw, be = make_rom()
        self.add_game(sha=sha1(be), mods=MODS, runtime="yes")
        rom = self.put_rom("r.z64", raw)
        self.write(os.path.join(self.data, "games", "sm64", "features"), "net\n")
        self.cli("mod", "sm64", "online", "on")
        self.cli("set", "sm64", "filter", "nearest")
        self.cli("set", "sm64", "res", "640x480")
        config.set("player_name", "Tester")
        self.write(os.path.join(self.config, "gamecontrollerdb.txt"), "# x\n")
        e = games.game_env("sm64")
        gd = os.path.join(self.data, "games", "sm64")
        want = {
            "PIDEN_HOME": self.home, "PIDEN_CONFIG": self.config, "PIDEN_DATA": self.data,
            "PIDEN_RUN": self.run_dir, "PIDEN_GAME": "sm64", "PIDEN_GAME_DIR": gd, "PIDEN_ROM": rom,
            "PIDEN_BIN": os.path.join(gd, "game.bin"), "PIDEN_RES": "640x480", "PIDEN_FILTER": "nearest",
            "PIDEN_MODS": "online,hd", "PIDEN_ARGS": "--net --hd --x", "PIDEN_PLAYER_NAME": "Tester",
            "PIDEN_BINDINGS": os.path.join(self.config, "bindings.ini"), "PIDEN_HOME_HOLD_MS": "1500",
            "PIDEN_HOME_COMBO": "guide,start+back", "PG_REMOTE": "1", "PG_RENDER_RES": "640x480",
            "PG_RENDER_FILTER": "nearest", "PIDEN_MOD_ONLINE": "1", "PIDEN_MOD_HD": "1",
            "GE_NET_HOST": "pi.example", "GE_NET_PORT": "27007",
            "SDL_GAMECONTROLLERCONFIG_FILE": os.path.join(self.config, "gamecontrollerdb.txt"),
            "SDL_VIDEODRIVER": "kmsdrm",
        }
        for k, v in want.items():
            self.assertEqual(e.get(k), v, k)

    def test_native_and_smooth_are_empty_and_no_driver_with_display(self):
        from piden import games

        self.add_game()
        self.cli("set", "sm64", "res", "native")
        os.environ["DISPLAY"] = ":0"
        e = games.game_env("sm64")
        self.assertEqual((e["PIDEN_RES"], e["PIDEN_FILTER"], e["PIDEN_ROM"], e["PIDEN_MODS"]), ("", "", "", ""))
        self.assertNotIn("SDL_VIDEODRIVER", e)
        self.assertNotIn("SDL_GAMECONTROLLERCONFIG_FILE", e)

    def test_unavailable_mod_not_exported(self):
        from piden import games

        self.add_game(mods=MODS)
        self.write(os.path.join(self.config, "games", "sm64.ini"), "[mods]\nonline = on\n")
        self.assertEqual(games.game_env("sm64")["PIDEN_MODS"], "hd")

    def test_run_and_build_exec(self):
        """run/build exec the scripts (in a subprocess so this process is kept)."""
        import subprocess
        import sys

        d = self.add_game(build="pi")
        self.write(os.path.join(d, "run.sh"), '#!/bin/sh\necho "run:$PIDEN_GAME:$PIDEN_RES:$*"\nexit 7\n', 0o755)
        self.write(os.path.join(d, "build.sh"), '#!/bin/sh\necho "build:$PIDEN_GAME_DIR:$*"\nexit 0\n', 0o755)
        env = dict(os.environ, PYTHONPATH=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        p = subprocess.run([sys.executable, "-m", "piden", "run", "sm64"], env=env, capture_output=True, text=True)
        self.assertEqual((p.returncode, p.stdout), (7, "run:sm64:854x480:\n"))
        self.assertTrue(os.path.isdir(os.path.join(self.data, "games", "sm64")))
        p = subprocess.run([sys.executable, "-m", "piden", "build", "sm64"], env=env, capture_output=True, text=True)
        self.assertEqual((p.returncode, p.stdout), (0, "build:%s/games/sm64:--on-pi\n" % self.data))

    def test_run_script_without_exec_bit(self):
        import subprocess
        import sys

        d = self.add_game()
        self.write(os.path.join(d, "run.sh"), "echo plain\n", 0o644)
        env = dict(os.environ, PYTHONPATH=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        p = subprocess.run([sys.executable, "-m", "piden", "run", "sm64"], env=env, capture_output=True, text=True)
        self.assertEqual(p.stdout, "plain\n")

    def test_build_on_pc_game_explains(self):
        self.add_game(build="pc")
        code, out, err = self.cli("build", "sm64")
        self.assertEqual(code, 1)
        self.assertIn("pc-build.sh", err)

    def test_wrapper_script_resolves_symlink(self):
        import subprocess

        link = os.path.join(self.tmp, "pidenctl-link")
        root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        os.symlink(os.path.join(root, "bin", "pidenctl"), link)
        env = dict(os.environ)
        env.pop("PIDEN_HOME", None)
        env["PIDEN_FAKE"] = "1"
        p = subprocess.run([link, "sys", "temp"], env=env, capture_output=True, text=True, cwd="/")
        self.assertEqual((p.returncode, p.stdout), (0, "48.3\n"), p.stderr)


if __name__ == "__main__":
    unittest.main()
