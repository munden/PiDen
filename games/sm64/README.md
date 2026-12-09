# Super Mario 64 (sm64ex)

Native port: [sm64ex](https://github.com/sm64pc/sm64ex), nightly branch, pinned to commit
`d7ca2c04364a6dd0dac58b47151e04e26887e6f0`. OpenGL ES 2 on the Pi, built from **your own** US ROM
(SHA-1 `9bef1128717f958171a4afac3ed78ee2bb4e86ce`). The finished program contains data from your ROM:
keep it to yourself, never share or upload it.

## What is here

| File | Purpose |
| --- | --- |
| `game.ini`, `mods.ini` | What PiDen shows (see docs/ARCHITECTURE.md) |
| `run.sh` | Starts the program; writes the config-file mods into `save/sm64config.txt`; logs to `run.log` |
| `build.sh` | `--on-pi` (on the device) or `--cross OUTDIR ROM` (on an x86_64 Ubuntu/Debian PC) |
| `port/apply.sh` | Applies the PiDen changes to an sm64ex checkout |
| `port/hooks.patch` | Small edits to sm64ex: PiDen pad reader instead of SDL pad/keyboard code, render scaling hooks |
| `port/controller_piden.c` | The glue to `bridge/piden_bridge.c` (copied in by `apply.sh` together with the bridge files) |

Nothing here refers to any repository other than sm64ex itself, and only at build time.

## Building

On a PC (once, `sudo tools/host-setup.sh`, then):

    tools/pc-build.sh sm64 "/path/to/Super Mario 64 (USA).z64"

This writes a package into `./dist/`; install it from the PiDen web page or with `pidenctl install FILE`.
On the device: `pidenctl build sm64` (about an hour, needs 1 GB of free RAM+swap and 600 MB of disk, `-j2`).

`PIDEN_MODS` is read by `build.sh`: switching on **No draw distance limit** and building again compiles
`NODRAWINGDISTANCE`. The mod stays greyed out until a program built that way is installed (feature `nodrawdist`).

## Controls

The program reads PiDen's bindings (`bindings.ini`, built-in defaults identical to `piden/bindings.py`) through the
bridge; sm64ex's own keyboard and gamepad code is removed. With **Analog camera** on, the right stick drives the free
camera and does not press the C buttons.

## What was verified

- Real x86_64 build of the pinned commit with the patch, run under Xvfb (Mesa GLES2): title screen, render sizes
  426x240 and 320x240, nearest filter, remote channel (`p`, `P`, `s`, `q`), exit by the home combo.
- `build.sh --cross` ran to the end and produced an aarch64 ELF; it starts under qemu-user and prints its help.
  (Game rendering under qemu was not tried.)
- **Untested on the device:** the on-Pi build (`--on-pi`), fullscreen KMS output, real controllers, performance.
  `res_default = 854x480` is a guess.
