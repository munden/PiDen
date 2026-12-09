# PiDen

PiDen is a console-style front end for **native builds** (decompilation ports and static recompilations) of
Nintendo 64 games on a **Raspberry Pi Zero 2 W**. It is not an emulator. You plug the Pi into a TV, pick a game
with a controller, and the menu starts the game and brings you back to the menu when you leave.

**You bring your own ROMs.** Nothing from any game's ROM is in this repository or in anything PiDen downloads.
Game programs that contain ROM data are built on your side from your own copy.

## First games

| Game | Folder | Status |
|---|---|---|
| Super Mario 64 | `games/sm64/` | see `games/sm64/README.md` |
| GoldenEye 007 | `games/goldeneye/` | see `games/goldeneye/README.md` |
| Pilotwings 64 | `games/pilotwings/` | see `games/pilotwings/README.md` |
| Conker's Bad Fur Day | `games/conker/` | see `games/conker/README.md` |

Each folder says what works, what does not, and how the game program is built. Nothing is promised here.

## Features

- Controller-only menu: everything, including Wi-Fi and Bluetooth set-up, can be done with a pad.
- Any Bluetooth or USB pad the Linux kernel and SDL know, including PlayStation 5 and Xbox pads; custom button
  bindings, and a "map a controller" screen for pads SDL does not know.
- Per game render size: 16:9 from 1280x720 down to 426x240, 4:3 from 960x720 down to 320x240, or the screen's own size;
  smooth or hard-pixel scaling. Small sizes are how a Zero 2 W reaches a steady frame rate.
- Per game modifications you can switch on and off.
- Wi-Fi and Bluetooth set-up on screen, with picture guides.
- One-button update from this repository.
- Web remote at the Pi's IP address: an on-screen controller for a phone, ROM upload, settings, update, a preview of
  the screen.
- Hold the Guide button (or Start + Back) to go back to the menu from any game.

## Quick install

On a fresh Raspberry Pi OS Lite (64-bit, Debian 13 "Trixie") with network access, as your normal user:

```sh
git clone https://github.com/munden/PiDen ~/PiDen && ~/PiDen/install.sh
```

It installs the packages, builds the menu, sets up two systemd services and prints the address of the web remote.
Details, flashing the card, pairing a controller and troubleshooting: [docs/pi-setup.md](docs/pi-setup.md).

## Documentation

- [docs/pi-setup.md](docs/pi-setup.md): set-up, controllers, ROMs, update, uninstall, troubleshooting, hardware.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): how the parts fit together.
- [CLAUDE.md](CLAUDE.md): rules for people and tools working on the code.

## Legal

PiDen is an independent project. It is not affiliated with, endorsed by or sponsored by Nintendo or any other
company. Game and company names are used only to say which ROM a game needs, in plain text. No ROMs, no art, music or
logos from any game are included or downloaded. You are responsible for owning the games whose ROMs you use and for
following the laws where you live. PiDen is released under the MIT licence, see [LICENSE](LICENSE); the game ports it
launches have their own licences.
