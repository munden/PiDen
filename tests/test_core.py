import os
import stat
import unittest

from helpers import Env


class IniTests(Env):
    def test_parse_comments_sections_inline(self):
        from piden import ini

        d = ini.parse("# c\nid = sm64\nsha = abc   # note\n[mods]\nkey.a = key:#\n; x\nbad line\n")
        self.assertEqual(d[""], {"id": "sm64", "sha": "abc"})
        self.assertEqual(d["mods"], {"key.a": "key:#"})

    def test_set_values_preserves_and_inserts(self):
        from piden import ini

        p = os.path.join(self.tmp, "x.ini")
        self.write(p, "top = 1\n\n[a]\n# keep\nx = 1\n\n[b]\ny = 2\n")
        ini.set_values(p, "a", {"x": "9", "z": "3"})
        ini.set_values(p, "", {"top": "0", "new": "n"})
        ini.set_values(p, "c", {"q": "1"})
        ini.set_values(p, "b", {"y": None})
        d = ini.read(p)
        self.assertEqual(d[""], {"top": "0", "new": "n"})
        self.assertEqual(d["a"], {"x": "9", "z": "3"})
        self.assertEqual(d["b"], {})
        self.assertEqual(d["c"], {"q": "1"})
        self.assertIn("# keep", open(p).read())

    def test_newline_rejected(self):
        from piden import ini
        from piden.errors import PidenError

        with self.assertRaises(PidenError):
            ini.set_values(os.path.join(self.tmp, "y.ini"), "a", {"k": "a\nb=c"})

    def test_remove_section(self):
        from piden import ini

        p = os.path.join(self.tmp, "r.ini")
        self.write(p, "[a]\nx=1\n[b]\ny=2\n")
        self.assertTrue(ini.remove_section(p, "a"))
        self.assertEqual(ini.read(p).get("a"), None)
        self.assertEqual(ini.read(p)["b"], {"y": "2"})


class PathsTests(Env):
    def test_ensure_run_creates_0700_and_link(self):
        from piden import paths

        link = os.path.join(self.tmp, "pg-remote")
        os.environ["PIDEN_COMPAT_LINK"] = link
        paths.ensure_run()
        self.assertEqual(stat.S_IMODE(os.stat(self.run_dir).st_mode), 0o700)
        self.assertEqual(os.readlink(link), self.run_dir)
        paths.ensure_run()  # idempotent

    def test_ensure_run_fixes_mode_and_replaces_empty_dir(self):
        from piden import paths

        os.makedirs(self.run_dir, mode=0o755)
        os.chmod(self.run_dir, 0o755)
        link = os.path.join(self.tmp, "pg-remote")
        os.mkdir(link)
        os.environ["PIDEN_COMPAT_LINK"] = link
        paths.ensure_run()
        self.assertEqual(stat.S_IMODE(os.stat(self.run_dir).st_mode), 0o700)
        self.assertTrue(os.path.islink(link))

    def test_nonempty_dir_not_deleted(self):
        from piden import paths

        link = os.path.join(self.tmp, "pg-remote")
        os.mkdir(link)
        self.write(os.path.join(link, "keep"), "x")
        os.environ["PIDEN_COMPAT_LINK"] = link
        paths.ensure_run()
        self.assertTrue(os.path.isdir(link) and not os.path.islink(link))
        self.assertTrue(os.path.exists(os.path.join(link, "keep")))

    def test_wrong_target_symlink_replaced(self):
        from piden import paths

        link = os.path.join(self.tmp, "pg-remote")
        os.symlink("/nonexistent", link)
        os.environ["PIDEN_COMPAT_LINK"] = link
        paths.ensure_run()
        self.assertEqual(os.readlink(link), self.run_dir)

    def test_run_dir_symlink_refused(self):
        from piden import paths
        from piden.errors import PidenError

        os.makedirs(self.tmp + "/elsewhere")
        os.symlink(self.tmp + "/elsewhere", self.run_dir)
        with self.assertRaises(PidenError):
            paths.ensure_run()

    def test_atomic_write(self):
        from piden import paths

        p = os.path.join(self.tmp, "sub", "f.txt")
        paths.atomic_write(p, "one")
        paths.atomic_write(p, "two")
        self.assertEqual(open(p).read(), "two")
        self.assertEqual(os.listdir(os.path.dirname(p)), ["f.txt"])

    def test_defaults_from_xdg(self):
        from piden import paths

        del os.environ["PIDEN_CONFIG"]
        os.environ["XDG_CONFIG_HOME"] = "/x/cfg"
        self.assertEqual(paths.config_dir(), "/x/cfg/piden")


class ConfigTests(Env):
    def test_defaults(self):
        from piden import config

        d = config.get_all()
        self.assertEqual(d["update_branch"], "main")
        self.assertEqual(d["web_port"], "80")
        self.assertEqual(d["home_combo"], "guide,start+back")
        self.assertLessEqual(len(d["player_name"]), 15)
        self.assertTrue(d["player_name"])

    def test_set_get_roundtrip_and_file(self):
        from piden import config

        config.set("web_port", "8080")
        self.assertEqual(config.get("web_port"), "8080")
        self.assertIn("[piden]", open(config.path()).read())

    def test_player_name(self):
        from piden import config

        self.assertEqual(config.set("player_name", "  Alexander the Great Player "), "Alexander the G")
        self.assertEqual(config.set("player_name", "Zoeé"), "Zoe?")
        from piden.errors import PidenError

        with self.assertRaises(PidenError):
            config.set("player_name", "   ")

    def test_validation_errors(self):
        from piden import config
        from piden.errors import PidenError

        bad = [("web_port", "0"), ("web_port", "70000"), ("web_port", "x"), ("web_enabled", "2"),
               ("home_hold_ms", "10"), ("home_combo", "guide,bogus"), ("home_combo", ""),
               ("update_branch", "-x"), ("update_branch", "a b"), ("update_remote", "ftp://x"),
               ("web_pin", "a b"), ("ui_scale", "9"), ("nonsense", "1")]
        for k, v in bad:
            with self.subTest(k=k, v=v):
                with self.assertRaises(PidenError):
                    config.set(k, v)
        self.assertFalse(os.path.exists(config.path()))

    def test_home_combo_normalised(self):
        from piden import config

        self.assertEqual(config.set("home_combo", "start+back, guide,guide"), "start+back,guide")
        self.assertEqual(config.set("home_combo", "l+r+start"), "l+r+start")

    def test_unknown_get(self):
        from piden import config
        from piden.errors import PidenError

        with self.assertRaises(PidenError):
            config.get("nope")

    def test_stored_value_overrides_default(self):
        from piden import config

        self.write(config.path(), "[piden]\nweb_pin = 1234   # my pin\n")
        self.assertEqual(config.get("web_pin"), "1234")


if __name__ == "__main__":
    unittest.main()
