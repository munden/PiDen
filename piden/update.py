"""Version, update check and update apply (git fetch + fast-forward, make, install.sh --post-update)."""

import os
import re

from . import config, fake, paths, sh
from .errors import PidenError, ToolMissing

GIT_ENV = {"GIT_TERMINAL_PROMPT": "0", "GIT_ASKPASS": "true", "SSH_ASKPASS": "true"}


def _git_dir(root):
    g = os.path.join(root, ".git")
    return g if os.path.isdir(g) else None


def is_git_checkout():
    return os.path.exists(os.path.join(paths.home(), ".git"))


def current_commit():
    """Full commit hash of HEAD of the checkout, or ''. Reads .git directly (no process) when it can."""
    root = paths.home()
    g = _git_dir(root)
    if g:
        try:
            with open(os.path.join(g, "HEAD")) as f:
                head = f.read().strip()
            if re.fullmatch(r"[0-9a-f]{40}", head):
                return head
            if head.startswith("ref: "):
                ref = head[5:].strip()
                try:
                    with open(os.path.join(g, ref)) as f:
                        v = f.read().strip()
                    if re.fullmatch(r"[0-9a-f]{40}", v):
                        return v
                except OSError:
                    with open(os.path.join(g, "packed-refs")) as f:
                        for line in f:
                            p = line.split()
                            if len(p) == 2 and p[1] == ref and re.fullmatch(r"[0-9a-f]{40}", p[0]):
                                return p[0]
        except OSError:
            pass
    if os.path.exists(os.path.join(root, ".git")):
        try:
            rc, out, err = sh.run(["git", "-C", root, "rev-parse", "HEAD"], timeout=10, extra_env=GIT_ENV)
            if rc == 0 and re.fullmatch(r"[0-9a-f]{40}", out.strip()):
                return out.strip()
        except PidenError:
            pass
    return ""


def current_version():
    """-> {version, commit, text}: VERSION file + short commit, e.g. '0.1.0 (abc1234)'."""
    try:
        with open(os.path.join(paths.home(), "VERSION"), "r") as f:
            v = f.read().strip().splitlines()[0].strip()
    except (OSError, IndexError):
        v = "unknown"
    if paths.fake():
        commit = fake.load("update", {"commit": "fake000"})["commit"]
    else:
        commit = current_commit()[:7]
    return {"version": v, "commit": commit, "text": "%s (%s)" % (v, commit) if commit else v}


def parse_ls_remote(text, branch):
    """`git ls-remote REMOTE refs/heads/BRANCH` output -> full commit hash or ''."""
    for line in text.splitlines():
        p = line.split()
        if len(p) == 2 and p[1] == "refs/heads/" + branch and re.fullmatch(r"[0-9a-f]{40}", p[0]):
            return p[0]
    return ""


def _remote():
    cfg = config.get_all()
    return cfg["update_remote"], cfg["update_branch"]


def _git(args, timeout=30):
    return sh.run(["git", "-C", paths.home()] + args, timeout=timeout, extra_env=GIT_ENV)


def check():
    """-> {current, latest, available, current_commit, latest_commit}. current = '0.1.0 (abc1234)',
    latest = short commit of the remote branch."""
    cur = current_version()
    if paths.fake():
        st = fake.load("update", {"commit": "fake000", "applied": False})
        latest = "fake001"
        return {
            "current": cur["text"],
            "latest": latest,
            "available": st["commit"] != latest,
            "current_commit": st["commit"],
            "latest_commit": latest,
        }
    if not is_git_checkout():
        raise PidenError("This copy of PiDen is not a git checkout, so it cannot update itself")
    remote, branch = _remote()
    try:
        rc, out, err = _git(["ls-remote", "--", remote, "refs/heads/" + branch], timeout=25)
    except ToolMissing:
        raise PidenError("git is not installed")
    if rc != 0:
        raise PidenError("Cannot reach %s (no network?)" % remote)
    latest = parse_ls_remote(out, branch)
    if not latest:
        raise PidenError("Branch '%s' not found on %s" % (branch, remote))
    mine = current_commit()
    available = latest != mine
    if available and mine:
        # the remote commit is already part of our history (we are ahead): nothing to update
        rc1, _, _ = _git(["cat-file", "-e", latest + "^{commit}"], timeout=10)
        if rc1 == 0:
            rc2, _, _ = _git(["merge-base", "--is-ancestor", latest, mine], timeout=10)
            if rc2 == 0:
                available = False
    return {
        "current": cur["text"],
        "latest": latest[:7],
        "available": available,
        "current_commit": mine,
        "latest_commit": latest,
    }


