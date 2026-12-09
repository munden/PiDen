# PiDen architecture

PiDen is a console-style front end for **native builds** (decompilation ports and static recompilations) of
Nintendo 64 games on a **Raspberry Pi Zero 2 W** running **Raspberry Pi OS / Debian Trixie, 64-bit**.
It is not an emulator. Everything renders through **OpenGL ES 2.0** (VideoCore IV, Mesa vc4) on KMS/DRM,
with no desktop.

Hard rules:

- **No ROMs, and nothing made from a ROM, is ever stored in this repository or in anything it downloads.**
  The owner supplies ROMs. Game programs that embed ROM data are built by the owner from their own ROM.
- Target is 4 x Cortex-A53, 512 MB RAM, GLES 2.0 only. Every component must be frugal.
- Everything must be usable with only a game controller. A keyboard and the web remote are extras.

This document is the contract between the components. If you change an interface, change it here too.

## Components

| Path | What | Language |
|---|---|---|
| `src/ui/` | `bin/piden-ui`: the on-screen menu. Owns the display when no game runs; starts games and brings the player back. | C11, SDL2, SDL2_ttf, SDL2_image |
| `piden/` | `pidenctl`: all logic that is not drawing (game registry, ROM identification, settings, Wi-Fi, Bluetooth, update, overclock, bindings). Also `piden.web`, the web remote server. | Python 3 standard library only (3.11+; Trixie has 3.13) |
| `web/` | Static files of the web remote page (one HTML, one JS, one CSS; no frameworks, no CDN). | |
| `bridge/` | `piden_bridge.c/.h`: one C file a game port links to behave like a PiDen game (controllers, bindings, leave combo, web remote, render size). | C99 + SDL2 |
| `games/<id>/` | One folder per game: `game.ini`, `mods.ini`, `run.sh`, `build.sh`, `cover.png`. No game code. | POSIX sh |
| `system/` | systemd units, the root helper, sudoers file, udev rules. | |
| `server/pi-lobby/` | The lobby / relay server that runs on `pi.munden.org:27007`. | C |
| `install.sh` | One-shot installer / repair for the Pi. Idempotent. | bash |
| `tools/` | Developer and PC-side scripts (cross builds, packaging, test harness). | |

`bin/pidenctl` is a tiny sh wrapper: `exec python3 -s -m piden "$@"` with `PYTHONPATH` set to the repository root
(not `-I`: isolated mode ignores `PYTHONPATH`).

## Directories at run time

| Variable | Default | Contents |
|---|---|---|
| `PIDEN_HOME` | the repository checkout, `~/PiDen` | this repository |
| `PIDEN_CONFIG` | `${XDG_CONFIG_HOME:-~/.config}/piden` | `piden.ini`, `bindings.ini`, `gamecontrollerdb.txt`, `games/<id>.ini` |
| `PIDEN_DATA` | `${XDG_DATA_HOME:-~/.local/share}/piden` | `roms/`, `games/<id>/` (program, saves, prepared files, `run.log`), `logs/` |
| `PIDEN_RUN` | `/dev/shm/piden-<uid>` (mode 0700) | `in` (fifo), `info`, `frame.bmp`, `state`, `ui.pid`. `/dev/shm/pg-remote-<uid>` is a symlink to it, for ports built against the older bridge. |

All four can be overridden through the environment (tests do).

## pidenctl

Machine output is **tab-separated lines, UTF-8, no header**, exit code 0 on success. On failure: exit code
non-zero and one human-readable line on stderr. `--json` after the command gives the same data as JSON
(the web server uses the Python functions directly). Text fields never contain tabs or newlines.

