# The web remote

`python3 -s -m piden.web` (started by `system/piden-web.service.in`, `PYTHONPATH` = the repository root) serves a
page from `web/` and a JSON API under `/api/`, so a phone or PC on the same network can use the PiDen: see what is
running, steer with an on-screen N64 controller, start games, change picture size and mods, add ROMs and
packages, and manage Wi-Fi, Bluetooth, speed, updates and power. Standard library only (Python 3.11+),
`ThreadingHTTPServer`, daemon threads. The contract for the channel to the menu / game is in
`ARCHITECTURE.md` ("Remote channel", "Web remote", "The UI and a running game").

Modules: `piden/web.py` (server, request checks, static files, WebSocket loop, `main`), `web_api.py` (endpoints,
jobs), `web_remote.py` (fifo, state files, way back to the menu, preview, the pad hub), `web_auth.py` (Host and
Origin checks, PIN sessions, rate limit), `web_ws.py` (RFC 6455 frames). Page: `web/index.html`, `app.js`,
`app.css`, `icon.svg`.

## Starting and stopping

- Port: config `web_port` (default 80). If binding fails (no permission, in use) it falls back to 8080. The port
  actually used is written to `PIDEN_RUN/web.port` (`piden.system.web_url()` reads it) and removed on exit.
- SIGTERM / SIGINT: stops serving, sends `P N` for every pad a browser still holds, removes `web.port`, exits 0.
  Exit code 1 only when no port could be bound (systemd then retries).
- `web_enabled = 0`: the process stays up and answers **every** request with a 503 page saying the remote is
  switched off. It does not exit: the unit has `Restart=always`, so exiting would only cause a restart loop every
  2 s. The setting is read live (cached 1 s), so switching it back to 1 works without restarting the service.
- Memory: about 20 MB resident idle (see Measurements), no busy loops (the pad scheduler thread sleeps until the
  next deadline; `serve_forever` wakes twice a second).

## Security

- **Host header** (DNS rebinding): only an IPv4/IPv6 literal, `localhost`, a single-label name, or `*.local`,
  `*.lan`, `*.home.arpa`. Anything else is answered `421`. Applies to pages, API and WebSocket.
- **CSRF**: every POST needs `Content-Type: application/json` (uploads: `application/octet-stream`, zip or gzip
  types), which a cross-site form cannot send. Any request (GET too) with an `Origin` (or, without it, a
  `Referer`) that does not equal `Host` is refused with 403; `Origin: null` is refused. Other methods get 405.
  The WebSocket handshake follows the same rules.
- **PIN**: when config `web_pin` is set, every API call, the WebSocket and `/covers/` need the cookie
  `piden_session` (random 24-byte token kept in memory, `HttpOnly; SameSite=Strict; Path=/`, 7 days). The page
  files themselves are public (they hold no data); `GET /api/auth` and `POST /api/login` work without a session.
  Constant-time compare. Five wrong PINs in 60 s from one address lock that address out for 60 s (429 with
  `Retry-After`, the right PIN is refused during the lockout). Changing or removing the PIN ends all sessions;
  the browser that changed it gets a new cookie. The config API never returns the PIN, only `pin_set`.
  Sessions and failure counters live in memory only: a restart logs everyone out.
- **Static files**: an allow-list built once at start from the regular, non-symlink, non-hidden files under
  `web/` with a known extension. Paths containing `%`, `..`, `//`, `\`, NUL are 404 before the lookup. Covers are
  served only as `/covers/<id>.png` with `<id>` matching the game id pattern, from `games/<id>/cover.png`.
- **Limits**: request line 8 KB, headers 16 KB, JSON bodies 64 KB, chunked requests refused (501), 40
  simultaneous connections, 8 WebSockets, WebSocket frames 4 KB, one upload at a time (600 MB).
- **Headers**: `X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`,
  `Cache-Control: no-store` on API responses, and a CSP of `default-src 'none'; script-src 'self'; style-src
  'self'; img-src 'self' data: blob:; connect-src 'self' ws://HOST wss://HOST; ...` (no inline script or style;
  the page sets styles through the CSSOM only). Error text is JSON, never reflected as HTML; the page inserts data
  with `textContent` only.
