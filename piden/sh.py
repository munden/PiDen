"""Running external programs. subprocess is imported only here, only when needed."""

import os

from .errors import PidenError, ToolMissing

ROOT_HELPER = "/usr/local/sbin/piden-root"


def env():
    e = dict(os.environ)
    e["LC_ALL"] = "C"
    e["LANG"] = "C"
    return e


def nmcli_cmd():
    return os.environ.get("PIDEN_NMCLI") or "nmcli"


def bluetoothctl_cmd():
    return os.environ.get("PIDEN_BLUETOOTHCTL") or "bluetoothctl"


def root_cmd(*args):
    """Command line for `sudo -n piden-root ARGS` (PIDEN_ROOT_HELPER replaces sudo+helper in tests)."""
    helper = os.environ.get("PIDEN_ROOT_HELPER")
    if helper:
        return [helper] + list(args)
    return ["sudo", "-n", ROOT_HELPER] + list(args)


def run(cmd, input=None, timeout=30, cwd=None, extra_env=None):
    """-> (returncode, stdout, stderr) as text. Raises PidenError on timeout / missing program."""
    import subprocess

    e = env()
    if extra_env:
        e.update(extra_env)
    try:
        p = subprocess.run(
            cmd,
            input=input,
            stdin=None if input is not None else subprocess.DEVNULL,
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            cwd=cwd,
            env=e,
        )
    except FileNotFoundError:
        raise ToolMissing("%s is not installed" % os.path.basename(cmd[0]))
    except subprocess.TimeoutExpired:
        raise PidenError("%s took too long (more than %d s)" % (os.path.basename(cmd[0]), timeout))
    except OSError as ex:
        raise PidenError("Cannot run %s: %s" % (os.path.basename(cmd[0]), ex.strerror or ex))
    return p.returncode, p.stdout, p.stderr


def run_root(args, input=None, timeout=30):
    """Run piden-root ARGS. Returns (rc, out, err); turns sudo refusals into one clear error."""
    rc, out, err = run(root_cmd(*args), input=input, timeout=timeout)
    if rc != 0 and ("password is required" in err or "not allowed" in err or err.startswith("sudo:")):
        raise PidenError(
            "Not allowed to change system settings (the piden-root helper is missing or not authorised)"
        )
    return rc, out, err


def last_line(text):
    lines = [l.strip() for l in text.splitlines() if l.strip()]
    return lines[-1] if lines else ""


def stream(cmd, timeout=600, cwd=None, extra_env=None):
    """Generator over output lines (stdout+stderr merged); `rc = yield from stream(...)` gives the exit code.
    Kills the program after TIMEOUT seconds in total."""
    import select
    import subprocess
    import time

    e = env()
    if extra_env:
        e.update(extra_env)
    try:
        p = subprocess.Popen(
            cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, cwd=cwd, env=e
        )
    except FileNotFoundError:
        raise ToolMissing("%s is not installed" % os.path.basename(cmd[0]))
    except OSError as ex:
        raise PidenError("Cannot run %s: %s" % (os.path.basename(cmd[0]), ex.strerror or ex))
    deadline = time.monotonic() + timeout
    buf = b""
    fd = p.stdout.fileno()
    try:
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                p.kill()
                p.wait()
                raise PidenError("%s took too long (more than %d s)" % (os.path.basename(cmd[0]), timeout))
            r, _, _ = select.select([fd], [], [], min(left, 1.0))
            if r:
                chunk = os.read(fd, 4096)
                if not chunk:
                    break
                buf += chunk.replace(b"\r", b"\n")
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    line = line.decode("utf-8", "replace").rstrip()
                    if line:
                        yield line
        if buf.strip():
            yield buf.decode("utf-8", "replace").rstrip()
        return p.wait()
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()
        p.stdout.close()