def apply():
    """Generator of progress lines; the last one is 'ok' or 'failed: <reason>'. Does not raise for
    ordinary failures. Nothing is changed in PIDEN_CONFIG / PIDEN_DATA."""
    try:
        yield from _apply()
    except PidenError as e:
        yield "failed: %s" % e.message


def _apply():
    import time

    if paths.fake():
        st = fake.load("update", {"commit": "fake000", "applied": False})
        for line in ("Checking for updates", "Downloading the new version", "Fast-forwarding to fake001",
                     "Building (make)", "Running install.sh --post-update", "Restarting the menu"):
            yield line
            time.sleep(0.35)
        st["commit"] = "fake001"
        st["applied"] = True
        fake.save("update", st)
        yield "ok"
        return
    root = paths.home()
    if not is_git_checkout():
        yield "failed: this copy of PiDen is not a git checkout, so it cannot update itself"
        return
    lock = None
    try:
        import fcntl

        os.makedirs(paths.run_dir(), mode=0o700, exist_ok=True)
        lock = open(os.path.join(paths.run_dir(), "update.lock"), "w")
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            yield "failed: an update is already running"
            return
        remote, branch = _remote()
        yield "Checking %s (branch %s)" % (remote, branch)
        rc, out, err = _git(["status", "--porcelain", "--untracked-files=no"], timeout=30)
        if rc != 0:
            yield "failed: git cannot read this checkout: %s" % (sh.last_line(err) or "error")
            return
        if out.strip():
            yield "You have local changes to program files. They are being stashed aside (git stash), not merged."
            rc, out, err = _git(["stash", "push", "-m", "piden-update %s" % time.strftime("%Y-%m-%d %H:%M:%S")], timeout=60)
            if rc != 0:
                yield "failed: could not stash local changes: %s" % (sh.last_line(err or out) or "error")
                return
            yield "Local changes saved; see 'git stash list' in %s" % root
        yield "Downloading"
        rc = yield from _stream_git(["fetch", "--", remote, branch], 300)
        if rc != 0:
            yield "failed: cannot download from %s (no network?)" % remote
            return
        yield "Fast-forwarding"
        rc, out, err = _git(["merge", "--ff-only", "FETCH_HEAD"], timeout=120)
        if rc != 0:
            yield "failed: cannot fast-forward (this copy has its own commits): %s" % (sh.last_line(err or out) or "merge refused")
            return
        for line in out.splitlines()[-3:]:
            if line.strip():
                yield line.strip()
        if os.path.exists(os.path.join(root, "Makefile")):
            yield "Building (make)"
            rc = yield from sh.stream(["make", "-C", root], timeout=1800, extra_env=GIT_ENV)
            if rc != 0:
                yield "failed: make failed (the new files are in place; run make in %s to see why)" % root
                return
        inst = os.path.join(root, "install.sh")
        if os.path.exists(inst):
            yield "Running install.sh --post-update"
            cmd = [inst, "--post-update"] if os.access(inst, os.X_OK) else ["bash", inst, "--post-update"]
            rc = yield from sh.stream(cmd, timeout=900, cwd=root)
            if rc != 0:
                yield "failed: install.sh --post-update failed"
                return
        yield "Restarting the menu"
        rc, out, err = sh.run_root(["restart-ui"], timeout=30)
        if rc != 0:
            yield "failed: could not restart the menu: %s" % (sh.last_line(err or out) or "error")
            return
        yield "ok"
    finally:
        if lock:
            lock.close()


def _stream_git(args, timeout):
    rc = yield from sh.stream(["git", "-C", paths.home()] + args, timeout=timeout, extra_env=GIT_ENV)
    return rc
