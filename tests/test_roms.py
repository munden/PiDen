import io
import os
import tarfile
import unittest

from helpers import Env, make_rom, sha1


def make_tar(path, members):
    """members: list of (name, bytes|None for dir|TarInfo-callable)."""
    with tarfile.open(path, "w:gz") as tf:
        for name, content in members:
            if isinstance(content, tarfile.TarInfo):
                content.name = name
                tf.addfile(content)
            elif content is None:
                ti = tarfile.TarInfo(name)
                ti.type = tarfile.DIRTYPE
                ti.mode = 0o755
                tf.addfile(ti)
            else:
                ti = tarfile.TarInfo(name)
                ti.size = len(content)
                ti.mode = 0o755 if name.endswith(".bin") else 0o644
                tf.addfile(ti, io.BytesIO(content))
    return path


GOOD_INI = b"game = sm64\nfeatures = net, hd\nversion = 1.2.3\n"


class ByteOrderTests(Env):
    def test_detect(self):
        from piden import roms

        self.assertEqual(roms.detect_order(b"\x80\x37\x12\x40"), "z64")
        self.assertEqual(roms.detect_order(b"\x37\x80\x40\x12"), "v64")
        self.assertEqual(roms.detect_order(b"\x40\x12\x37\x80"), "n64")
        self.assertIsNone(roms.detect_order(b"\x00\x00\x00\x00"))
        self.assertIsNone(roms.detect_order(b"\x80"))

    def test_conversion_all_orders(self):
        from piden import roms

        for order in ("z64", "v64", "n64"):
            raw, be = make_rom(order, size=0x2000)
            self.assertEqual(roms.detect_order(raw), order)
            self.assertEqual(roms.to_z64(raw, order), be)

    def test_hash_all_orders_equal(self):
        from piden import roms

        shas = set()
        for order in ("z64", "v64", "n64"):
            raw, be = make_rom(order, title="HASH TEST")
            p = self.put_rom("r-" + order, raw)
            sha, title, o = roms.hash_rom(p)
            shas.add(sha)
            self.assertEqual(title, "HASH TEST")
            self.assertEqual(o, order)
        self.assertEqual(shas, {sha1(make_rom("z64", title="HASH TEST")[1])})

    def test_chunked_conversion_matches(self):
        from piden import roms

        old = roms.CHUNK
        roms.CHUNK = 64
        try:
            raw, be = make_rom("n64", size=0x1000)
            p = self.put_rom("big.n64", raw)
            self.assertEqual(roms.hash_rom(p)[0], sha1(be))
        finally:
            roms.CHUNK = old


class InstallRomTests(Env):
    def test_install_known_game_converts_and_names(self):
        from piden import roms

        raw, be = make_rom("v64", title="SUPER TEST")
        self.add_game(sha=sha1(be))
        src = os.path.join(self.tmp, "Super Test (USA).v64")
        with open(src, "wb") as f:
            f.write(raw)
        r = roms.install(src)
        self.assertEqual(r["kind"], "rom")
        self.assertEqual(r["file"], "sm64.z64")
        self.assertEqual(r["game"], "sm64")
        self.assertEqual(r["label"], "Super Test 64 (USA)")
        self.assertTrue(r["converted"])
        with open(os.path.join(self.data, "roms", "sm64.z64"), "rb") as f:
            self.assertEqual(f.read(), be)
        self.assertTrue(os.path.exists(src))
        self.assertEqual(os.listdir(os.path.join(self.data, "roms")).count(".index"), 1)

    def test_install_unknown_keeps_sanitised_name(self):
        from piden import roms

        raw, be = make_rom("n64", title="MYSTERY")
        src = os.path.join(self.tmp, "we ird:na/me*.n64".replace("/", "_"))
        with open(src, "wb") as f:
            f.write(raw)
        r = roms.install(src)
        self.assertEqual(r["game"], "-")
        self.assertEqual(r["file"], "we ird_na_me_.z64")
        self.assertEqual(r["label"], "Unknown N64 ROM: MYSTERY")
        self.assertEqual(r["order"], "n64")

    def test_collision_with_different_rom_keeps_both(self):
        from piden import roms

        self.add_game(sha="0" * 40)
        a, _ = make_rom("z64", title="A")
        b, _ = make_rom("z64", title="B")
        for n, data in (("x.z64", a), ("x2.z64", b)):
            p = os.path.join(self.tmp, n)
            open(p, "wb").write(data)
        r1 = roms.install(os.path.join(self.tmp, "x.z64"))
        os.rename(os.path.join(self.data, "roms", r1["file"]), os.path.join(self.data, "roms", "x.z64"))
        shutil_copy = os.path.join(self.tmp, "x.z64")
        open(shutil_copy, "wb").write(b)
        r2 = roms.install(shutil_copy)
        self.assertNotEqual(r2["file"], "x.z64")
        self.assertEqual(len(roms.identify_all()), 2)

    def test_rejects(self):
        from piden import roms
        from piden.errors import PidenError

        junk = os.path.join(self.tmp, "junk.z64")
        open(junk, "wb").write(b"\x00" * 5000)
        with self.assertRaises(PidenError):
            roms.install(junk)
        tiny = os.path.join(self.tmp, "tiny.z64")
        open(tiny, "wb").write(b"\x80\x37\x12\x40")
        with self.assertRaises(PidenError):
            roms.install(tiny)
        odd = os.path.join(self.tmp, "odd.n64")
        open(odd, "wb").write(make_rom("n64")[0] + b"\x00")
        with self.assertRaises(PidenError):
            roms.install(odd)
        with self.assertRaises(PidenError):
            roms.install(os.path.join(self.tmp, "missing"))

    def test_over_80mb_refused_without_reading(self):
        from piden import roms
        from piden.errors import PidenError

        p = os.path.join(self.tmp, "huge.z64")
        with open(p, "wb") as f:
            f.write(b"\x80\x37\x12\x40")
            f.truncate(81 * 1024 * 1024)
        with self.assertRaises(PidenError) as c:
            roms.install(p)
        self.assertIn("80 MB", str(c.exception))
        self.assertFalse(os.path.exists(os.path.join(self.data, "roms", "huge.z64")))