- Lines going to the fifo are rebuilt from parsed numbers; user text never reaches the fifo except a game id that
  passed the id pattern and exists.

## API

All JSON. Errors: `{"error": "message"}` with a 4xx/5xx status (`PidenError` -> 400, unknown game -> 404, missing
tool -> 503, unexpected -> 500 with a generic message). Slow calls answer 200 with `{"id","kind","state":"done",
"result"}` when they finish within a wait, else 202 with `state: "running"`; poll `GET /api/jobs/ID` until
`state` is `done` or `error`.

| Call | What |
|---|---|
| `GET /api/auth`, `POST /api/login {pin}`, `POST /api/logout` | PIN session (public) |
| `GET /api/state` | `screen` (`menu`, `game`, `off`), `game {id,name}`, `pid`, `url`, `version`, `wifi`, `temp`, `player_name`, `preview_enabled`, `input_ok`. Cheap: slow values are refreshed in the background |
| `GET /api/games`, `GET /api/games/ID` | list (with `cover`); info + `res` list + `mods` |
| `POST /api/games/ID {res?, filter?, mod?, on?, mods?{id:bool}}` | set picture size, filter, mods; writes `reload` |
| `POST /api/launch {id}` | writes `launch ID`; 409 when a game runs or the game is not ready, 503 when the menu is not running |
| `POST /api/exit` | writes `q` **and** sends SIGUSR1 to `ui.pid` after checking `/proc/PID/exe` or argv[0] is `piden-ui` (pids <= 1 never signalled) |
| `POST /api/pad {client?, pad, lx, ly, rx, ry, lt, rt, held}` or `{pads:[...]}` / `{lines:["p ...","h"]}` | virtual controller state(s); `{"lines":["h"]}` is a heartbeat |
| `POST /api/pad/release {client?, pad: 0..3 or "all"}` | writes `P N` for the pads this client holds |
| `WS /ws` | the same lines as text frames (below) |
| `GET /api/frame.bmp?w=320|480|640` | asks for `s W`, returns the latest `frame.bmp`; 403 when `remote_preview` is 0; 404 when there is none |
| `POST /api/upload?name=FILE` | streams the body (octet-stream) into `PIDEN_DATA/.upload-XXXX/`, installs, removes the temp dir, writes `reload` |
| `GET /api/roms` | roms with `game`, `game_name`, `label`, `sha1` |
| `GET /api/jobs/ID` | job view |
| `GET /api/wifi` (status, last scan, `scanning`), `POST /api/wifi/scan`, `POST /api/wifi/connect {ssid,psk}`, `POST /api/wifi/forget {ssid}` | Wi-Fi; scan and connect are jobs |
| `GET /api/bt` (status, devices, `found`, `scanning`), `POST /api/bt/scan {seconds 2..30}`, `/pair`, `/connect`, `/remove {mac}`, `/power {on}` | Bluetooth; scan, pair, connect, remove are jobs, one at a time per kind (409 when busy) |
| `GET /api/update` (cached 60 s, `?fresh=1`), `POST /api/update/apply` (202), `GET /api/update/log?since=N` | update; apply runs `piden.update.apply()` in a thread, refused (409) while a game runs |
| `GET/POST /api/config` | `player_name`, `home_combo` (list or comma text), `home_hold_ms`, `remote_preview`, `ui_scale`, `web_pin`; anything else (port, enabled, update remote) is refused; writes `reload` |
| `GET /api/oc`, `POST /api/oc {preset}` | presets with detail; `reboot_required` in the answer |
| `GET /api/bindings?scope=`, `POST /api/bindings {scope, action, sources}` or `{scope, reset:true}` | bindings, returns the effective list |
| `POST /api/sys {action}` | `reboot`, `poweroff`, `restart-ui` (synchronous; errors come back as JSON) |
| `GET /api/sysinfo` | `info` rows, `temp`, `version` |