```
pidenctl games                      id \t name \t status \t detail
                                    status: ready | need-rom | need-build | unsupported
                                    detail: short text for the player ("Copy your ROM: Super Mario 64 (USA)")
pidenctl game ID                    key \t value   (name, status, detail, res, filter, rom, rom_label,
                                    rom_sha1, players, description, binary, build)
pidenctl res-list ID                value \t label \t group \t current(0|1)
                                    group: native | 16:9 | 4:3
pidenctl set ID res VALUE           VALUE from res-list
pidenctl set ID filter smooth|nearest
pidenctl mods ID                    modid \t on|off \t available(0|1) \t name \t description
pidenctl mod ID MODID on|off
pidenctl run ID                     execs games/ID/run.sh with the environment below. Does not return
                                    until the game ends. Exit code = the game's.
pidenctl build ID                   on-device build (where the game supports it); progress lines on stdout
pidenctl roms                       file \t sha1 \t game-id-or-"-" \t label
pidenctl roms rescan                identify everything in PIDEN_DATA/roms again
pidenctl install FILE               a ROM (.z64 .n64 .v64, any byte order: stored as big-endian .z64) or a
                                    game package (.tar.gz made by tools/pc-build.sh). Prints what it was.

pidenctl wifi status                state \t ssid \t ip \t signal        state: connected|disconnected|off|unavailable
pidenctl wifi scan                  ssid \t signal(0-100) \t security("open"|"wpa"|...) \t known(0|1) \t active(0|1)
pidenctl wifi connect SSID [PSK]    PSK may also come on stdin with --psk-stdin
pidenctl wifi forget SSID
pidenctl wifi radio on|off
pidenctl net                        iface \t ipv4            (every interface that has an address, not lo)
pidenctl bt status                  powered(0|1) \t discovering(0|1)
pidenctl bt devices                 mac \t name \t paired(0|1) \t connected(0|1) \t kind  (kind: gamepad|audio|other)
pidenctl bt scan SECONDS            scans, then prints like `bt devices` for unpaired devices seen
pidenctl bt pair MAC                pair + trust + connect
pidenctl bt connect MAC | bt remove MAC | bt power on|off
pidenctl update check               current \t latest \t available(0|1)
pidenctl update apply               progress lines; last line "ok" or "failed: ..."
pidenctl oc list                    preset \t label \t detail \t current(0|1)
pidenctl oc set PRESET              takes effect after a reboot
pidenctl sys reboot|poweroff|restart-ui|temp|version|info
pidenctl config get KEY | config set KEY VALUE        piden.ini, section [piden]
pidenctl bind list [ID]             action \t sources   (effective bindings; ID = per-game overrides)
pidenctl bind set SCOPE ACTION SOURCES | bind reset SCOPE       SCOPE = default | a game id
pidenctl padmap add "SDL mapping string" | padmap list | padmap remove GUID
pidenctl web url                    the address to type into a browser, or empty
```

With `PIDEN_FAKE=1` every command that touches hardware or the network (wifi, bt, net, update, oc, sys)
returns plausible canned data and changes nothing, so the UI and the web page can be developed and tested
on a PC. Game and ROM commands behave normally under `PIDEN_FAKE`.

Privileged work goes through one root helper, `/usr/local/sbin/piden-root` (installed from
`system/piden-root`, callable with `sudo -n` by the PiDen user through `/etc/sudoers.d/piden`):
`piden-root nmcli ARGS...`, `piden-root oc PRESET`, `piden-root reboot`, `piden-root poweroff`,
`piden-root restart-ui`, `piden-root restart-web`. Nothing else runs as root.

### piden.ini keys (`[piden]`)

`player_name` (default: hostname, max 15 chars), `update_branch` (default `main`), `update_remote`
(default `https://github.com/munden/PiDen.git`), `web_enabled` (1), `web_port` (80, falls back to 8080),
`web_pin` (empty = no PIN), `home_hold_ms` (1500), `home_combo` (`guide` and `start+back` both active by
default; value is a comma list from `guide`, `start+back`, `l+r+start`), `ui_scale`, `remote_preview` (1).

## Games

`games/<id>/game.ini` (flat `key = value`, `#` comments):

```
id = sm64
name = Super Mario 64
year = 1996
players = 1
order = 1                  # optional: position on the home screen (lowest first)
description = One or two sentences.
rom_label = Super Mario 64 (USA)
rom_sha1 = 9bef1128717f958171a4afac3ed78ee2bb4e86ce      # comma list allowed
rom_at_runtime = no        # yes: the program reads the ROM each start. no: the ROM is only needed to build.
binary = sm64.us.arm64     # relative to PIDEN_DATA/games/<id>/
build = pc,pi              # where build.sh can run: pc (x86_64 cross build), pi (on the device), or none
res_default = 854x480
upstream = https://github.com/sm64pc/sm64ex
```