class IndexTests(Env):
    def test_identify_uses_cache(self):
        from piden import roms

        raw, be = make_rom("z64")
        self.add_game(sha=sha1(be))
        self.put_rom("any name.z64", raw)
        r = roms.identify_all()
        self.assertEqual([(x["file"], x["game"]) for x in r], [("any name.z64", "sm64")])
        idx = os.path.join(self.data, "roms", ".index")
        self.assertTrue(os.path.exists(idx))
        calls = []
        orig = roms.hash_rom
        roms.hash_rom = lambda *a, **k: calls.append(1) or orig(*a, **k)
        try:
            roms.identify_all()
            self.assertEqual(calls, [])
            roms.identify_all(rescan=True)
            self.assertEqual(len(calls), 1)
        finally:
            roms.hash_rom = orig

    def test_changed_file_is_rehashed(self):
        from piden import roms

        raw, be = make_rom("z64", title="ONE")
        p = self.put_rom("a.z64", raw)
        self.assertEqual(roms.identify_all()[0]["sha1"], sha1(be))
        raw2, be2 = make_rom("z64", title="TWO")
        with open(p, "wb") as f:
            f.write(raw2)
        os.utime(p, ns=(1, 1))
        self.assertEqual(roms.identify_all()[0]["sha1"], sha1(be2))

    def test_ignores_non_roms_dotfiles_and_oversize(self):
        from piden import roms

        self.put_rom("notes.txt", b"hello hello hello" * 10)
        self.put_rom(".hidden.z64", make_rom()[0])
        self.assertEqual(roms.identify_all(), [])

    def test_unknown_label_has_title(self):
        from piden import roms

        self.put_rom("u.z64", make_rom(title="CUSTOM TITLE")[0])
        self.assertEqual(roms.identify_all()[0]["label"], "Unknown N64 ROM: CUSTOM TITLE")

    def test_cli_roms_columns(self):
        raw, be = make_rom("z64")
        self.add_game(sha=sha1(be))
        self.put_rom("a.z64", raw)
        self.assertEqual(self.rows("roms"), [["a.z64", sha1(be), "sm64", "Super Test 64 (USA)"]])
        self.assertEqual(len(self.rows("roms", "rescan")), 1)

    def test_no_roms_dir(self):
        self.assertEqual(self.rows("roms"), [])