### Pad lines and the WebSocket

A text frame holds up to 32 lines, each `p N lx ly rx ry lt rt HELD`, `P N`, or `h` (heartbeat), exactly the
lines of the contract. Values are clamped (`HELD` masked to 15 bits) and re-formatted before they reach the fifo;
other lines (`q`, `launch`, ...) are never forwarded. Client frames must be masked; text only; no fragmentation;
a violation closes with 1002 (protocol), 1003 (binary / fragments), 1007 (bad UTF-8), 1008 (more than 20 invalid
lines), 1009 (over 4 KB). Ping is answered with pong. The server sends nothing else.

Per client (one WebSocket, or one `address/client-id` for POSTs) the hub guarantees:

- at most ~60 lines/s (token bucket, burst 6). Excess `p` lines for a pad are **coalesced**, not dropped: the
  newest state always arrives, so throttling cannot leave a button held;
- `P N` is sent for every pad a client holds when it disconnects (any way), when the server stops, or when it
  has sent nothing (not even `h`) for 2 s. The page therefore sends `h` every 700 ms while it has a pad;
- `P N` from a client only releases a pad that client was the last to drive.

### Preview

`GET /api/frame.bmp` mirrors the old pgweb: write `s W`, serve the file `frame.bmp` (24-bit BMP, renamed into
place by the writer). Asking is limited to every 80 ms; if the file is older than 1.5 s the request waits up to
0.35 s for a fresh one; at most two requests are served at once. Widths 320 / 480 / 640 (the contract also allows
960; not offered to keep traffic small: a 640 px BMP is about 0.7-0.9 MB). Under `PIDEN_FAKE=1` with no
`frame.bmp` a synthetic gradient is served so the page can be developed without a menu.

### Upload

Extensions `.z64 .n64 .v64 .rom .zip .tar.gz .tgz` only; the name is reduced to `[A-Za-z0-9._-]`, no path.
`Content-Length` is required (411 otherwise); over 600 MB is 413 and the connection is closed without reading the
body; less than the file plus 64 MB of free space in `PIDEN_DATA` is 507. The body is copied in 64 KB chunks to a
temp directory inside `PIDEN_DATA`, then `piden.roms.install()` runs in a job. The answer waits up to 20 s and
returns the result (`kind`, `file`, `game`, `game_name`, `label`, `converted`, `message`); a longer install
returns 202 and a job id. A `.zip` must contain exactly one ROM file (ignoring `__MACOSX` and dot files); it is
streamed out under a sanitised name, never by the stored path, with a 128 MB cap against zip bombs. The temp
directory is always removed, also after errors and cut-off uploads.

## The page

Mobile-first dark page (`#101218`, text `#C8CCD4`, accent `#FFB347`), no framework, no external requests.

- **Controller** (landscape phones: header shrinks, the controller fills the screen and the preview becomes a
  faded backdrop): analog stick (full range, small dead zone, circular clamp, returns to centre), D-pad (diagonals),
  A, B, Start, Z, L, R and four C buttons. Pointer events with one tracked pointer per finger (`pointerId`):
  several buttons at once, sliding from one button to another works, the stick keeps its finger. Haptic tick through
  `navigator.vibrate` where it exists. `touch-action: none` and no selection on the controller. Full-screen toggle
  (hidden where the browser cannot, e.g. iPhone Safari). Player selector 1-4 = which virtual controller this browser is.
  Mapping, as a real pad under the default bindings: A -> A bit, B -> X bit, Z -> left trigger, R -> right
  trigger, L -> BACK bit, Start -> START, C buttons -> right stick axes (up = -y), D-pad bits, stick -> left stick
  (y positive = down).
