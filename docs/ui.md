# PiDen UI (`bin/piden-ui`)

The on-screen menu. C11, SDL2 + SDL2_ttf + SDL2_image only. All logic lives in `pidenctl`; the UI parses its TSV
output as described in `ARCHITECTURE.md` and never touches game files itself, apart from reading
`games/<id>/cover.png` and `run.log`.

Status: built and exercised on an x86_64 PC under Xvfb with `tools/fake-pidenctl`. **Untested on the device**
(KMSDRM, GLES2 on the Pi Zero 2 W, real controllers, real Bluetooth, real game processes, the evdev watcher
against real `/dev/input` nodes).

## Build, run, test

    make            # builds bin/piden-ui (-Wall -Wextra, no warnings)
    make test       # evwatch unit test, then python tests in tests/
    make uitest     # tools/uitest.sh: scripted run under xvfb-run, screenshots in tests/out/ui/*.png
    make asan       # bin/piden-ui-asan, built with -fsanitize=address,undefined
    make uitest-asan  # the same UI test with the sanitizer build (leaks and UB fail the run)
    make clean

`uitest` uses the real `bin/pidenctl` with `PIDEN_FAKE=1` and a stand-in `sm64.us.arm64` shell script in a temp
`PIDEN_DATA` (so sm64 is "ready" and the other games need a ROM). `tools/fake-pidenctl` is used only for what the real
tool cannot show here: need-build with a build in progress, and zero games.

Needs `libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev`; `uitest` also needs `xvfb-run`, ImageMagick `convert` and
python3 (fake pidenctl).

Run on a PC against the fake backend:

    PIDEN_FAKE=1 PIDENCTL=tools/fake-pidenctl PIDEN_CONFIG=/tmp/pc PIDEN_DATA=/tmp/pd PIDEN_RUN=/tmp/pr \
        bin/piden-ui --windowed 1280x720

Options: `--windowed WxH` (default is fullscreen at desktop size), `--script FILE`.
Environment: `PIDEN_HOME`, `PIDEN_CONFIG`, `PIDEN_DATA`, `PIDEN_RUN`, `PIDENCTL` (override of
`$PIDEN_HOME/bin/pidenctl`), `PIDEN_FAKE` (skips the `/dev/shm/pg-remote-<uid>` symlink).

## Source layout (`src/ui/`)

| file | role |
| --- | --- |
| `app.h` | shared header: palette, widgets API, job API, hooks |
| `gfx.c` | renderer (logical 1280 x `UI_H`), fonts, text-texture cache, rounded rects, gradients, BMP save |
| `ctl.c` | env, TSV parser, async jobs (fork + pipes), synchronous `ctl()` for quick commands |
| `widgets.c` | list widget, screen stack and transitions, toast, top bar, hint bar |
| `dialogs.c` | choice/message/big/busy dialogs, on-screen keyboard |
| `input.c` | controller/keyboard/virtual-pad normalisation, auto-repeat, home combo, raw capture hook |
| `main.c` | argument parsing, SDL up/down, main loop (`SDL_WaitEventTimeout`, render on change only) |
| `status.c` | top bar polling (Wi-Fi, BT, IP) every 20 s, asynchronous |
| `home.c` | game list, carousel, game page, picture size, modifications, about |
| `s_net.c` | Wi-Fi and the Bluetooth wizard (steps from `assets/bt/guide.ini`) |
| `s_pad.c` | controllers: tester, mapper, button layout, home combo |
| `s_misc.c` | settings menu, remote control, player name, update, performance, system |
| `remote.c` | run dir, fifo reader thread, `state`, `ui.pid`, `info`, signals |
| `launch.c` | running a game (see below) |
| `evwatch.[ch]` | evdev watcher; `EvCore` is pure logic, tested by `test_evwatch.c` |
| `script.c` | test script driver |

Rendering: the window is sized logically 1280 x `UI_H`, where `UI_H` is 720 to 960 depending on the window aspect
(16:9 gives 720, 4:3 gives 960), so layouts adapt to 4:3 displays. The loop sleeps in `SDL_WaitEventTimeout`
when nothing animates; clock changes wake it once a minute. Text is rendered white once per (font, string) and
tinted; the cache holds 640 entries (LRU).

## Running a game

1. Read `home_hold_ms` and `home_combo` from `pidenctl config get`.
2. Stop the remote reader, write `state` = `game <id>`, write `ui.pid`, shut SDL down completely (window,
   joysticks, TTF, image) so the game has the display and pads to itself.
3. Fork, `setsid`, exec `pidenctl run ID`. Signals are blocked in the parent and waited for with `ppoll`.
4. The evdev watcher (`evwatch.c`) watches gamepad nodes without grabbing them. Holding the combo for the
   hold time, or SIGUSR1 sent to the UI pid, makes the UI send SIGTERM to the game's process group, then
   SIGKILL after 1.5 s, and finally SIGKILL to the whole group.