class PackageTests(Env):
    def pkg(self, members, name="p.tar.gz"):
        return make_tar(os.path.join(self.tmp, name), members)

    def test_good_package(self):
        from piden import roms

        p = self.pkg([("piden-package.ini", GOOD_INI), ("game.bin", b"BIN"), ("data", None), ("data/x.dat", b"D")])
        r = roms.install(p)
        self.assertEqual((r["kind"], r["game"], r["version"], r["features"]), ("package", "sm64", "1.2.3", ["net", "hd"]))
        d = os.path.join(self.data, "games", "sm64")
        self.assertEqual(open(os.path.join(d, "game.bin"), "rb").read(), b"BIN")
        self.assertTrue(os.access(os.path.join(d, "game.bin"), os.X_OK))
        self.assertEqual(open(os.path.join(d, "features")).read(), "net\nhd\n")
        self.assertEqual(open(os.path.join(d, "data", "x.dat"), "rb").read(), b"D")
        self.assertEqual([n for n in os.listdir(os.path.join(self.data, "games")) if n.startswith(".")], [])

    def test_update_keeps_saves(self):
        from piden import roms

        d = os.path.join(self.data, "games", "sm64")
        self.write(os.path.join(d, "save.eep"), "SAVE")
        roms.install(self.pkg([("piden-package.ini", GOOD_INI), ("game.bin", b"NEW")]))
        self.assertEqual(open(os.path.join(d, "save.eep")).read(), "SAVE")
        self.assertEqual(open(os.path.join(d, "game.bin"), "rb").read(), b"NEW")

    def test_no_features_writes_empty_file(self):
        from piden import roms

        roms.install(self.pkg([("piden-package.ini", b"game = sm64\n")]))
        self.assertEqual(open(os.path.join(self.data, "games", "sm64", "features")).read(), "")

    def expect_refused(self, members, text=None):
        from piden import roms
        from piden.errors import PidenError

        p = self.pkg(members)
        with self.assertRaises(PidenError) as c:
            roms.install(p)
        if text:
            self.assertIn(text, str(c.exception))
        gd = os.path.join(self.data, "games")
        left = [n for n in os.listdir(gd)] if os.path.isdir(gd) else []
        self.assertEqual(left, [], "nothing may be left behind: %s" % left)
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "evil")))

    def test_absolute_path(self):
        self.expect_refused([("piden-package.ini", GOOD_INI), ("/etc/evil", b"x")], "Unsafe")

    def test_dotdot(self):
        self.expect_refused([("piden-package.ini", GOOD_INI), ("../evil", b"x")], "Unsafe")
        self.expect_refused([("piden-package.ini", GOOD_INI), ("a/../../evil", b"x")], "Unsafe")

    def test_symlink(self):
        ti = tarfile.TarInfo("link")
        ti.type = tarfile.SYMTYPE
        ti.linkname = "/etc/passwd"
        self.expect_refused([("piden-package.ini", GOOD_INI), ("link", ti)], "link")

    def test_hardlink(self):
        ti = tarfile.TarInfo("hl")
        ti.type = tarfile.LNKTYPE
        ti.linkname = "piden-package.ini"
        self.expect_refused([("piden-package.ini", GOOD_INI), ("hl", ti)], "link")

    def test_device_and_fifo(self):
        for t in (tarfile.CHRTYPE, tarfile.BLKTYPE, tarfile.FIFOTYPE):
            ti = tarfile.TarInfo("dev")
            ti.type = t
            self.expect_refused([("piden-package.ini", GOOD_INI), ("dev", ti)], "special")

    def test_missing_ini(self):
        self.expect_refused([("game.bin", b"x")], "piden-package.ini")

    def test_ini_not_at_top_level(self):
        self.expect_refused([("sub/piden-package.ini", GOOD_INI)], "piden-package.ini")

    def test_bad_game_id(self):
        for bad in (b"game = ../x\n", b"game = \n", b"game = A B\n", b"features = net\n"):
            self.expect_refused([("piden-package.ini", bad)], "game")

    def test_bad_feature(self):
        self.expect_refused([("piden-package.ini", b"game = sm64\nfeatures = a/b\n")], "feature")

    def test_total_size_limit(self):
        from piden import roms

        old = roms.MAX_PACKAGE_BYTES
        roms.MAX_PACKAGE_BYTES = 1000
        try:
            self.expect_refused([("piden-package.ini", GOOD_INI), ("big", b"x" * 2000)], "600 MB")
        finally:
            roms.MAX_PACKAGE_BYTES = old

    def test_dest_symlink_refused(self):
        from piden import roms
        from piden.errors import PidenError

        os.makedirs(os.path.join(self.data, "games"))
        os.makedirs(os.path.join(self.tmp, "evil"))
        os.symlink(os.path.join(self.tmp, "evil"), os.path.join(self.data, "games", "sm64"))
        with self.assertRaises(PidenError):
            roms.install(self.pkg([("piden-package.ini", GOOD_INI), ("game.bin", b"x")]))
        self.assertEqual(os.listdir(os.path.join(self.tmp, "evil")), [])

    def test_not_a_tar(self):
        from piden import roms
        from piden.errors import PidenError

        p = os.path.join(self.tmp, "bad.tar.gz")
        open(p, "wb").write(b"\x1f\x8bnot really gzip data at all")
        with self.assertRaises(PidenError):
            roms.install(p)

    def test_unknown_file_type(self):
        from piden import roms
        from piden.errors import PidenError

        p = os.path.join(self.tmp, "a.txt")
        open(p, "w").write("hello")
        with self.assertRaises(PidenError):
            roms.install(p)

    def test_cli_install_output(self):
        p = self.pkg([("piden-package.ini", GOOD_INI)])
        self.assertEqual(self.rows("install", p), [["package", "sm64", "1.2.3", "net,hd"]])
        raw, be = make_rom("v64")
        src = os.path.join(self.tmp, "m.v64")
        open(src, "wb").write(raw)
        self.assertEqual(self.rows("install", src)[0][:3], ["rom", "m.z64", "-"])
        code, out, err = self.cli("install", os.path.join(self.tmp, "nope"))
        self.assertEqual(code, 1)
        self.assertEqual(len(err.splitlines()), 1)


if __name__ == "__main__":
    unittest.main()
