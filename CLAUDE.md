# PiDen: notes for people and agents working here

Read `docs/ARCHITECTURE.md` first. It is the contract between the components.

- Never add a ROM, anything extracted from a ROM, or a program built from one. `.gitignore` blocks the usual
  extensions; do not work around it.
- No box art, logos, character art, music or names styled as trademarks from the games. Covers are original,
  abstract tiles with the game's title in plain text.
- Target: Raspberry Pi Zero 2 W, Raspberry Pi OS (Debian Trixie) 64-bit, OpenGL ES 2.0, 512 MB RAM.
- `piden/` uses the Python standard library only. The UI is C11 with SDL2, SDL2_ttf and SDL2_image only.
- Shell scripts in `games/` are POSIX sh; `install.sh` and `tools/` may use bash.
- `make` must build with no warnings under `-Wall -Wextra`. `make test` must pass on an x86_64 PC.
- When you have not run something on a real Pi, say so in the docs ("untested on the device").
