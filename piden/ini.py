"""Minimal ini reader and line-preserving writer ("key = value", '#' comments, [sections])."""

import os

from .errors import PidenError
from .paths import atomic_write


def _strip_comment(v):
    for i, ch in enumerate(v):
        if ch == "#" and (i == 0 or v[i - 1] in " \t"):
            return v[:i]
    return v


def _split(line):
    s = line.strip()
    if not s or s[0] in "#;":
        return None
    if "=" not in s:
        return None
    k, v = s.split("=", 1)
    return k.strip(), _strip_comment(v).strip()


def _section(line):
    s = line.strip()
    if len(s) >= 2 and s[0] == "[" and s.endswith("]"):
        return s[1:-1].strip()
    return None


def parse(text):
    """-> {section: {key: value}}; keys before any header live in section ''."""
    out = {"": {}}
    cur = out[""]
    for line in text.splitlines():
        sec = _section(line)
        if sec is not None:
            cur = out.setdefault(sec, {})
            continue
        kv = _split(line)
        if kv:
            cur[kv[0]] = kv[1]
    return out


def read_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except (FileNotFoundError, NotADirectoryError):
        return ""
    except OSError as e:
        raise PidenError("Cannot read %s: %s" % (path, e.strerror or e))


def read(path):
    return parse(read_text(path))


def clean(value):
    value = str(value)
    if "\n" in value or "\r" in value or "\x00" in value:
        raise PidenError("Values cannot contain line breaks")
    return value


def set_values(path, section, updates):
    """Set (or with None remove) keys in SECTION, keeping everything else as it is."""
    lines = read_text(path).splitlines()
    for k, v in updates.items():
        if v is not None:
            clean(v)
        lines = _set_one(lines, section, k, v)
    atomic_write(path, "\n".join(lines) + "\n")


def _range(lines, section):
    start = None
    end = len(lines)
    if section == "":
        start = -1
        for i, line in enumerate(lines):
            if _section(line) is not None:
                end = i
                break
        return start, end
    for i, line in enumerate(lines):
        sec = _section(line)
        if sec is None:
            continue
        if start is None:
            if sec == section:
                start = i
        else:
            end = i
            break
    return start, end


def _set_one(lines, section, key, value):
    start, end = _range(lines, section)
    if start is None:
        if value is None:
            return lines
        if lines and lines[-1].strip():
            lines = lines + [""]
        return lines + ["[%s]" % section, "%s = %s" % (key, value)]
    found = False
    out = lines[: start + 1]
    for line in lines[start + 1 : end]:
        kv = _split(line)
        if kv and kv[0] == key:
            if found or value is None:
                continue
            found = True
            out.append("%s = %s" % (key, value))
        else:
            out.append(line)
    if not found and value is not None:
        while len(out) > start + 1 and not out[-1].strip():
            out.pop()
        out.append("%s = %s" % (key, value))
        if end < len(lines):
            out.append("")
    return out + lines[end:]


def remove_section(path, section):
    lines = read_text(path).splitlines()
    start, end = _range(lines, section)
    if start is None or section == "":
        return False
    new = lines[:start] + lines[end:]
    while new and not new[-1].strip():
        new.pop()
    atomic_write(path, "\n".join(new) + ("\n" if new else ""))
    return True


def exists(path):
    return os.path.exists(path)
