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

Limits built in: 128 connections, 8 per address, 32 games, 4 players a game, 1 KB a message, silent connections closed
after 30 s. Only players with the same game build see each other's games.

Status: tested on a development machine with scripted clients (create, join, settings, start, 2000 relayed inputs,
drop, host change, garbage input). Not yet run on the droplet, and no game talks to it yet.
