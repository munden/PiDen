import os
import unittest

from helpers import Env

GUID = "030000004c050000cc09000000006800"
MAPPING = GUID + ",PS4 Controller,a:b0,b:b1,x:b3,y:b2,leftx:a0,lefty:a1,dpup:h0.1,platform:Linux,"


class BindingTests(Env):
    def setUp(self):
        super().setUp()
        self.add_game("sm64")

    def eff(self, scope=None):
        from piden import bindings

        return dict(bindings.effective(scope))

    def test_defaults_complete(self):
        from piden import bindings

        d = self.eff()
        for a in ("a", "b", "z", "l", "r", "start", "dup", "ddown", "dleft", "dright", "cup", "cdown", "cleft",
                  "cright", "stick_x", "stick_y", "deadzone"):
            self.assertIn(a, d)
        self.assertEqual(d["b"], "pad:x, pad:b")
        self.assertEqual(d["cright"], "pad:+rightx, pad:y")
        self.assertEqual(d["deadzone"], "12")
        for a in ("a", "b", "z", "l", "r", "start", "dup", "ddown", "dleft", "dright", "cup", "cdown", "cleft", "cright"):
            self.assertTrue(d["key." + a].startswith("key:"), a)
        for s in ("up", "down", "left", "right"):
            self.assertIn("key.stick_" + s, d)
        # every default source is itself valid
        for a, v in bindings.DEFAULTS:
            self.assertEqual(bindings.validate(a, v), v if a != "deadzone" else "12")

    def test_layering(self):
        from piden import bindings

        bindings.set_binding("default", "a", "pad:y")
        bindings.set_binding("default", "deadzone", "20")
        bindings.set_binding("sm64", "a", "pad:b, key:Space")
        bindings.set_binding("sm64", "z", "pad:lefttrigger")
        self.assertEqual(self.eff()["a"], "pad:y")
        self.assertEqual(self.eff("default")["a"], "pad:y")
        self.assertEqual(self.eff("sm64")["a"], "pad:b, key:Space")
        self.assertEqual(self.eff("sm64")["deadzone"], "20")
        self.assertEqual(self.eff("sm64")["z"], "pad:lefttrigger")
        self.assertEqual(self.eff()["z"], "pad:lefttrigger, pad:leftshoulder")
        self.assertEqual(self.eff("sm64")["b"], "pad:x, pad:b")

    def test_reset(self):
        from piden import bindings

        bindings.set_binding("default", "a", "pad:y")
        bindings.set_binding("sm64", "a", "pad:b")
        bindings.reset("sm64")
        self.assertEqual(self.eff("sm64")["a"], "pad:y")
        bindings.reset("default")
        self.assertEqual(self.eff("sm64")["a"], "pad:a")
        bindings.reset("default")  # nothing to do, no error

    def test_game_defaults_layer(self):
        from piden import bindings, paths

        with open(os.path.join(paths.games_dir(), "sm64", "bindings.default"), "w") as f:
            f.write("# game defaults\n[default]\nz = pad:righttrigger\nl =\na = pad:a, pad:x\n")
        self.assertEqual(self.eff("sm64")["z"], "pad:righttrigger")
        self.assertEqual(self.eff("sm64")["l"], "")
        self.assertEqual(self.eff()["z"], "pad:lefttrigger, pad:leftshoulder")  # other scopes untouched
        bindings.set_binding("default", "z", "pad:y")
        self.assertEqual(self.eff("sm64")["z"], "pad:y")  # the owner's [default] wins over the game's file
        bindings.set_binding("sm64", "a", "pad:b")
        self.assertEqual(self.eff("sm64")["a"], "pad:b")

    def test_unbind_with_empty_value(self):
        from piden import bindings

        bindings.set_binding("default", "l", "")
        self.assertEqual(self.eff()["l"], "")
        self.assertEqual(self.cli("bind", "set", "default", "r", "")[0], 0)

    def test_validation(self):
        from piden import bindings
        from piden.errors import PidenError

        bad = [("nope", "pad:a"), ("a", "pad:bogus"), ("a", "pad:+a"), ("a", "joy:1"), ("a", "key:"),
               ("a", "pad:a, pad:zzz"), ("deadzone", "99"), ("deadzone", "x")]
        for a, v in bad:
            with self.subTest(a=a, v=v):
                with self.assertRaises(PidenError):
                    bindings.set_binding("default", a, v)
        self.assertFalse(os.path.exists(bindings.path()))
        for a, v in (("a", "pad:lefttrigger"), ("cup", "pad:-righty"), ("key.a", "key:Left Shift"),
                     ("key.b", "key:,, key:X"), ("stick_x", "pad:leftx")):
            bindings.set_binding("default", a, v)

    def test_comma_key_name(self):
        from piden import bindings

        self.assertEqual(bindings.split_sources("key:,, key:X"), ["key:,", "key:X"])
        self.assertEqual(bindings.split_sources("pad:a,pad:b"), ["pad:a", "pad:b"])

    def test_unknown_scope(self):
        from piden import bindings
        from piden.errors import PidenError

        for f in (lambda: bindings.set_binding("nogame", "a", "pad:a"), lambda: bindings.effective("nogame"),
                  lambda: bindings.reset("../x")):
            with self.assertRaises(PidenError):
                f()

    def test_file_comments_survive_edit(self):
        from piden import bindings

        self.write(bindings.path(), "# mine\n[default]\na = pad:y   # swapped\nfoo = bar\n")
        bindings.set_binding("default", "b", "pad:a")
        text = open(bindings.path()).read()
        self.assertIn("# mine", text)
        self.assertEqual(self.eff()["a"], "pad:y")
        self.assertEqual(self.eff()["b"], "pad:a")

    def test_cli(self):
        rows = self.rows("bind", "list")
        self.assertEqual(rows[0], ["a", "pad:a"])
        self.assertTrue(all(len(r) == 2 for r in rows))
        self.assertEqual(self.cli("bind", "set", "sm64", "a", "pad:b", "key:Space")[0], 0)  # args are joined
        self.assertEqual(dict(map(tuple, self.rows("bind", "list", "sm64")))["a"], "pad:b, key:Space")
        self.assertEqual(dict(map(tuple, self.rows("bind", "list")))["a"], "pad:a")
        self.assertEqual(self.cli("bind", "set", "sm64", "a", "pad:q")[0], 1)
        self.assertEqual(self.cli("bind", "reset", "sm64")[0], 0)
        self.assertEqual(self.cli("bind", "set", "sm64")[0], 2)
        self.assertEqual(self.cli("bind", "list", "zzz")[0], 1)