- **Keyboard** (only on the Controller tab, never while typing in a field): arrows -> stick; the other keys follow
  the effective `key.*` bindings (fetched from `/api/bindings`, SDL key names mapped to `KeyboardEvent.code`;
  defaults X = A, C = B, Z, A = L, S = R, T/G/F/H = D-pad, I/K/J/L = C); Enter = A while the menu is on screen and
  Start while a game runs; Backspace and Escape = B.
- **Gamepads** through the Gamepad API (standard mapping only): pad k of the browser drives virtual controller
  (player + k) mod 4. Touch, keyboard and gamepads for the same controller are merged (held bits OR-ed, the
  larger axis wins) before a line is sent, so they never fight.
- Pads are released when the tab is hidden, on page hide, on switching tab or player.
- **Games**: cover, status, Play (only when the menu owns the screen and the game is ready), options: ROM status
  with an Upload button when it is missing, picture size (Native / 16:9 / 4:3 groups), smooth or sharp pixels,
  modifications (unavailable ones greyed with the reason).
- **Files**: drag-and-drop or picker, one progress bar per file (XHR upload progress), a message saying which game
  the ROM was recognised as, list of ROMs, "only upload ROMs you own".
- **Settings**: Wi-Fi (with the warning that changing network can cut this connection, a confirmation before joining),
  Bluetooth, player name, ways back to the menu and hold time, preview on/off, PIN, speed presets with a reboot
  prompt, update with live log, system info, restart menu / restart Pi / shut down (confirmation each).
- Errors show as toasts; if `/api/state` fails twice a banner says the connection is lost and polling continues
  every 2 s. Preview defaults to on in the menu and off while a game runs (to save CPU); the choice is remembered.

## Tests and checks

`python3 -m unittest discover -s tests` runs `tests/test_web.py` (89 tests): real server on an ephemeral port,
`PIDEN_FAKE=1`, temp `PIDEN_*` directories, a reader on a real fifo, a hand-written WebSocket client. Covers the
allow-list and traversal attempts, Host and CSRF rules, PIN flow and lockout (injectable clock for the limiter),
state, games and settings round trips, launch / exit (the name check is `web_remote.UI_NAME`; the test signals a
dummy process), pad lines over POST and WebSocket (masked frames, ping, violations, release on disconnect and on
silence), the hub's throttling, uploads in all three byte orders, zip, package, hostile names and limits, jobs, the
frame endpoint with a fake writer, the update log, SIGTERM exit and the port file.

The browser check (Chromium through Playwright, phone portrait 390x844, landscape 844x390, desktop 1280x800) is a
throw-away script and is not part of the repository: it starts the server, drives the controller with real
multi-touch (`Input.dispatchTouchEvent`), checks the lines that arrive on the fifo, uploads a ROM through the file
input, walks every tab, and fails on any console error, CSP violation, failed request or horizontal overflow.

Measured on a PC (x86_64, Python 3.13, `PIDEN_FAKE=1`): 20 MB resident idle, 21-22 MB after 300 state calls, 100
640x480 previews and a 3000-line WebSocket burst; `GET /api/state` 0.15 ms median on a kept-alive connection (0.9
ms with a new connection); zero CPU ticks over 5 s with a pad connected. On a Zero 2 W expect several times slower.

## Not tested on a real device

Everything above ran on a PC. Untested on the device: the page on real Safari iOS / Chrome Android (touch feel,
haptics, full screen, WebSocket through the phone's network stack, the Gamepad API with real pads), the real menu
reading the fifo and honouring `s W`, SIGUSR1 against a real `piden-ui`, binding port 80 through
`AmbientCapabilities`, memory and CPU on the Pi next to a running game, Wi-Fi and Bluetooth calls (only the fake
backends were used), and the update with a real checkout.
