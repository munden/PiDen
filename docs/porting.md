# Adding a game to PiDen

PiDen starts native N64 ports. A game is a folder `games/<id>/` plus a program that follows the contract in
`docs/ARCHITECTURE.md`. This page is the short recipe and the state of the existing games.

## 1. The folder

```
games/<id>/game.ini    what the game is (keys: ARCHITECTURE.md, "Games")
games/<id>/mods.ini    the modifications PiDen may switch on (an empty file is valid)
games/<id>/run.sh      starts the program (POSIX sh, set -eu)
games/<id>/build.sh    only when PiDen builds it: --on-pi and/or --cross OUTDIR [ROM]
games/<id>/cover.png   made by the art tools, not by the game folder's author
```

`run.sh` rules: read the environment PiDen gives it (`PIDEN_GAME_DIR`, `PIDEN_BIN`, `PIDEN_ROM`, `PIDEN_MOD_*`,
`PIDEN_ARGS`, ...), write `run.log` in the game folder (keeping `run.log.1`), `exec` the program, and report problems as
one line on stderr with exit status 1. Mods that are settings of the game are written into its config file on every
start, switched on or off, so the PiDen list always matches what the game does.
Check with `sh -n` and `shellcheck`. No bashisms.

Every mod you list must be something you confirmed in the game's source or by running it. Mods that need a different
program get `requires = <word>`; `build.sh` writes the words it built in the file `features`.

## 2. The program and the bridge

The program must leave on the home combo, read PiDen's bindings, honour the render size and filter, and serve the
remote (web page) channel. `bridge/piden_bridge.{h,c}` does all of that for an SDL2 program written in C or C++:

```c
pdb_init("<id>");            /* once, after SDL_Init */
pdb_poll();                  /* once per frame: remote lines, home combo (SDL events come through an event watch) */
if (pdb_should_quit()) ...   /* leave cleanly (exit status 0) */
pdb_read(player, &pad);      /* N64 buttons, stick -80..80, optional right stick */
pdb_render_size(sw, sh, &w, &h, &nearest);   /* PIDEN_RES / PIDEN_FILTER; pdb_fit_rect for the picture position */
if (pdb_frame_wanted()) pdb_frame_put_rgba(px, w, h, bottom_up);   /* the preview, only when the web page asks */
pdb_shutdown();
```

`bridge/piden_scale_gles2.{c,h}` renders to a small off-screen target and scales it up (needed for `PIDEN_RES` and
`nearest` in GLES 2 programs). The built-in default bindings are the same as `DEFAULTS` in `piden/bindings.py`;
`bridge/test_bridge.c` (`make -C bridge test`) fails when they drift. `bindings.ini` holds only the owner's overrides.
Programs not written in C link the same file (the Conker host compiles it; the Pilotwings front end calls it from Rust through `bridge.rs`).

Programs must not read a controller or keyboard in any other way: the bridge is what makes the owner's bindings work.

## 3. Building

- `build.sh --on-pi`: run by `pidenctl build <id>` on the Pi. Takes everything from the environment, needs no sudo
  (it installs missing packages only when sudo works without a password, otherwise it names them). Checks memory
  and disk before it starts. Example: `games/sm64/build.sh`.
- `build.sh --cross OUTDIR [ROM]`: on an x86_64 Ubuntu 24.04 / Debian 13 PC after `sudo tools/host-setup.sh`.
  Leaves the program, a `features` file and anything else the game needs in OUTDIR. Work files go in `OUTDIR/work/`.
- `tools/pc-build.sh <id> [ROM]` calls `--cross` and packs `dist/<id>-<date>.tar.gz` with a top-level
  `piden-package.ini` (`game`, `version`, `features`). `pidenctl install FILE` or the web page installs it.
- `build = none` in `game.ini`: PiDen does not build it; the program arrives as a package made elsewhere.

### Never in this repository

A ROM, anything extracted from a ROM, or a program built from one. Builds run outside the checkout
(`PIDEN_PC_WORK` and `PIDEN_DIST` move the work and output folders of `tools/pc-build.sh`). Upstream sources are
fetched at a pinned commit at build time; changes to them are a patch or an overlay kept here.

