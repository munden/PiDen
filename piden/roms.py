"""ROM identification (SHA-1 of the big-endian form), byte-order conversion, ROM and package install."""

import os
import re

from . import ini, paths
from .errors import PidenError

MAX_ROM = 80 * 1024 * 1024
MAX_PACKAGE_BYTES = 600 * 1024 * 1024
MAX_PACKAGE_FILES = 20000
MIN_ROM = 0x40
CHUNK = 1 << 20  # multiple of 4

MAGIC = {
    b"\x80\x37\x12\x40": "z64",
    b"\x37\x80\x40\x12": "v64",
    b"\x40\x12\x37\x80": "n64",
}
GAME_ID_RE = re.compile(r"[a-z0-9][a-z0-9_-]{0,31}")


def detect_order(head):
    """'z64' (big-endian), 'v64' (byte-swapped), 'n64' (little-endian) or None from the first 4 bytes."""
    return MAGIC.get(bytes(head[:4]))


def to_z64(data, order):
    """Convert bytes/bytearray DATA (length a multiple of 2 for v64, of 4 for n64) to big-endian."""
    if order == "z64":
        return bytes(data)
    b = bytearray(data)
    if order == "v64":
        if len(b) % 2:
            raise PidenError("Damaged ROM: size is not a multiple of 2")
        b[0::2], b[1::2] = data[1::2], data[0::2]
    elif order == "n64":
        if len(b) % 4:
            raise PidenError("Damaged ROM: size is not a multiple of 4")
        b[0::4], b[1::4], b[2::4], b[3::4] = data[3::4], data[2::4], data[1::4], data[0::4]
    else:
        raise PidenError("Unknown byte order")
    return bytes(b)


def _check_size(size):
    if size > MAX_ROM:
        raise PidenError("File is larger than 80 MB: not an N64 ROM")
    if size < MIN_ROM:
        raise PidenError("File is too small to be an N64 ROM")


def _title(head):
    raw = head[0x20:0x34]
    return "".join(chr(c) for c in raw if 0x20 <= c <= 0x7E).strip()


def hash_rom(path, order=None):
    """-> (sha1 hex of the .z64 form, internal title, byte order). Streams; never loads the whole file."""
    import hashlib

    size = os.path.getsize(path)
    _check_size(size)
    h = hashlib.sha1()
    title = ""
    with open(path, "rb") as f:
        first = True
        while True:
            chunk = f.read(CHUNK)
            if not chunk:
                break
            if first:
                if order is None:
                    order = detect_order(chunk)
                if order is None:
                    raise PidenError("Not an N64 ROM (unknown header)")
                first = False
                conv = to_z64(chunk, order)
                title = _title(conv)
            else:
                conv = to_z64(chunk, order)
            h.update(conv)
    return h.hexdigest(), title, order


# ---------------------------------------------------------------- known games

def _sha_list(value):
    return [s.lower() for s in re.split(r"[,\s]+", value or "") if re.fullmatch(r"[0-9a-fA-F]{40}", s)]


def known_roms():
    """{sha1: (game_id, rom_label)} from games/*/game.ini."""
    out = {}
    gd = paths.games_dir()
    try:
        names = sorted(os.listdir(gd))
    except OSError:
        return out
    for gid in names:
        p = os.path.join(gd, gid, "game.ini")
        if not os.path.isfile(p):
            continue
        g = ini.read(p).get("", {})
        for s in _sha_list(g.get("rom_sha1", "")):
            out.setdefault(s, (gid, g.get("rom_label", "") or g.get("name", gid)))
    return out


# ---------------------------------------------------------------- index

def _index_path():
    return os.path.join(paths.roms_dir(), ".index")


