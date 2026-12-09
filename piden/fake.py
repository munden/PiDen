"""PIDEN_FAKE=1 support: small JSON state files in PIDEN_RUN (fake-<name>.json)."""

import os

from . import paths


def _p(name):
    return os.path.join(paths.run_dir(), "fake-%s.json" % name)


def load(name, default):
    import copy
    import json

    default = copy.deepcopy(default)
    try:
        with open(_p(name), "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict):
            merged = dict(default)
            merged.update(data)
            return merged
    except (OSError, ValueError):
        pass
    return default


def save(name, data):
    import json

    os.makedirs(paths.run_dir(), mode=0o700, exist_ok=True)
    paths.atomic_write(_p(name), json.dumps(data), mode=0o600)