class PadmapTests(Env):
    def test_add_list_replace_remove(self):
        from piden import bindings

        r = bindings.padmap_add(MAPPING)
        self.assertEqual((r["guid"], r["name"], r["replaced"]), (GUID, "PS4 Controller", False))
        self.assertEqual(bindings.padmap_list()[0]["name"], "PS4 Controller")
        r = bindings.padmap_add(MAPPING.replace("PS4 Controller", "Renamed").upper().replace("RENAMED", "Renamed"))
        self.assertTrue(r["replaced"])
        lst = bindings.padmap_list()
        self.assertEqual(len(lst), 1)
        self.assertEqual(lst[0]["name"], "Renamed")
        bindings.padmap_add("0300000000000000ffff000000000000,Other,a:b0,b:b1,")
        self.assertEqual(len(bindings.padmap_list()), 2)
        bindings.padmap_remove(GUID.upper())
        self.assertEqual([x["name"] for x in bindings.padmap_list()], ["Other"])

    def test_comments_preserved(self):
        from piden import bindings

        self.write(bindings.padmap_path(), "# my pads\n")
        bindings.padmap_add(MAPPING)
        bindings.padmap_remove(GUID)
        self.assertEqual(open(bindings.padmap_path()).read(), "# my pads\n")

    def test_validation(self):
        from piden import bindings
        from piden.errors import PidenError

        bad = ["", "nothex," + "x,a:b0", GUID[:-1] + ",n,a:b0", GUID + ",,a:b0", GUID + ",name", GUID + ",name,a",
               GUID + ",name,a:b0 b:b1", GUID + ",name,:b0", GUID + ",name\nx,a:b0", "a,b"]
        for b in bad:
            with self.subTest(b=b):
                with self.assertRaises(PidenError):
                    bindings.padmap_add(b)
        self.assertFalse(os.path.exists(bindings.padmap_path()))
        with self.assertRaises(PidenError):
            bindings.padmap_remove(GUID)
        with self.assertRaises(PidenError):
            bindings.padmap_remove("xyz")

    def test_cli(self):
        self.assertEqual(self.cli("padmap", "add", MAPPING)[0], 0)
        self.assertEqual(self.rows("padmap", "list"), [[GUID, "PS4 Controller"]])
        self.assertEqual(self.cli("padmap", "remove", GUID)[0], 0)
        self.assertEqual(self.rows("padmap", "list"), [])
        self.assertEqual(self.cli("padmap", "add", "garbage")[0], 1)


class ConfigCliTests(Env):
    def test_config_get_set(self):
        self.assertEqual(self.rows("config", "get", "web_port"), [["80"]])
        self.assertEqual(self.cli("config", "set", "web_port", "8080"), (0, "", ""))
        self.assertEqual(self.rows("config", "get", "web_port"), [["8080"]])
        code, out, err = self.cli("config", "set", "web_port", "abc")
        self.assertEqual(code, 1)
        self.assertEqual(len(err.splitlines()), 1)
        allrows = self.rows("config", "get")
        self.assertEqual([r[0] for r in allrows][:3], ["player_name", "update_branch", "update_remote"])
        self.assertEqual(self.cli("config", "get", "bogus")[0], 1)

    def test_web_url_cli(self):
        self.fake()
        self.assertEqual(self.rows("web", "url"), [["http://192.168.1.42"]])
        self.cli("config", "set", "web_port", "8080")
        self.assertEqual(self.rows("web", "url"), [["http://192.168.1.42:8080"]])
        self.cli("config", "set", "web_enabled", "0")
        self.assertEqual(self.cli("web", "url"), (0, "", ""))

    def test_json_flag(self):
        import json

        code, out, err = self.cli("config", "get", "--json")
        self.assertEqual(json.loads(out)["web_port"], "80")
        self.add_game()
        code, out, err = self.cli("games", "--json")
        self.assertEqual(json.loads(out)[0]["id"], "sm64")


if __name__ == "__main__":
    unittest.main()
