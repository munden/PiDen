# pidenctl and the `piden` Python library

`bin/pidenctl` is an sh wrapper (`PYTHONPATH=<repo> exec python3 -s -m piden "$@"`; it resolves symlinks to
find the repository). Not `-I`: isolated mode ignores `PYTHONPATH`, so the package would not be found.
Every command is a thin wrapper over a function in `piden/`; the web server imports those functions.
The library never prints and never calls `sys.exit`; user-facing failures raise `piden.errors.PidenError`
(`str(e)` is one readable line, also `piden.PidenError`). Standard library only, imports are lazy.

Exit codes: 0 ok, 1 failure (one line on stderr), 2 usage error. `--json` after any command prints the same
data as JSON. Tab-separated output never contains tabs or newlines inside a field. `PIDEN_FAKE=1`: see below.

All functions look up `PIDEN_*` variables at call time. Extra test hooks: `PIDEN_SCREEN=WxH`,
`PIDEN_THERMAL` (temperature file), `PIDEN_BOOT_CONFIG` (config.txt), `PIDEN_NMCLI`, `PIDEN_BLUETOOTHCTL`,
`PIDEN_ROOT_HELPER` (replaces `sudo -n /usr/local/sbin/piden-root`), `PIDEN_COMPAT_LINK` (the
`pg-remote-<uid>` link; empty disables).

## Commands (see ARCHITECTURE.md for the contract; additions marked +)

```
games | game ID | res-list ID | set ID res|filter VALUE | mods ID | mod ID MODID on|off | run ID | build ID
roms [rescan] | install FILE          install prints:  rom<TAB>file<TAB>game-id|-<TAB>label
                                                       package<TAB>game-id<TAB>version<TAB>features(csv)
wifi status|scan|connect SSID [PSK] [--psk-stdin]|forget SSID|radio on|off      net
bt status|devices|scan SECONDS|pair MAC|connect MAC|remove MAC|power on|off
update check                          current<TAB>latest<TAB>available     ("0.1.0 (abc1234)", "def5678", 0|1)
update apply                          progress lines, last "ok" or "failed: ..." (exit 1 on failed)
oc list|set PRESET     sys reboot|poweroff|restart-ui|restart-web(+)|temp|version|info
config get [KEY](+ all keys)|set KEY VALUE     bind list [ID]|set SCOPE ACTION SOURCES...|reset SCOPE
padmap add LINE|list(guid<TAB>name)|remove GUID      web url (prints nothing when there is no address)
```

`sys info` keys: version, model, os, kernel, memory_total, memory_free, throttled (only when `vcgencmd`
works), uptime.

## Python API

Games (`piden.games`)
- `list_games() -> [{id, name, status, detail}]`
- `game_info(id) -> {id, name, status, detail, res, filter, rom, rom_label, rom_sha1, players, description, binary, build, year, upstream, rom_at_runtime}`
- `res_list(id) -> [{value, label, group, current}]`, `set_res(id, value)`, `set_filter(id, "smooth"|"nearest")`
- `list_mods(id) -> [{id, on, available, name, description, requires}]`, `set_mod(id, mod_id, on: bool)`
- `game_env(id) -> {VAR: value}` (what `run` adds to the environment), `run_game(id)` / `build_game(id)` (exec, do not return)
- `game_exists(id) -> bool`, `screen_size() -> (w, h) | None`

Status rules: `unsupported` = `name`/`binary` missing in game.ini or no `run.sh`. With a binary: `need-rom` if
`rom_at_runtime = yes` and no ROM, else `ready`. Without a binary: `need-rom` if (`rom_at_runtime = yes` or
`build` contains `pi`) and no ROM; otherwise `need-build` (detail says: build here / build on a PC with
tools/pc-build.sh / install the package). Per-game state: `PIDEN_CONFIG/games/<id>.ini`, `[game]` (`res`,
`filter`) and `[mods]` (`modid = on|off`). `res` = `native` or `WxH`; `res_default` of game.ini applies until set.
`PIDEN_RES` is empty for native, `PIDEN_FILTER` empty for smooth. Mods that are `on` but unavailable are not exported.

ROMs and packages (`piden.roms`)
- `identify_all(rescan=False) -> [{file, path, sha1, game, label, title, order}]` (cache: `PIDEN_DATA/roms/.index`, key name+size+mtime_ns)
- `install(path) -> {kind: "rom", file, path, sha1, game, label, order, converted}` or
  `{kind: "package", game, version, features, files, bytes, known}`; also `install_rom`, `install_package`
- `detect_order(first4) -> "z64"|"v64"|"n64"|None`, `to_z64(data, order) -> bytes`, `hash_rom(path) -> (sha1, title, order)`

