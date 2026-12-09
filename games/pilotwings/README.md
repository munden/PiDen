# Pilotwings 64

Native port, written in Rust on top of the community decompilation: SDL2, OpenGL ES 2, the PiDen bridge.
The sources are in `ports/pilotwings/` (program name `pilotwings-pi`). Needs the **US** ROM every start
(SHA-1 `ec771aedf54ee1b214c25404fb4ec51cfd43191a`); the game's data is read from it and stored nowhere else.

## State

- `build = none`: PiDen has no `build.sh` for it. The program is built outside PiDen and installed as a game package
  (`piden-package.ini` with `game = pilotwings`, plus `pilotwings-pi`); see `docs/porting.md`.
- `run.sh` starts `$PIDEN_BIN` with `PIDEN_ROM` in the environment and logs to `run.log`. It only works once a package
  with that program is installed. It has not been run on a real Pi.
- `mods.ini` is empty (valid, no modifications offered). The program reads some `PW64_*` environment variables
  (widescreen, frame rate, view distance, filter) but none is offered here until each is checked on the device.
- The SHA-1 is the hash of the ROM the owner supplied; a web search did not confirm it against No-Intro.
