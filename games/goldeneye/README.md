# GoldenEye 007 (GoldenPi port)

Native port by the owner's GoldenPi project (a PC port of the community decompilation), cross-built for the
Pi Zero 2 W: SDL2 and OpenGL ES 2. Pinned commit `4400cc882da9f18a257b1d185e218f16d50fdb5a`.
Needs the **US** ROM (SHA-1 `abe01e4aeb033b6c0836819f549c791b26cfde83`) at every start.

## Building

On an x86_64 Ubuntu/Debian PC, after `sudo tools/host-setup.sh`:

    tools/pc-build.sh goldeneye

No ROM is needed to build. `build.sh --cross OUTDIR` downloads GoldenPi at the pin into `OUTDIR/work/`, lays
`ports/goldeneye/` (the PiDen overlay, see its `PIDEN-OVERLAY.md`) over it, and builds with `build-pi.sh`.
The package holds the program, the ROM converter (`prepare-assets/`) and the licence files. It contains nothing from a ROM.

## First start

`run.sh` links your ROM into `data/` and, once, runs the converter (`python3 -I prepare-assets.py`, a few seconds)
to make `data/pcmodels-ntsc-final/` and `data/pccg-ntsc-final/` from it. Those folders come from your ROM:
do not share them. Settings and saves are `data/ge007.ini` and `data/ge007.eep` in the game folder.

## Mods

All are keys of `ge007.ini` that exist in the port source; `run.sh` writes them before each start.
The **Online lobby** entry is greyed out: GoldenPi has the network client but does not start it or read `GE_NET_*` yet.

## Not yet in the port (bridge adoption)

GoldenPi still has its own pi-games code (`port/src/pigames.c`, `PG_REMOTE`, `/dev/shm/pg-remote-UID`) and its own
pad code. Until it uses the PiDen bridge: `bindings.ini` has no effect on this game, the remote and preview use the
old `/dev/shm` folder instead of `$PIDEN_RUN` (so the web remote does not see the game), and the render size chosen in
PiDen is ignored. The home button combo works through the old Start+Back evdev code only. The change list is in the
report that came with this change and in `docs/porting.md`.

## What was verified

- `build.sh --cross` built `ge007.aarch64` from the overlay and the pinned checkout (aarch64 ELF).
- `run.sh` with the real ROM: linked it, generated the model and collision data, started the program under
  qemu-user and Xvfb (Mesa software GL), frames were rendered, the program wrote `ge007.ini`.
- **Untested on the device:** everything on a real Pi (KMS fullscreen, speed, controller, audio).
