# Conker's Bad Fur Day

For adults (`rating = mature`: strong language, violence, crude humour; PiDen hides it unless adult games are shown).
Native port: a static recompilation of the US game with a GLES 2 renderer and the PiDen bridge.
The host sources are in `ports/conker/`. Needs the **US** ROM every start
(SHA-1 `4cbadd3c4e0729dec46af64ad018050eada4f47a`).

## State

- `build = none`: no `build.sh` in PiDen. The program (named `conker` in `game.ini`) is built outside PiDen from a
  recompilation of your ROM, which makes it a program built from the ROM: it is never added to this repository.
  It is installed as a game package (see `docs/porting.md`).
- `run.sh` starts `$PIDEN_BIN` with `PIDEN_ROM` in the environment and logs to `run.log`. It works once a package with
  that program is installed. It has not been run on a real Pi, and the host's own settings file location is its own.
- `mods.ini` is empty (valid, no modifications offered).
- The SHA-1 is the hash of the ROM the owner supplied; a web search did not confirm it against No-Intro.
