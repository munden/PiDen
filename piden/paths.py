"""Directories, run-dir set-up and atomic file writes. Everything is looked up at call time so tests
(and the web server) can change the environment."""

import os

from .errors import PidenError


def home():
    h = os.environ.get("PIDEN_HOME")
    if h:
        return h
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def config_dir():
    c = os.environ.get("PIDEN_CONFIG")
    if c:
        return c
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "piden")


def data_dir():
    d = os.environ.get("PIDEN_DATA")
    if d:
        return d
    base = os.environ.get("XDG_DATA_HOME") or os.path.join(os.path.expanduser("~"), ".local", "share")
    return os.path.join(base, "piden")


def run_dir():
    r = os.environ.get("PIDEN_RUN")
    if r:
        return r
    shm = "/dev/shm" if os.path.isdir("/dev/shm") else "/tmp"
    return "%s/piden-%d" % (shm, os.getuid())


def fake():
    return os.environ.get("PIDEN_FAKE", "") not in ("", "0")


def boot_config():
    p = os.environ.get("PIDEN_BOOT_CONFIG")
    if p:
        return p
    if not os.path.exists("/boot/firmware/config.txt") and os.path.exists("/boot/config.txt"):
        return "/boot/config.txt"
    return "/boot/firmware/config.txt"


def games_dir():
    return os.path.join(home(), "games")


def roms_dir():
    return os.path.join(data_dir(), "roms")


def game_data_dir(game_id):
    return os.path.join(data_dir(), "games", game_id)


def atomic_write(path, data, mode=0o644):
    """Write str/bytes to PATH through a temp file in the same directory and rename."""
    if isinstance(data, str):
        data = data.encode("utf-8")
    d = os.path.dirname(path) or "."
    os.makedirs(d, exist_ok=True)
    tmp = "%s.tmp%d" % (path, os.getpid())
    try:
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, mode)
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(data)
                f.flush()
                os.fsync(f.fileno())
        except BaseException:
            raise
        os.replace(tmp, path)
    except OSError as e:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise PidenError("Cannot write %s: %s" % (path, e.strerror or e))
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def ensure_run():
    """Create PIDEN_RUN (0700, ours) and the /dev/shm/pg-remote-<uid> compatibility symlink."""
    import stat

    run = run_dir()
    uid = os.getuid()
    try:
        st = os.lstat(run)
    except FileNotFoundError:
        try:
            os.makedirs(os.path.dirname(run) or ".", exist_ok=True)
            os.mkdir(run, 0o700)
        except FileExistsError:
            pass
        except OSError as e:
            raise PidenError("Cannot create %s: %s" % (run, e.strerror or e))
        st = os.lstat(run)
    except OSError as e:
        raise PidenError("Cannot use %s: %s" % (run, e.strerror or e))
    if stat.S_ISLNK(st.st_mode) or not stat.S_ISDIR(st.st_mode):
        raise PidenError("%s is not a plain directory; refusing to use it" % run)
    if st.st_uid != uid:
        raise PidenError("%s belongs to another user; refusing to use it" % run)
    if stat.S_IMODE(st.st_mode) != 0o700:
        try:
            os.chmod(run, 0o700)
        except OSError as e:
            raise PidenError("Cannot set permissions on %s: %s" % (run, e.strerror or e))
    _compat_link(run, uid)
    return run


def _compat_link(run, uid):
    import stat

    link = os.environ.get("PIDEN_COMPAT_LINK")
    if link is None:
        link = "/dev/shm/pg-remote-%d" % uid
    if not link or not os.path.isdir(os.path.dirname(link) or "."):
        return
    try:
        st = os.lstat(link)
    except FileNotFoundError:
        st = None
    except OSError:
        return
    if st is not None:
        if st.st_uid != uid:
            return  # not ours: never touch
        try:
            if stat.S_ISLNK(st.st_mode):
                if os.readlink(link) == run:
                    return
                os.unlink(link)
            elif stat.S_ISDIR(st.st_mode):
                os.rmdir(link)  # only an empty directory goes
            else:
                return
        except OSError:
            return
    try:
        os.symlink(run, link)
    except OSError:
        pass
