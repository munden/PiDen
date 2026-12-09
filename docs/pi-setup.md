# Setting up PiDen on a Raspberry Pi Zero 2 W

Everything here is written for **Raspberry Pi OS Lite, 64-bit, based on Debian 13 "Trixie"**. The installer and the
system files were written and checked without a Pi at hand (shell syntax, shellcheck, the root helper against test
files). Whatever touches the real hardware is marked **untested on the device** until someone has run it there.

## 1. Hardware

| Item | Advice |
|---|---|
| Board | Raspberry Pi Zero 2 W (4 x Cortex-A53, 512 MB RAM). |
| Heatsink | Strongly recommended. The Zero 2 W throttles quickly under 3D load; a small heatsink or a metal case makes the difference between a steady and a stuttering game. |
| Power | A good 5 V supply of at least 2.5 A and a short, thick cable. A weak supply causes under-voltage, which slows the CPU (see "Troubleshooting"). |
| Display | Mini-HDMI to HDMI cable or adapter. Audio goes out over HDMI (the Zero has no analogue output). |
| Storage | A decent microSD card (A1/A2, 16 GB or more). ROMs and game programs are stored on it. |
| Wired pads | USB OTG adapter (micro-USB to USB-A) into the *USB* port (the one next to the power port, not the "PWR" one). A powered hub is wise for several pads. |
| Wireless pads | Built-in Bluetooth, see section 6. |

## 2. Flash the card

1. Install **Raspberry Pi Imager** on your computer.
2. Choose *Raspberry Pi Zero 2 W* as the device, **Raspberry Pi OS (other) -> Raspberry Pi OS Lite (64-bit)** as
   the system (make sure it says 64-bit and the Trixie-based release), and your card as the storage.
3. Open the OS customisation settings and set:
   - a **host name** (for example `piden`, so the web remote is also reachable as `http://piden.local/`),
   - a **user name and password** (PiDen runs as this user),
   - **Wi-Fi** name, password and **country** (the Wi-Fi radio stays off until a country is set),
   - **enable SSH** (password or key).
4. Write the card, put it into the Pi, connect the display and power.

## 3. First boot and install

The first boot takes a minute or two (it resizes the card). Log in over SSH (`ssh user@piden.local`) or on a keyboard
at the screen, then run:

```sh
git clone https://github.com/munden/PiDen ~/PiDen && ~/PiDen/install.sh
```

Run it as your normal user, not with `sudo`; it asks for your password when it needs root. Running it over SSH is
best, because the menu takes over the screen when it starts. It is safe to run again at any time (repair).

The installer, in order: checks the machine (refuses a non-64-bit system unless you add `--force`; warns when it is
not a Zero 2 W or not Trixie), installs missing packages (one `apt-get update` at most), adds you to the groups
`video render input audio netdev bluetooth` (those that exist), builds with `make`, installs the root helper, the
sudoers file, the udev rule and the two services, configures Bluetooth, checks the graphics overlay, sets up swap if
there is none, then enables and starts the services and prints the IP address and the web address.

Other modes:

| Command | What it does |
|---|---|
| `install.sh --status` | what is installed, enabled, running; the address |
| `install.sh --post-update` | called by the updater after `git` and `make`; refreshes units / udev rule / sudoers through the helper, no prompts |
| `install.sh --uninstall` | removes the services, helper, sudoers file, udev rule; keeps your data |
| `install.sh --quiet-boot` / `--undo-quiet-boot` | hide / show boot text and the rainbow splash |
| `install.sh --no-swap` | do not set up zram swap |

### What it puts on the system

| Path | Purpose |
|---|---|
| `/etc/systemd/system/piden.service` | the menu, on tty1, at boot, as your user |
| `/etc/systemd/system/piden-web.service` | the web remote, as your user |
| `/usr/local/sbin/piden-root` | the only program that runs as root for PiDen |
| `/etc/sudoers.d/piden` | lets your user run exactly that program with `sudo` and no password |
| `/etc/piden.conf` | user, uid, home and repository path recorded at install time |
| `/etc/udev/rules.d/70-piden.rules` | controller device permissions |
| `/etc/bluetooth/main.conf` | three settings changed, original kept once as `main.conf.piden-bak` |
| `/boot/firmware/config.txt` | only inside `# >>> piden ... / # <<< piden ...` blocks |