5. Re-initialise SDL, restart the remote reader, `state` = `menu`. If the game died within 3 s with a non-zero
   code (and the user did not ask to leave), the tail of `games/<id>/run.log` is shown in a dialog.

## Look and data handling

- One accent colour, amber `#FFB347` (selection outlines, wordmark, toggles, links, the big IP address). The
  A/B/X/Y hint dots keep their own colours.
- Icons come from `assets/icons/*.png` (white, tinted at draw time; `gfx_icon`): Wi-Fi bars `wifi0..4` (`wifi0` and
  "No network" when not connected) and the controller icon. `bluetooth.png` looks like a broadcast symbol next to the
  Wi-Fi bars, so Bluetooth stays a small "BT" pill.
- Home order: `games` is already sorted by pidenctl. If `game ID` exposes an `order` number it is used (then name);
  without it the given order is kept. `order` is fetched once per id and cached.
- Home starts on the last selected game, else the first READY game, else the first one; the choice is kept in
  memory across launches and across reloads (by game id).
- A game that is not ready shows the `detail` once, then one line on how to supply what is missing with the web
  address in amber. Without an address the page says to connect Wi-Fi first and offers a "Set up Wi-Fi" row.
- Home shows a first-run hint while no controller is connected.
- Picture size: the Smooth / Sharp switch is pinned above the list (Up from the top of the list reaches it); the
  list has group headers and opens scrolled to the current size.
- Long option descriptions wrap to at most two lines left of the toggle; the row grows.
- `reload` on the fifo (or X on Home) re-reads the game list and calls `on_reload` of every open screen (game page,
  mods, picture size, controls, remote control, about) keeping the selection. Settings, Wi-Fi and Bluetooth screens
  are not refreshed by it.

## Remote fifo (`$PIDEN_RUN/in`)

Lines: `in ...` (virtual pad input), `info`, `p`/`P` (pause/resume), `q` (home), `s W` (write `frame.bmp` scaled to
width W, 24-bit BMP, temp file then rename), `launch ID` (only if the game is `ready`, otherwise a toast),
`goto home|settings`, `reload`.

## Test script language (`--script FILE`)

One command per line, `$VAR` expands from the environment. The script advances from the main loop, so it is
paused while a game runs (SDL is down).

    wait MS                  key NAME [n]      pad NAME [n]     text STRING
    shot FILE.bmp            fifo LINE         sh COMMAND       expect TITLE
    waitfile FILE SUBSTR [MS]                  quit [CODE]
    vjoy attach | button N 0|1 | axis N V | hat MASK

`pad` names are SDL controller buttons (`a b x y up down left right start back guide lb rb`). `expect` checks the
title of the top screen and makes the process exit 3 on mismatch. Any script error exits non-zero.

## Fake pidenctl (`tools/fake-pidenctl`)

Python 3 implementation of the full command list with canned data (sm64 ready, goldeneye need-rom, pilotwings
need-build, conker need-rom; some Wi-Fi networks and BT devices). State is in `$PIDEN_CONFIG/fake-state.json`.
Hooks: file `$PIDEN_CONFIG/fake-run-fail`, file `fake-update-fail`, file `fake-run-ignore-term` (game ignores
SIGTERM), `FAKE_RUN_SECONDS`, `FAKE_SPEED=0`, `FAKE_NO_GAMES=1`.

## What `tools/uitest.sh` checks

Walk through home, game pages, mods, settings, Wi-Fi, Bluetooth, controllers; `launch sm64` over the fifo starts
a game and SIGUSR1 returns to the menu (state file goes `game sm64` then `menu`, `ui.pid` removed); a game that
ignores SIGTERM is killed (all with the real pidenctl); a game started from the menu returns by itself; fast failure shows the log tail;
`s 640` writes `frame.bmp`; launching a not-ready game is refused; missing pidenctl gives the error screen;
zero games; 4:3 (1024x768) and 1080p screenshots.

## Assumptions and ambiguities

- `bind set SCOPE ACTION SOURCES` gets SOURCES as one argument joined with ", ".
- `wifi connect SSID --psk-stdin` takes the passphrase on stdin.
- `sys temp` and `sys version` are shown as free text.
- An empty `home_combo` is treated as "use the default".
- `game ID` may carry optional `year` and `players` keys; absent keys are hidden.
- Bluetooth scan is requested as `bt scan 12`, repeated up to 10 times, then stops.
- Games that are not `ready` cannot be launched from the menu or over the fifo.
- Changing `web_enabled` relies on pidenctl/the web service to react.
- The `/dev/shm/pg-remote-<uid>` symlink is skipped under `PIDEN_FAKE`.
- Memory: about 26 MB RSS with the software renderer (`SDL_VIDEODRIVER=dummy`). Under Xvfb on a PC it shows
  about 130 MB because Mesa llvmpipe (libLLVM) is loaded; that is not representative of the Pi. Not measured on the
  device.