## 4. The games today

| Game | Program | Built by | Notes |
| --- | --- | --- | --- |
| `sm64` | sm64ex nightly `d7ca2c0` + `games/sm64/port/` (patch, glue, bridge) | `build.sh --on-pi` or `--cross` | Needs the ROM only to build |
| `goldeneye` | GoldenPi `4400cc8` + overlay `ports/goldeneye/` | `build.sh --cross` | ROM every start; data made from it on first start |
| `pilotwings` | `ports/pilotwings` (Rust, `pilotwings-pi`) | outside PiDen (`build = none`) | ROM every start |
| `conker` | `ports/conker` (`conker`) | outside PiDen (`build = none`) | ROM every start; `rating = mature` |

### sm64 hooks

`port/hooks.patch` swaps sm64ex's SDL pad and keyboard readers for `port/controller_piden.c` and adds the
`pdb_scale_*` calls to `gfx_sdl2.c` (under `USE_GLES`). `port/apply.sh` resets the hooked files with git, applies the
patch and copies in the glue and the bridge. The right stick drives the analog camera only when that mod is on
(`pdb_free_right_stick`), otherwise it presses the C buttons as on a real controller.

### GoldenEye: changes still needed for the bridge

GoldenPi at `4400cc8` has its own pi-games code, so with the PiDen environment these things do not work yet:
bindings, the remote/preview channel, the render size. All changes are inside `port/` (so they live in
`ports/goldeneye/` here, not in upstream `src/`). This list was not applied or tested.

1. `port/src/pigames.c`, `remoteStart()`: the channel folder is `/dev/shm/pg-remote-<uid>`, set only by `PG_REMOTE=1`.
   Use `$PIDEN_RUN` when it is set (smallest change; the line format is the same as the old one except `p`
   lines carry a button word and `s W` asks for a preview of width W). Fuller: delete `remoteStart/remoteLine/
   remotePoll/evScan/evPoll/pgWriteBMPFile` and call `pdb_init`, `pdb_poll`, `pdb_should_quit` from
   `pigamesPoll()` and `pdb_shutdown` from `pigamesShutdown()`.
2. `port/src/video.c`, `videoPumpEvents()`: pass each SDL event to `pdb_handle_event` (only needed if the program does not let SDL deliver events to the bridge's watch) and keep calling `pigamesPoll()`;
   it reports the quit that goes to `portQuit(0)`.
3. `port/src/input.c`, `inputInit()` / `inputUpdate()` / the pad read around `ps->held`, `ps->lx..rt` (lines ~530-550),
   `inputPadButton()`, `inputPadAxis()`: take pad state from `pdb_read(slot, &pad)` so `bindings.ini` applies.
   GoldenEye needs more than one stick and the triggers, so a small extension of the bridge pad (analog triggers)
   or a call to the SDL controller directly for those is open.
4. `port/fast3d/gfx_opengl.cpp` (~lines 1887-1922, the `pgRemoteTakeFrameRequest` / `pgRemoteWriteFrameBMP` path):
   use `pdb_frame_wanted()` and `pdb_frame_put_rgba()`.
5. `port/fast3d/gfx_sdl2.cpp` and `port/src/video.c` (`videoInit`, window creation, `swap_buffers_begin`): honour
   `PIDEN_RES` and `PIDEN_FILTER` with `pdb_render_size` and the `pdb_scale_*` target (the port already renders to an
   FBO; the final scale can reuse it).
6. `CMakeLists.txt` (upstream, fetched): add `bridge/piden_bridge.c` and its include path, with `-DPIDEN_HOME=...` as the
   Conker host does. This is the one file outside `port/`; it would join the overlay.
7. `GE_NET_*`: `port/src/net.c` is present but `netStart` is never called and the variables are not read. Until
   that is added the `[online]` mod stays unavailable (`build.sh` does not list the feature `net`).
8. Unrelated finding: after a run under qemu, `Game.ScreenShakeIntensity` was saved as `10` whatever was loaded.
   `run.sh` writes the value on every start, so it is harmless here, but it may be a bug in `config.c`.