## 4. ROMs

PiDen never ships ROMs. Put your own ROM for each game on the Pi in either way:

- **Web upload**: open the web remote (below) and use the upload field, or
- **Copy** the files to `~/.local/share/piden/roms/` (SFTP/`scp`, or a USB stick), then choose *rescan* in the menu or
  open the web page. Files in `.z64`, `.n64` or `.v64` form are accepted in any byte order; PiDen stores them
  as big-endian `.z64`.

PiDen recognises a ROM by its checksum. A game's page in the menu tells you exactly which ROM it wants ("Copy your
ROM: ..."). What a game needs beyond the ROM, and whether its program is built on the Pi or on a PC, is described in
`games/<id>/README.md`.

### The web remote

Open the address the installer printed, usually `http://<ip of the Pi>/` (also `http://<host name>.local/`). If port
80 cannot be used the page is on port 8080. From a phone or PC on the same network you get an on-screen controller,
the list of games, ROM upload, Wi-Fi and Bluetooth, update and reboot. It has **no password by default** (home
network); set `web_pin` in the menu's settings if others share your network. It is plain HTTP, so do not expose it
to the internet.

## 5. Daily use

- The menu starts at power-on. Choose a game with the pad. A game opens when its ROM (and program) are in place.
- **Hold the Guide button (PS / Xbox button) or Start + Back for about 1.5 seconds** to leave a game. This is
  watched by the menu itself, so it works even if a game hangs.
- Settings holds Wi-Fi, Bluetooth, controller mapping, overclock, update and the shutdown / reboot entries.

## 6. Controllers

### Pairing

1. In the menu open *Bluetooth*, put the pad in pairing mode (PS5/PS4: hold Share + PS until the light bar flashes
   quickly; Xbox: hold the pairing button on top until the logo flashes fast; Switch Pro: hold the sync button),
   then choose *Scan* and pick the pad. PiDen pairs, trusts and connects it.
2. Next time just switch the pad on; it reconnects by itself (the installer sets `JustWorksRepairing=always`,
   `FastConnectable=true`, `AutoEnable=true`).
3. USB pads work as soon as they are plugged in.

From a shell you can do the same with `bluetoothctl` (`scan on`, `pair MAC`, `trust MAC`, `connect MAC`).

### What to expect on Trixie (Linux 6.12)

PiDen reads pads through the kernel's own drivers and SDL's evdev path; it does **not** open `/dev/hidraw` (see the
comments in `system/70-piden.rules`). What I know, and what you must test:

| Pad | Driver | Notes |
|---|---|---|
| DualSense (PS5), DualShock 4 | `hid-playstation` / `hid-sony`, in the mainline kernel | Known to work over Bluetooth and USB in general; rumble goes through evdev force feedback. Untested on the device with this PiDen. |
| Xbox One / Series, USB | `xpad` | Works in general. Untested on the device. |
| Xbox One S / Series, Bluetooth | generic HID over Bluetooth LE / classic | The `xpadneo` driver is **not** in Debian and is not used. Needs recent controller firmware. Buttons usually work with the stock kernel; rumble and the exact button layout vary. Problems reported by others: reconnect failures, needing `Privacy=device` in `/etc/bluetooth/main.conf` (BLE pads) or `disable_ertm` for the Bluetooth module (old pads and old kernels: `echo 1 | sudo tee /sys/module/bluetooth/parameters/disable_ertm`). PiDen sets neither. Treat Xbox over Bluetooth as "try it": untested on the device. |
| Switch Pro, Joy-Con | `hid-nintendo` | Works in general. Joy-Cons appear as two devices. Untested on the device. |
| 8BitDo and other generic pads | `xpad` / generic HID | Depends on the pad and its mode (use the "Xbox" or "Switch" mode). |