Status: `ready` = the binary exists (and, with `rom_at_runtime = yes`, the ROM is in `roms/`);
`need-rom` = no matching ROM found and one is needed for the next step; `need-build` = ROM present (or not
needed) but no binary.

`games/<id>/mods.ini`, one section per modification:

```
[online]
name = Online lobby
description = Play deathmatch against other PiDen owners through pi.munden.org.
default = off
env = GE_NET_HOST=pi.munden.org GE_NET_PORT=27007      # optional: exported when on
args = --some-flag                                      # optional: appended to PIDEN_ARGS when on
requires = net                                          # optional: a word that must be listed in
                                                        # PIDEN_DATA/games/<id>/features (written by the build)
```

A mod is "available" when it has no `requires` or the feature is present. Per-game state (res, filter, mods)
is stored in `PIDEN_CONFIG/games/<id>.ini`.

### Environment given to `games/<id>/run.sh` by `pidenctl run`

```
PIDEN_HOME PIDEN_CONFIG PIDEN_DATA PIDEN_RUN
PIDEN_GAME=<id>            PIDEN_GAME_DIR=$PIDEN_DATA/games/<id>     (created)
PIDEN_ROM=<path or empty>  the identified ROM for this game
PIDEN_BIN=$PIDEN_GAME_DIR/<binary>
PIDEN_RES=<empty | WxH>    empty = the screen's own size
PIDEN_FILTER=<empty | nearest>
PIDEN_MODS=<comma list of enabled mod ids>    and PIDEN_MOD_<ID_UPPERCASE>=1 for each
PIDEN_ARGS=<args of enabled mods>
PIDEN_PLAYER_NAME
PIDEN_BINDINGS=$PIDEN_CONFIG/bindings.ini
PIDEN_HOME_HOLD_MS  PIDEN_HOME_COMBO
PG_REMOTE=1  PG_RENDER_RES=$PIDEN_RES  PG_RENDER_FILTER=$PIDEN_FILTER      (older bridge names)
SDL_GAMECONTROLLERCONFIG_FILE=$PIDEN_CONFIG/gamecontrollerdb.txt (when it exists)
SDL_VIDEODRIVER=kmsdrm     (only when neither DISPLAY nor WAYLAND_DISPLAY is set)
```

`run.sh` is POSIX sh, must `exec` the game, send its output to `$PIDEN_GAME_DIR/run.log` (previous run kept as
`run.log.1`), and exit non-zero with one line on stderr when something is missing.

### Render sizes