ROMs are stored big-endian; a known game is stored as `<game-id>.z64` (a different ROM that would collide gets
`-<sha1[:8]>`), anything else under a sanitised name. Over 80 MB, under 64 bytes or without a valid magic is refused.
Packages: `.tar.gz` with `piden-package.ini` (`game`, `features`, `version`) at the top level; absolute paths, `..`,
links, devices, more than 600 MB or 20000 entries are refused; files are staged next to the target and merged
into `PIDEN_DATA/games/<id>/` (saves already there are kept; stale files are not deleted); `features` is rewritten.

Config (`piden.config`): `get_all() -> {key: value}`, `get(key)`, `set(key, value) -> stored value`, `validate`, `KEYS`, `defaults()`.
Ranges: `web_port` 1-65535, `home_hold_ms` 300-10000, `web_enabled`/`remote_preview` 0|1, `ui_scale` 0.5-3.0,
`web_pin` empty or up to 16 printable non-space chars, `player_name` stripped, non-ASCII becomes `?`, 15 chars.

Wi-Fi (`piden.wifi`)
- `status() -> {state, ssid, ip, signal|None}`, `scan(rescan="auto") -> [{ssid, signal, security, known, active}]`
- `connect(ssid, psk=None) -> status`, `forget(ssid)`, `radio(on: bool) -> status`; helpers `split_terse`, `parse_scan`
Connect uses `nmcli --ask device wifi connect SSID` with the passphrase written to nmcli's stdin through
`sudo -n piden-root nmcli ...`: never on a command line. A saved network without a new password is brought up with
`connection up uuid`; a new password replaces the saved profile; a failed new profile is deleted again.
Untested on a real NetworkManager 1.52 (see "Not tested on hardware").

Bluetooth (`piden.bt`): `status() -> {powered, discovering, available}`, `devices() -> [{mac, name, paired, connected, kind}]`,
`scan(seconds) -> same shape (unpaired, named, gamepads first)`, `pair(mac)`, `connect(mac)`, `remove(mac)`, `power(on) -> status`,
`info(mac)`. Pairing drives one `bluetoothctl` session (agent NoInputNoOutput, scan on, pair, trust, connect).

System (`piden.system`): `net() -> [(iface, ipv4)]`, `web_url() -> str`, `oc_list() -> [{preset, label, detail, current}]`,
`oc_current() -> "stock"|"mild"|"fast"|"custom"`, `oc_set(preset) -> {preset, reboot_required}`, `sys_temp() -> "48.3"`,
`sys_version() -> {version, commit, text}`, `sys_info() -> [(key, value)]`, `sys_power("reboot"|"poweroff"|"restart-ui"|"restart-web")`.

Update (`piden.update`): `current_version() -> {version, commit, text}`, `check() -> {current, latest, available, current_commit, latest_commit}`,
`apply() -> generator of progress lines` (last line `ok` / `failed: ...`; the generator does not raise for ordinary failures).

Bindings (`piden.bindings`): `effective(scope=None) -> [(action, sources)]`, `set_binding(scope, action, sources) -> stored`, `reset(scope)`,
`DEFAULTS`, `ACTIONS`, `validate_source(src)`, `padmap_list()`, `padmap_add(line) -> {guid, name, replaced}`, `padmap_remove(guid)`.
Sources of every action may be `pad:` or `key:`; an empty value unbinds. The built-in defaults live in `bindings.DEFAULTS`
(the bridge must carry the same table: `bindings.ini` only holds overrides).

Run dir (`piden.paths`): `ensure_run()` creates `PIDEN_RUN` (0700, ours) and the `/dev/shm/pg-remote-<uid>` link; `atomic_write(path, data)`.

## piden-root invocations

`sudo -n /usr/local/sbin/piden-root` followed by: `nmcli --wait 30 [--ask] device wifi connect SSID [hidden yes]`,
`nmcli --wait 30 connection up uuid UUID`, `nmcli connection delete uuid UUID`, `nmcli radio wifi on|off`,
`oc stock|mild|fast`, `reboot`, `poweroff`, `restart-ui`, `restart-web`.

## PIDEN_FAKE=1

wifi, bt, net, update, oc and sys return canned data and change nothing; state is in `PIDEN_RUN/fake-*.json`.
Wi-Fi: connected to the saved "PiDen-Home"; "Neighbour-5G" needs a password (8+ characters, `wrongpass` fails);
"Cafe: Guest" is open. Bluetooth: one paired gamepad, four nearby devices; `bt scan N` sleeps N/4 s.
Update: check says available until apply ran (about 2 s of progress lines).

## Not tested on hardware

Developed in a container without NetworkManager, BlueZ, a radio or a Pi. The parsers are tested against hand-written
samples of the documented formats; the nmcli and bluetoothctl code paths are tested against small stand-in scripts, not
the real programs. `vcgencmd`, the real `/boot/firmware/config.txt`, sudo and `piden-root` were not exercised. Untested on the device.