If a pad connects but does nothing, use *Map a controller* in the menu; the mapping is stored in
`~/.config/piden/gamecontrollerdb.txt`. Check what the kernel sees with `ls /dev/input/by-id` and
`sudo apt install evtest && evtest`.

## 7. Settings the installer makes, and why

### Audio: ALSA directly

`piden.service` sets `SDL_AUDIODRIVER=alsa`. Raspberry Pi OS Lite starts no sound server for a system service, and
the menu and games talk to the HDMI sound card (`vc4-hdmi`) through ALSA. This has the lowest latency and memory
use and no moving parts. The price: no Bluetooth headphones (those need a sound server or `bluez-alsa`), and only
one program opens the card at a time (the menu releases it before a game starts). If a PipeWire user session is
installed it is not used. `PAMName=login` gives the service a real login session, so `/run/user/<uid>`
(`XDG_RUNTIME_DIR`) exists and the device permissions of the active session apply; the `audio` group is added too.

### The services

`piden.service` runs `bin/piden-ui` as your user on tty1 with `PAMName=login`, `TTYPath=/dev/tty1`,
`StandardInput=tty`, `UtmpIdentifier=tty1`, `Conflicts=getty@tty1.service` (the login prompt on tty1 is replaced by
the menu; `Ctrl+Alt+F2` or SSH still get you a shell), `Restart=always`, `RestartSec=2` and no start limit (a crash
loop must not leave a black screen forever). It uses `SDL_VIDEODRIVER=kmsdrm`.

`piden-web.service` runs `python3 -s -m piden.web` as your user with `PYTHONPATH` = the repository.
(`-I` is deliberately **not** used: isolated mode ignores `PYTHONPATH` and the working directory, so `-m piden`
could not be found.) Port 80 is bound through `AmbientCapabilities=CAP_NET_BIND_SERVICE`.
`NoNewPrivileges` is **not** set, because the web page calls `sudo -n piden-root ...` and sudo needs its setuid bit;
for the same reason `ProtectSystem`, `ProtectHome`, `CapabilityBoundingSet`, seccomp and address-family filters are
left out: the sandbox is inherited by what sudo starts, and the helper has to write `/boot/firmware/config.txt`
and `/etc`. What is set: `PrivateTmp`, `ProtectControlGroups`, `ProtectKernelModules`, `ProtectKernelLogs`,
`ProtectClock`, `ProtectHostname`, `RestrictRealtime`, `LockPersonality`. All untested on the device.

### Root helper and sudo

PiDen needs root for four things: Wi-Fi through NetworkManager, overclock presets, reboot/power-off and restarting
its services. They all go through `/usr/local/sbin/piden-root`:

```
piden-root nmcli ARGS...        exec /usr/bin/nmcli with exactly those arguments
piden-root oc stock|mild|fast   edit the PiDen block in /boot/firmware/config.txt
piden-root oc-get               print the current preset
piden-root reboot | poweroff | restart-ui | restart-web
piden-root self-update-system REPO
```

Honest limits: `nmcli` as root can change any network setting, so a program running as your user (the web page
included) can too; that is the point of the Wi-Fi screen. On a stock Raspberry Pi OS the first user already has
`NOPASSWD: ALL` (`/etc/sudoers.d/010_pi-nopasswd`), so the narrow sudoers file only matters if you remove that.

`self-update-system` exists because the updater runs without a terminal and has no password. It copies only fixed
files out of `system/` of the repository that is recorded in `/etc/piden.conf`, after checking that the caller is the
recorded user and owns that directory, and **after validating them**: the unit files may only contain a short list of
directives and values (the `User=` must be you, no `ExecStartPre`, no other `ExecStart`), the udev rule may only match
and set group / mode, and the sudoers file is generated by the helper itself, never copied. **The helper does not
replace itself**: if `system/piden-root` changed, it says so and you run `~/PiDen/install.sh` in a terminal to install it.
Otherwise a repository that can be written by your user (or by a compromised update) would be a way to root.