def _load_index():
    idx = {}
    try:
        with open(_index_path(), "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                p = line.rstrip("\n").split("\t")
                if len(p) == 6:
                    try:
                        idx[p[0]] = (int(p[1]), int(p[2]), p[3], p[4], p[5])
                    except ValueError:
                        pass
    except OSError:
        pass
    return idx


def _save_index(idx):
    lines = ["%s\t%d\t%d\t%s\t%s\t%s" % ((n,) + v) for n, v in sorted(idx.items())]
    try:
        paths.atomic_write(_index_path(), "\n".join(lines) + ("\n" if lines else ""))
    except PidenError:
        pass


def identify_all(rescan=False):
    """-> [{file, path, sha1, game, label, title, order}] for every N64 ROM in PIDEN_DATA/roms.
    Hashes are cached by (name, size, mtime_ns) in roms/.index."""
    d = paths.roms_dir()
    try:
        entries = sorted(os.scandir(d), key=lambda e: e.name)
    except OSError:
        return []
    old = {} if rescan else _load_index()
    new = {}
    known = known_roms()
    out = []
    for e in entries:
        name = e.name
        if name.startswith(".") or "\t" in name or "\n" in name:
            continue
        try:
            if not e.is_file(follow_symlinks=False):
                continue
            st = e.stat(follow_symlinks=False)
        except OSError:
            continue
        if st.st_size > MAX_ROM or st.st_size < MIN_ROM:
            continue
        c = old.get(name)
        if c and c[0] == st.st_size and c[1] == st.st_mtime_ns:
            rec = c
        else:
            try:
                with open(e.path, "rb") as f:
                    order = detect_order(f.read(4))
                if order is None:
                    rec = (st.st_size, st.st_mtime_ns, "-", "-", "")
                else:
                    sha, title, order = hash_rom(e.path, order)
                    rec = (st.st_size, st.st_mtime_ns, order, sha, title)
            except (OSError, PidenError):
                continue
        new[name] = rec
        if rec[2] == "-":
            continue
        sha = rec[3]
        gid, label = known.get(sha, ("-", ""))
        if gid == "-":
            label = "Unknown N64 ROM" + (": %s" % rec[4] if rec[4] else "")
        out.append(
            {
                "file": name,
                "path": e.path,
                "sha1": sha,
                "game": gid,
                "label": label,
                "title": rec[4],
                "order": rec[2],
            }
        )
    if new != old and (new or old):
        _save_index({k: v for k, v in new.items()})
    return out


def find_rom(shas, roms=None):
    """First ROM whose sha1 is in SHAS (list). -> dict from identify_all() or None."""
    if not shas:
        return None
    for r in roms if roms is not None else identify_all():
        if r["sha1"] in shas:
            return r
    return None


# ---------------------------------------------------------------- install

def sanitise_name(name):
    base = os.path.basename(name)
    stem = os.path.splitext(base)[0]
    stem = re.sub(r"[^A-Za-z0-9._ -]", "_", stem).strip(" .")
    stem = re.sub(r"\s+", " ", stem)[:64].strip(" .")
    return stem or "rom"


def install_rom(src):
    """Convert SRC to big-endian and store it in roms/. -> dict(kind='rom', file, path, sha1, game, label,
    order, converted)."""
    try:
        size = os.path.getsize(src)
        with open(src, "rb") as f:
            head = f.read(4)
    except OSError as e:
        raise PidenError("Cannot read %s: %s" % (src, e.strerror or e))
    _check_size(size)
    order = detect_order(head)
    if order is None:
        raise PidenError("Not an N64 ROM: unknown header (expected a .z64, .v64 or .n64 file)")
    if order == "v64" and size % 2 or order == "n64" and size % 4:
        raise PidenError("Damaged ROM: the file size does not fit its byte order")
    import hashlib

    rd = paths.roms_dir()
    os.makedirs(rd, exist_ok=True)
    tmp = os.path.join(rd, ".install-%d.tmp" % os.getpid())
    h = hashlib.sha1()
    title = ""
    try:
        with open(src, "rb") as f, open(tmp, "wb") as o:
            first = True
            while True:
                chunk = f.read(CHUNK)
                if not chunk:
                    break
                conv = to_z64(chunk, order)
                if first:
                    title = _title(conv)
                    first = False
                h.update(conv)
                o.write(conv)
        sha = h.hexdigest()
        known = known_roms()
        gid, label = known.get(sha, ("-", ""))
        if gid != "-":
            stem = gid
        else:
            stem = sanitise_name(src)
            label = "Unknown N64 ROM" + (": %s" % title if title else "")
        dest = os.path.join(rd, stem + ".z64")
        if os.path.lexists(dest):
            try:
                same = hash_rom(dest)[0] == sha
            except (OSError, PidenError):
                same = False
            if not same:
                dest = os.path.join(rd, "%s-%s.z64" % (stem, sha[:8]))
        os.replace(tmp, dest)
    except OSError as e:
        raise PidenError("Cannot store the ROM: %s" % (e.strerror or e))
    finally:
        try:
            os.unlink(tmp)
        except OSError:
            pass
    identify_all()
    return {
        "kind": "rom",
        "file": os.path.basename(dest),
        "path": dest,
        "sha1": sha,
        "game": gid,
        "label": label,
        "order": order,
        "converted": order != "z64",
    }


def _safe_member_name(name):
    n = name.replace("\\", "/") if "\\" in name else name
    if "\\" in name or "\x00" in name:
        return None
    while n.startswith("./"):
        n = n[2:]
    n = n.rstrip("/")
    if not n or n == "." or n.startswith("/") or re.match(r"^[A-Za-z]:", n):
        return None
    parts = n.split("/")
    if any(p in ("", "..") for p in parts):
        return None
    return "/".join(parts)


def _read_package_ini(text):
    d = ini.parse(text).get("", {})
    gid = d.get("game", "").strip()
    if not GAME_ID_RE.fullmatch(gid):
        raise PidenError("Package has no valid 'game = <id>' in piden-package.ini")
    feats = []
    for w in re.split(r"[,\s]+", d.get("features", "")):
        if not w:
            continue
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", w):
            raise PidenError("Package lists an invalid feature name")
        if w not in feats:
            feats.append(w)
    version = "".join(c for c in d.get("version", "") if " " <= c <= "~")[:40].strip()
    return gid, feats, version


def install_package(src):
    """Safely unpack a game package (.tar.gz with piden-package.ini) into PIDEN_DATA/games/<id>/.
    -> dict(kind='package', game, version, features, files, bytes, known)."""
    import shutil
    import tarfile

    gd = os.path.join(paths.data_dir(), "games")
    os.makedirs(gd, exist_ok=True)
    stage = None
    import tempfile

    try:
        stage = tempfile.mkdtemp(prefix=".incoming-", dir=gd)
        total = 0
        count = 0
        kw = {"filter": "data"} if hasattr(tarfile, "data_filter") else {}
        try:
            tf = tarfile.open(src, "r:gz")
        except (tarfile.TarError, OSError, EOFError) as e:
            raise PidenError("Cannot open the package: %s" % e)
        with tf:
            try:
                for m in tf:
                    name = _safe_member_name(m.name)
                    if name is None:
                        raise PidenError("Unsafe path in package: %r" % m.name[:60])
                    if m.issym() or m.islnk():
                        raise PidenError("Package contains a link (%s): refused" % name)
                    if not (m.isreg() or m.isdir()):
                        raise PidenError("Package contains a special file (%s): refused" % name)
                    count += 1
                    if count > MAX_PACKAGE_FILES:
                        raise PidenError("Package has too many files")
                    if m.isreg():
                        total += m.size
                        if total > MAX_PACKAGE_BYTES:
                            raise PidenError("Package is larger than 600 MB when unpacked: refused")
                    m.name = name
                    tf.extract(m, stage, **kw)
            except (tarfile.TarError, EOFError, OSError) as e:
                if isinstance(e, PidenError):
                    raise
                raise PidenError("Damaged package: %s" % e)
        ip = os.path.join(stage, "piden-package.ini")
        if not os.path.isfile(ip) or os.path.islink(ip):
            raise PidenError("Not a PiDen package: piden-package.ini is missing at the top level")
        gid, feats, version = _read_package_ini(ini.read_text(ip))
        dest = os.path.join(gd, gid)
        if os.path.islink(dest) or (os.path.exists(dest) and not os.path.isdir(dest)):
            raise PidenError("Cannot install: %s is not a plain directory" % dest)
        os.makedirs(dest, exist_ok=True)
        _merge(stage, dest)
        paths.atomic_write(os.path.join(dest, "features"), "".join(f + "\n" for f in feats))
    finally:
        if stage:
            shutil.rmtree(stage, ignore_errors=True)
    return {
        "kind": "package",
        "game": gid,
        "version": version,
        "features": feats,
        "files": count,
        "bytes": total,
        "known": os.path.isfile(os.path.join(paths.games_dir(), gid, "game.ini")),
    }


def _merge(stage, dest):
    for root, dirs, files in os.walk(stage):
        rel = os.path.relpath(root, stage)
        target = dest if rel == "." else os.path.join(dest, rel)
        if os.path.islink(target) or (os.path.exists(target) and not os.path.isdir(target)):
            raise PidenError("Cannot install over %s" % target)
        os.makedirs(target, exist_ok=True)
        for f in files:
            t = os.path.join(target, f)
            if os.path.isdir(t) and not os.path.islink(t):
                raise PidenError("Cannot install over directory %s" % t)
            os.replace(os.path.join(root, f), t)


def install(src):
    """Install a ROM or a game package, decided by content. -> dict with 'kind' 'rom' | 'package'."""
    try:
        with open(src, "rb") as f:
            head = f.read(4)
    except OSError as e:
        raise PidenError("Cannot read %s: %s" % (src, e.strerror or e))
    if not os.path.isfile(src):
        raise PidenError("%s is not a file" % src)
    if head[:2] == b"\x1f\x8b":
        return install_package(src)
    if detect_order(head):
        return install_rom(src)
    raise PidenError("Not an N64 ROM and not a PiDen package (.tar.gz)")
