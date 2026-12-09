# pi-lobby

The lobby and relay server for network play between Pis (GoldenEye deathmatch first). It runs on the droplet behind
`pi.munden.org`, TCP port 27007. It keeps the list of open games and passes the players' button presses to each other
during a match. It stores nothing: no accounts, no files, no logs of who played. Protocol: `PROTOCOL.md`.

## Install or update (DigitalOcean web console, as root)

```sh
curl -fsSL https://raw.githubusercontent.com/munden/pi-games/claude/great-franklin-wi51lr/server/pi-lobby/install.sh | sh
```

That builds `pilobby.c` (one C file, no libraries) and runs it as the service `pilobby`, as its own unprivileged user,
restarted automatically and at boot. If the droplet has a DigitalOcean cloud firewall, allow inbound TCP 27007 there.

```sh
systemctl status pilobby          # is it running
journalctl -u pilobby -n 50       # what it said
systemctl restart pilobby         # restart (running matches end)
```

Limits built in (protocol version 2, see `PROTOCOL.md`): 128 connections, 8 per address, 32 games, 4 players a game,
1400 bytes a message (1200 relayed), HELLO within 5 s, silent connections closed after 30 s, per-connection flood
limits (200 relayed messages/s and 150 KB/s, 10 lobby commands/s). Only players with the same game id and game build
see each other's games. The host is the authority in a match; if it leaves, the match ends.

Memory use is a few MB (128 x 64 KB output buffers); the load is dominated by relayed traffic: a four-player match is
an estimate (not measured yet), a few tens of KB/s per player through the server, so the smallest droplet carries dozens of matches.

## Test

```sh
cc -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -o pilobby-asan pilobby.c
python3 tests/test_pilobby.py --server ./pilobby-asan        # 72 checks, every message, abuse and flooding
cc -g -O1 -o pilobby pilobby.c && python3 tests/test_pilobby.py --server ./pilobby --valgrind
```

Status: both runs above pass on a development machine (x86_64). Not yet run on the droplet; `install.sh` is
unchanged apart from the version and is untested on the droplet.