### Boot and graphics

`dtoverlay=vc4-kms-v3d` (full KMS, needed by SDL's KMSDRM) is the Trixie default; the installer only checks that it is
active and adds it in a marked block if it is missing. It warns if `vc4-fkms-v3d` is active.

**CMA (contiguous memory for the GPU).** Mesa's vc4 driver keeps textures, render targets and the scanout buffers
in CMA memory, so a game with about 100 MB of textures needs a CMA pool that large. The installer therefore does
**not** change the CMA size. I could not confirm from official documentation here what the overlay's default is for a
512 MB board (I believe the Raspberry Pi kernel reserves a fairly large pool, in the region of 256 MB, when the
overlay is loaded, but check). Look at the real numbers with `grep -i cma /proc/meminfo` while a game runs. Only
if `CmaFree` stays tiny and the game log shows buffer allocation failures should you try
`dtoverlay=vc4-kms-v3d,cma-256` (or `cma-192`); only if the system is short of *normal* memory and CmaFree stays high
try `cma-128`. Untested on the device.

**Quiet boot** (`--quiet-boot`) adds `quiet loglevel=3 logo.nologo vt.global_cursor_default=0` to `cmdline.txt`
and `disable_splash=1` to a marked block in `config.txt`; `--undo-quiet-boot` removes exactly what it added. The
originals are kept once as `*.piden-bak`.

### Swap

With 512 MB, a build or a big game benefits from compressed RAM swap. Recent Raspberry Pi OS images ship `rpi-swap`
(zram) already; the installer looks at `swapon --show`, and **only if there is no swap at all and `rpi-swap` is not
installed** it installs `systemd-zram-generator` (in Debian 13) and writes `/etc/systemd/zram-generator.conf` with
`zram-size = ram / 2`. Untested on the device; whether your image already has swap is something I could not check.

### Overclock presets

| Preset | Settings (in an `[all]` block at the end of `config.txt`) |
|---|---|
| stock | nothing |
| mild | `arm_freq=1200`, `over_voltage=2` |
| fast | `arm_freq=1300`, `over_voltage=4` |

Stock is 1000 MHz (`arm_freq` 1000, `over_voltage` 0), per the overclocking page of the official documentation
(source: `documentation/asciidoc/computers/config_txt/overclocking.adoc` in
https://github.com/raspberrypi/documentation, read 2026-12-08). The same page says the permanent overclock bit is set
when `force_turbo=1` is combined with an `over_voltage` above 0, and that `over_voltage` values above 6 are only
allowed with `force_turbo=1`. PiDen never sets `force_turbo` and never goes above `over_voltage=4`, so the presets do
not set that bit. The firmware throttles the CPU from 80 C and drops the overclock on under-voltage.
There is no official "stable" figure: community reports put most Zero 2 W boards at 1.2-1.3 GHz with a heatsink, but
silicon varies, and a board that crashes or corrupts the card at a preset needs a lower one. Untested on the device.
Choosing a preset takes effect after a reboot; `stock` removes the block.

## 8. Update and uninstall

- **Update**: the menu's Update screen (or the web page) runs `git fetch` of the configured branch, fast-forwards (your
  local edits of tracked files are put aside, never merged), runs `make`, runs `install.sh --post-update`, restarts
  the menu. Your settings, ROMs and saves are never touched. If it says the helper changed, run `~/PiDen/install.sh`
  over SSH. Manual: `cd ~/PiDen && git pull && make && ./install.sh`.
- **Uninstall**: `~/PiDen/install.sh --uninstall`. It removes the services, helper, sudoers file, udev rule and the
  overclock block. It keeps `~/.config/piden` (settings), `~/.local/share/piden` (ROMs, game programs, saves, logs)
  and the checkout; it prints these paths. Bluetooth settings (backup `/etc/bluetooth/main.conf.piden-bak`), zram,
  group memberships and quiet boot stay; undo quiet boot with `--undo-quiet-boot`.

## 9. Troubleshooting

**Black screen / the menu does not appear**
- From SSH: `systemctl status piden` and `journalctl -u piden -b --no-pager | tail -50`.
- `ls /dev/dri/` must show `card0` (or `card1`). If not, the graphics driver is not loaded:
  `grep -n dtoverlay /boot/firmware/config.txt` must show an active `dtoverlay=vc4-kms-v3d` (not `vc4-fkms-v3d`);
  fix, reboot. `dmesg | grep -i -E 'vc4|drm'` shows driver errors.
- "Permission denied" opening `/dev/dri/card0`: `id` must list `video` and `render`. The services pick up new groups
  when restarted: `sudo systemctl restart piden`.
- The service restarts every two seconds with a game or SDL error: read the lines above in the journal; run
  `~/PiDen/bin/piden-ui` by hand from SSH after `sudo systemctl stop piden` to see it directly.
- No monitor attached at boot, or one that wakes late: restart the menu once, `sudo systemctl restart piden`.

**Login prompt instead of the menu on the screen**: `systemctl status getty@tty1 piden`. If `piden` is not enabled,
run `~/PiDen/install.sh`. If you need the old console back temporarily: `sudo systemctl stop piden; sudo systemctl start getty@tty1`.

**No sound**: `aplay -l` must list the HDMI card (`vc4-hdmi`). Test `speaker-test -t sine -c 2 -D default` after
`sudo systemctl stop piden`. The TV must be set to the HDMI input and unmuted; some TVs and adapters drop HDMI audio.
Bluetooth headphones are not supported (section 7).

**A controller is not found**
- `ls /dev/input/by-id /dev/input/event*`; for Bluetooth `bluetoothctl devices Connected` and `bluetoothctl info MAC`.
- Wired pad on a Zero: use the data USB port with an OTG adapter, not the power port.
- Paired but dead: remove it (`bluetoothctl remove MAC`), switch the pad off, pair again. Xbox pads: update the
  firmware (on a PC/console), see section 6.
- `rfkill list` must not show Bluetooth blocked; `sudo rfkill unblock bluetooth`.
- Unknown pad: use *Map a controller* in the menu.

**Under-voltage or throttling** (stutter, a lightning-bolt look in the log): `vcgencmd get_throttled`. `0x0` is clean.
Bit 0 (`0x1`) under-voltage now, bit 1 (`0x2`) frequency capped, bit 2 (`0x4`) throttled, bit 3 (`0x8`) soft temperature
limit; bits 16-19 are the same "has happened since boot". Under-voltage: better supply and cable. Temperature
(`vcgencmd measure_temp`): add a heatsink, drop the overclock, use a smaller render size.

**Web remote does not open**: `systemctl status piden-web`, `journalctl -u piden-web -b`. It answers only to an IP
address, `localhost` or a `.local` name in the address bar. Port 8080 if 80 was taken (`ss -ltnp`).

**Wi-Fi**: `nmcli device status`, `nmcli radio wifi on`; set the country with `sudo raspi-config` (Localisation) if the
radio is blocked.

**Out of memory / game killed**: check `free -m`, `swapon --show`; use a smaller render size; make sure nothing else is
running (`systemctl list-units --state=running`).

## 10. Tests that exist, and what is untested

Checked on a development machine: `install.sh` and `system/piden-root` with `bash -n` and shellcheck; the root helper
with `system/test-piden-root.sh` (overclock block editing on realistic `config.txt` files with `[cm4]`/`[all]`
sections, CRLF, no final newline, repeated application, preset switching, damaged markers, hostile arguments;
`self-update-system` against a temporary root with the validation rules). Not run on a Pi: the installer end to end,
the systemd units (tty1 takeover, KMSDRM, audio, port 80 binding, sudo from the sandboxed web unit), the udev rule,
Bluetooth configuration, zram, controllers, overclock presets, quiet boot.
