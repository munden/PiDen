import os
import shutil
import subprocess
import time
import unittest

from helpers import Env, script

HAVE_GIT = shutil.which("git") is not None


def git(cwd, *args):
    env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@e", GIT_COMMITTER_NAME="t",
               GIT_COMMITTER_EMAIL="t@e", GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_SYSTEM="/dev/null")
    return subprocess.run(["git", "-C", cwd] + list(args), env=env, check=True, capture_output=True, text=True).stdout.strip()


class ParseTests(Env):
    def test_ls_remote(self):
        from piden.update import parse_ls_remote

        h = "a" * 40
        self.assertEqual(parse_ls_remote("%s\trefs/heads/main\n" % h, "main"), h)
        self.assertEqual(parse_ls_remote("%s\trefs/heads/main\n" % h, "dev"), "")
        self.assertEqual(parse_ls_remote("", "main"), "")


@unittest.skipUnless(HAVE_GIT, "git not installed")
class GitTests(Env):
    def setUp(self):
        super().setUp()
        self.upstream = os.path.join(self.tmp, "upstream.git")
        work = os.path.join(self.tmp, "work")
        subprocess.run(["git", "init", "-q", "--bare", "-b", "main", self.upstream], check=True)
        subprocess.run(["git", "clone", "-q", self.upstream, work], check=True, capture_output=True)
        self.work = work
        self.write(work + "/VERSION", "0.1.0\n")
        self.write(work + "/Makefile", "all:\n\techo built > built.txt\n")
        self.write(work + "/install.sh", "#!/bin/sh\necho post-update \"$@\" > post.txt\n", 0o755)
        self.write(work + "/tracked.txt", "one\n")
        git(work, "add", "-A")
        git(work, "commit", "-q", "-m", "first")
        git(work, "push", "-q", "origin", "HEAD:main")
        # the "device" checkout
        self.dev = os.path.join(self.tmp, "device")
        subprocess.run(["git", "clone", "-q", self.upstream, self.dev], check=True, capture_output=True)
        os.environ["PIDEN_HOME"] = self.dev
        from piden import config

        config.set("update_remote", self.upstream)
        self.helper_log = os.path.join(self.tmp, "h.log")
        os.environ["PIDEN_ROOT_HELPER"] = script(os.path.join(self.tmp, "h"), 'echo "$*" >> %s\n' % self.helper_log)

    def push_new(self):
        self.write(self.work + "/tracked.txt", "two\n")
        git(self.work, "commit", "-q", "-am", "second")
        git(self.work, "push", "-q", "origin", "HEAD:main")
        return git(self.work, "rev-parse", "HEAD")

    def test_check_up_to_date_then_available(self):
        rows = self.rows("update", "check")
        self.assertEqual(rows[0][2], "0")
        head = git(self.dev, "rev-parse", "HEAD")
        self.assertEqual(rows[0][0], "0.1.0 (%s)" % head[:7])
        self.assertEqual(rows[0][1], head[:7])
        new = self.push_new()
        rows = self.rows("update", "check")
        self.assertEqual(rows[0][1:], [new[:7], "1"])

    def test_check_ahead_of_remote_is_not_available(self):
        self.write(self.dev + "/local.txt", "x")
        git(self.dev, "add", "local.txt")
        git(self.dev, "commit", "-q", "-m", "local")
        self.assertEqual(self.rows("update", "check")[0][2], "0")

    def test_check_errors(self):
        from piden import config

        config.set("update_remote", "/nonexistent/repo.git")
        code, out, err = self.cli("update", "check")
        self.assertEqual(code, 1)
        self.assertEqual(len(err.splitlines()), 1)
        config.set("update_remote", self.upstream)
        config.set("update_branch", "nobranch")
        self.assertIn("not found", self.cli("update", "check")[2])

    def test_apply(self):
        new = self.push_new()
        code, out, err = self.cli("update", "apply")
        lines = out.splitlines()
        self.assertEqual((code, lines[-1]), (0, "ok"), out + err)
        self.assertEqual(git(self.dev, "rev-parse", "HEAD"), new)
        self.assertEqual(open(self.dev + "/built.txt").read(), "built\n")
        self.assertEqual(open(self.dev + "/post.txt").read(), "post-update --post-update\n")
        self.assertEqual(open(self.helper_log).read(), "restart-ui\n")
        self.assertFalse(any("stash" in l for l in lines))

    def test_apply_stashes_local_changes_and_says_so(self):
        self.push_new()
        self.write(self.dev + "/tracked.txt", "my local edit\n")
        self.write(self.dev + "/untracked.txt", "keep me\n")
        code, out, err = self.cli("update", "apply")
        self.assertEqual((code, out.splitlines()[-1]), (0, "ok"), out + err)
        self.assertTrue(any("stash" in l for l in out.splitlines()))
        self.assertEqual(open(self.dev + "/tracked.txt").read(), "two\n")
        self.assertEqual(open(self.dev + "/untracked.txt").read(), "keep me\n")
        self.assertIn("piden-update", git(self.dev, "stash", "list"))

    def test_apply_refuses_non_fast_forward(self):
        self.push_new()
        self.write(self.dev + "/other.txt", "x")
        git(self.dev, "add", "other.txt")
        git(self.dev, "commit", "-q", "-m", "diverge")
        mine = git(self.dev, "rev-parse", "HEAD")
        code, out, err = self.cli("update", "apply")
        self.assertEqual(code, 1)
        self.assertTrue(out.splitlines()[-1].startswith("failed: cannot fast-forward"), out)
        self.assertEqual(git(self.dev, "rev-parse", "HEAD"), mine)
        self.assertFalse(os.path.exists(self.helper_log))

    def test_apply_make_failure(self):
        self.write(self.work + "/Makefile", "all:\n\tfalse\n")
        git(self.work, "commit", "-q", "-am", "break")
        git(self.work, "push", "-q", "origin", "HEAD:main")
        code, out, err = self.cli("update", "apply")
        self.assertEqual(code, 1)
        self.assertTrue(out.splitlines()[-1].startswith("failed: make failed"))
        self.assertFalse(os.path.exists(self.helper_log))

    def test_apply_no_network(self):
        from piden import config

        config.set("update_remote", "/nonexistent/repo.git")
        code, out, err = self.cli("update", "apply")
        self.assertEqual(code, 1)
        self.assertTrue(out.splitlines()[-1].startswith("failed: cannot download"))


class NotGitTests(Env):
    def test_not_a_checkout(self):
        code, out, err = self.cli("update", "check")
        self.assertEqual(code, 1)
        self.assertIn("not a git checkout", err)
        code, out, err = self.cli("update", "apply")
        self.assertEqual(code, 1)
        self.assertTrue(out.splitlines()[-1].startswith("failed: this copy of PiDen is not a git checkout"))


class FakeUpdateTests(Env):
    def test_check_apply_check(self):
        self.fake()
        self.assertEqual(self.rows("update", "check"), [["unknown (fake000)", "fake001", "1"]])
        t = time.time()
        code, out, err = self.cli("update", "apply")
        self.assertGreater(time.time() - t, 1.5)
        self.assertLess(time.time() - t, 4)
        lines = out.splitlines()
        self.assertGreaterEqual(len(lines), 4)
        self.assertEqual((code, lines[-1]), (0, "ok"))
        self.assertEqual(self.rows("update", "check")[0][1:], ["fake001", "0"])


if __name__ == "__main__":
    unittest.main()
