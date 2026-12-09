# GoldenEye overlay for PiDen

This folder is the part of the GoldenEye port that PiDen keeps itself: an **overlay** on the GoldenPi repository,
laid out exactly like the GoldenPi repository root.

- Origin: https://github.com/munden/GoldenPi
- Commit: `4400cc882da9f18a257b1d185e218f16d50fdb5a` (the pin used by `games/goldeneye/build.sh`)
- Licences: `work/goldeneye-pc-port/LICENSE` and `NOTICE`, `work/goldeneye-pc-port/port/fast3d/LICENSE.txt`, `NOTICE.md`
  (copied unchanged; the notice files say which parts are MIT and which come from the decompilation project).
  Read them before redistributing anything.

## What is in it

| Path | From GoldenPi | State |
| --- | --- | --- |
| `work/goldeneye-pc-port/port/` | the port layer (SDL2 / GLES glue, fast3d renderer, input, audio, config), 92 files | **changed** for the PiDen bridge: new `piden/` (cmake fragment, `pidenglue.c/.h`), rewritten `src/pigames.c`, `include/pigames.h`, pad code in `src/input.c`; edited `src/config.c` (atof), `src/libultra.c` (watchdog), `src/video.c` (wide FOV), `fast3d/gfx_pc.cpp` (PIDEN_RES/FILTER). `src/romassets_u.s` is left out (see below) |
| `bundle/prepare-assets/*.py` | the ROM converter (5 Python scripts) | unchanged copy; its `vendor/` tables are not copied (see below) |
| `build-pi.sh` | cross build script | unchanged copy |
| `tools_pi/run-qemu.sh` | run under qemu-user + Xvfb | unchanged copy |
| `NOTICE.md`, `work/goldeneye-pc-port/{LICENSE,NOTICE}` | licences | unchanged copy |

Not copied: `src/`, `include/`, `assets/`, `rsp/`, `ld/`, `tools/`, `cmake/`, `CMakeLists.txt`, the top-level Makefile,
the CSV file lists and `bundle/prepare-assets/vendor/`. `build.sh` fetches them from GoldenPi at the pinned commit
into a work folder outside this repository, then copies this overlay over that checkout (the overlay wins).
The build needed no change to `CMakeLists.txt` or `cmake/`.

## Game data check (done at the pin, before copying)

`port/` and the five converter scripts are code. Nothing in them is a ROM, a ROM extract or a built program
(no `.bin`/`.z64`, no `.incbin`, no large numeric arrays). Items that are not code but describe the game:

- `port/src/romassets_u.s` (94 KB, generated): the names of the game's data blocks with their ROM addresses.
  Not ROM bytes, but a map of the game's contents. **Left out of the overlay**; the build gets it from GoldenPi.
- `bundle/prepare-assets/vendor/` (4.1 MB, 513 `.c` files plus `filelist.u.csv`): the decompilation project's model
  headers (names, parameters, `//D:80...` addresses) and the table of ROM offsets and sizes. No ROM bytes, but
  the decompilation's description of the game. **Left out**; the build packs it from the GoldenPi checkout.
- `port/src/dram_syms.s`: a few host addresses, code. Included.

Decision for the owner: if you consider the two items above safe to keep in PiDen, they can be added; nothing needs them
to be here while the build can reach GoldenPi.

## Online play (added)

New port-layer files: `port/src/net.c`, `netmatch.c`, `netui.c`, `port/include/net.h`, `netmatch.h`, `port/nettest/`
(headless self-test, `run-selftest.sh`). Small hooks in `port/src/libultra.c`, `input.c`, `fast3d/gfx_pc.cpp`.
Patches to GoldenPi `src/` (`patches/`): `0001-online-hooks.patch` (lv.c, bondview2.c: net tick, other players' views
skipped, one full-screen viewport, damage only on the host), `0002-player-prop-unsigned-enum.patch` (player.c,
propobj.c: an unsigned enum compared `>= 0`, crashed the native build when a player model was created),
`0003-mpmenu-score-text.patch` (mpmenu.c: the score screen read stale local values). The converter script
`bundle/prepare-assets/d88_emit.py` now also converts the multiplayer stage setups. `features` lists `net`.
All of it is x86_64-tested only (untested on the device); see `docs/online.md`.
