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
The **Online lobby** entry needs the `net` feature, which this overlay builds in (untested on the device).

## Bridge adoption (done)

The port now uses the PiDen bridge (`bridge/piden_bridge.c`, compiled into the program through
`ports/goldeneye/work/goldeneye-pc-port/port/piden/`): remote channel and `s W` previews in `$PIDEN_RUN`, controllers
and `bindings.ini` through `pdb_read` (up to four players), the home combo (Guide, or Start+Back) and SIGTERM through
the clean-quit path (saves flushed), `PIDEN_RES` / `PIDEN_FILTER` for the render size (`game.ini`: `res_default = 426x240`).

- **Bindings.** The N64 actions come from `bindings.default` (this folder, passed as `$PIDEN_GAME_BINDINGS`), then
  your `bindings.ini` `[default]` and `[goldeneye]` on top. The port's own control style is `Input.PadScheme` in
  `ge007.ini` (also in the F10 options overlay): 0 = dual stick (default: left stick moves, right stick looks, right
  trigger fires, left trigger aims, shoulders cycle weapons), 1 = the N64 pad as bound. Game-side 1.2 "Solitaire"
  vs 1.1 "Honey" is chosen per player in the game's own options and applies on top.
- Back opens the port's options overlay (a physical button, not an action).
- Widescreen: 16:9 sizes such as 426x240 get a wider field of view (`Video.WideFov`, default on), not a stretched
  picture; 4:3 sizes are letterboxed. `pidenctl bind list goldeneye` does not show `bindings.default`.
- `Game.ScreenShakeIntensity` was saved as 10 because `config.c` called `atof` undeclared (an implicit int
  declaration); fixed with a declaration in the overlay.
- A slow first frame (16 s under qemu, a few seconds on a Pi) no longer trips the stall watchdog (two minutes before
  the first frame; afterwards it only logs, it never stops the game).

## Native PC build (for testing)

    games/goldeneye/build.sh --native OUTDIR

builds an x86_64 GLES 2 program. Run it with `MESA_GLES_VERSION_OVERRIDE=2.0 ... --gl-version 2.0es` under `xvfb-run`.

## Online play

Built and seen working on x86_64 against a local pi-lobby server (two instances, one deathmatch played to its end, back to the lobby). **Untested on the device.** With the mod on, press Y on the folder menu to open the lobby: list, create, join, ready, host starts. Each player sees one full-screen view; the host simulates, clients mirror it (see `docs/online.md`). Pickups, doors and projectiles run locally on every machine; positions, health, deaths and scores come from the host. **Re-run `prepare-assets` after updating:** the converter now also emits the multiplayer stage setups (`Ump_setup*Z`); without them an online match crashes when the stage loads. Not seen yet: 3 or 4 players, stalls, latency, the Pi. Details in `docs/online.md`.

## What was verified

- `build.sh --cross` built `ge007.aarch64` from the overlay and the pinned checkout (aarch64 ELF).
- `run.sh` with the real ROM: linked it, generated the model and collision data, started the program under
  qemu-user and Xvfb (Mesa software GL), frames were rendered, the program wrote `ge007.ini`.
- **Untested on the device:** everything on a real Pi (KMS fullscreen, speed, controller, audio).