`res-list` offers, for every game: `native` (the screen's own size); **16:9**: `1280x720`, `960x540`,
`854x480`, `640x360`, `426x240`; **4:3**: `960x720`, `640x480`, `480x360`, `320x240`. Sizes taller than the
screen are left out. The game draws into an off-screen target of exactly that size and scales it up as far as
it fits, centred, black bars where the shape differs. `filter = nearest` gives hard pixels.

## The UI and a running game

- `piden-ui` writes its pid to `PIDEN_RUN/ui.pid` and `PIDEN_RUN/state` (`menu\n` or `game <id> <pid>\n`).
- To start a game it shuts down its SDL video, audio and controller subsystems (KMS/DRM allows one master),
  forks `pidenctl run ID` in its own process group and waits. When the child ends it re-initialises SDL
  and returns to the game's page. If the game ran for under 3 s with a non-zero exit it shows the last lines
  of `run.log`.
- **Always back to the menu.** While a game runs the UI itself watches every `/dev/input/event*` gamepad and
  keyboard with plain evdev reads (no grab): `BTN_MODE` (Guide / PS / Xbox button) held for `home_hold_ms`,
  or `BTN_START` + `BTN_SELECT` held together that long, or `KEY_ESC` held that long, or `SIGUSR1` received:
  it sends SIGTERM to the game's process group, and SIGKILL 1.5 s later if it is still alive. This does not
  depend on the game co-operating. Ports that link the bridge also leave by themselves on the same combo and
  save first; the UI's watcher is the guarantee.
- In the menu the same long press returns to the home screen from anywhere.

## Remote channel (`PIDEN_RUN`)

Whoever owns the screen (the UI, or a game that links the bridge) reads text lines from the fifo `in`
(opened `O_RDWR|O_NONBLOCK`), and writes its id to `info` (`menu` for the UI, the game id for a game;
removed on exit). Lines:

```
p N lx ly rx ry lt rt HELD    virtual controller N (0..3): six axes -1..1 (triggers 0..1), HELD = bit mask
P N                            virtual controller N released / gone
q                              leave (a game: clean exit. the UI: go to the home screen)
s W                            write a preview picture W pixels wide (320|480|640|960) to frame.bmp
                               (24-bit BMP, written to a temp name then renamed)
d F x y | m F x y | u F        finger F down / move / up, canvas 960x540 (kept for compatibility; optional)
launch ID                      UI only: start that game as if chosen on screen
goto SCREEN                    UI only: home | settings
reload                         UI only: settings or game list changed, read them again
```

HELD bits: A=1 B=2 X=4 Y=8 LB=16 RB=32 BACK=64 START=128 UP=256 DOWN=512 LEFT=1024 RIGHT=2048 LSTICK=4096
RSTICK=8192 GUIDE=16384. (Xbox layout names: A is the bottom face button.)

## Web remote (`python3 -s -m piden.web`)

Standard-library `ThreadingHTTPServer`. Serves `web/` and a JSON API under `/api/`. The page lets a phone or
PC on the same network: see what is running, use an on-screen N64-style controller (and a hardware gamepad
attached to the PC through the browser Gamepad API), see a preview of the screen, go back to the menu, start a
game, change a game's render size and mods, upload a ROM or a game package, manage Wi-Fi and Bluetooth, run
the update, reboot. No login by default (home network); with `web_pin` set every request needs the PIN
(cookie). It refuses requests whose `Host` header is not an IP address or `*.local`/`localhost`, and POSTs
whose `Origin` does not match the `Host` (DNS-rebinding / cross-site protection).

## Bindings

`PIDEN_CONFIG/bindings.ini`. Sections: `[default]`, then one per game id that overrides single actions.

```
[default]
a = pad:a
b = pad:x, pad:b
z = pad:lefttrigger, pad:leftshoulder
l = pad:back
r = pad:righttrigger, pad:rightshoulder
start = pad:start
dup = pad:dpup            ddown = pad:dpdown      dleft = pad:dpleft     dright = pad:dpright
cup = pad:-righty         cdown = pad:+righty     cleft = pad:-rightx    cright = pad:+rightx, pad:y
stick_x = pad:leftx       stick_y = pad:lefty
deadzone = 12             # percent
key.a = key:X  key.b = key:C  key.z = key:Z  key.start = key:Return  key.stick_up = key:Up ... (keyboard)
```

Sources: `pad:<SDL game-controller button or axis name>` (axes take `+`/`-` when used as a button; trigger
axes count as pressed above 30 %), `key:<SDL key name>`. Every connected pad uses the same bindings; pad
number = player number in connection order. Controllers SDL does not know are taught on the UI's
"Map a controller" screen, which appends an SDL mapping line to `PIDEN_CONFIG/gamecontrollerdb.txt`.

## Update

`pidenctl update apply`: `git fetch` the configured branch of the public repository, fast-forward (local
changes to tracked files are stashed aside, never merged), run `make`, run `install.sh --post-update`
(re-installs units / helper when they changed), then restarts the UI. The UI's Update screen shows the
progress lines. User data (`PIDEN_CONFIG`, `PIDEN_DATA`) is never touched.

## Testing without a Pi

`make` builds on x86_64 Linux as well. `tools/uitest.sh` runs the UI under Xvfb with `PIDEN_FAKE=1`,
drives it with a scripted input file and saves screenshots. `python3 -m unittest discover tests` covers
pidenctl. Game programs are checked under `qemu-aarch64-static` with Mesa llvmpipe (see GoldenPi's
`tools_pi/run-qemu.sh`).
