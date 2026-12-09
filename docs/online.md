# Online play (GoldenEye deathmatch): as built

Status: built and seen working on **x86_64 only** (two game instances on one PC, a local pi-lobby server, Mesa
software GL). **Untested on the device (Pi Zero 2 W)**, untested over a real network, untested with 3 or 4 players,
untested with added latency. `games/goldeneye/build.sh` lists the feature `net` because a two-player match was played
to its end and the failure cases below were seen; read "Known problems" before relying on it.

## What it does

With the mod "Online lobby" on (`GE_NET_HOST`, `GE_NET_PORT` default 27007, name from `PIDEN_PLAYER_NAME`, 15 characters
at most), press Y on the file/folder menu. The lobby screen connects to the server, lists open games (only games of
the same build), lets you create a game (2 to 4 players, level, length or score limit, weapon set, health; title
"<name>'s game"), join, mark ready, and lets the host start when everybody is ready. All machines then load the same
multiplayer level with N players; each machine shows one full-screen view of its own player. At the end, everybody is
back in the lobby. Messages are shown for: server unreachable, version mismatch, game full, game gone, host left (the
server hands the lobby to the next player, who gets a toast), kicked for flooding, connection lost mid-match.

## How it works

- **No lockstep.** The engine is not frame-deterministic, so every machine runs the whole engine with all players
  and the host's state is mirrored. Clients and server are the same program for every platform; the build id is
  fnv1a("goldeneye|v<NET_VERSION>|<rom id>"), not tied to the CPU.
- **Local player (all machines): predicted locally.** Movement, looking and the weapon animation run on your own
  machine with no delay. Your pose is client-authoritative: the host trusts it (cheating possible, accepted).
- **Other players: dead reckoning.** Their pads are fed from the last reported buttons and sticks, so they walk, fire
  and use doors through the engine's normal path; their position is blended toward the reported pose (alpha 0.35 per
  tick, snap beyond 160 units) and their angles follow the pose.
- **Decided by the host:** damage (a client's `record_damage_kills` does nothing), health, armour, death, the kill
  table, score and the end of the match. Clients apply health, armour, the dead flag and the kill matrix from the
  snapshot; a client's own death is started when the snapshot says dead, its respawn is its own button press (after
  the engine's death screen, about 8 s). A puppet still dead on a machine where the host says alive is respawned.
- **Simulated locally on every machine, not mirrored:** pickups (they disappear on all machines because the puppet
  walks over them, seen), doors, projectiles, explosions. This can drift (a rocket may land differently); weapon
  variety and explosions are **not tested**.
- No pausing online. The host sets game over; clients get `PKT_END` and show the score screen; leaving the score
  screen returns to the lobby.

## Wire format (inside the server's RELAY, protocol v2)

All little-endian.

- `PKT_INPUT` (client to host, TOHOST, about 20 Hz, 30 bytes): kind, u16 seq, u16 ack of the last snapshot, u16
  buttons, s8 stick x, s8 stick y, f32 x y z theta verta, u8 flags (bit 0 dead).
- `PKT_SNAP` (host, BCAST, about 15 Hz): kind, u16 seq, u32 host ms, u8 players, u8 game over, then per player 28
  bytes (u16 buttons, s8 x, s8 y, five f32 pose, u8 health*200, u8 armour*200, u8 flags (bit 0 dead, bit 1 present),
  u8 pad), then an n by n kill matrix of u8.
- `PKT_END`: the host saw game over.
- The server speaks START (seed, player count, your player, host player, 128 byte settings), LOBBIES, LOBBY,
  RELAY, DROP, ENDED, ERROR, PONG; see `server/pi-lobby/PROTOCOL.md`.

## Measured (loopback, x86_64, 2 players, one machine; not a network, not a Pi)

Host: 1.07 KB/s up, 0.73 KB/s down, 15 snapshots/s sent, 20 inputs/s received, network code per tick 10 to 27 us.
Client: 0.65 KB/s up, 1.13 KB/s down, 15 snapshots/s received, 20 inputs/s sent, 14 to 58 us per tick. Round trip to
the local server 10 to 20 ms. Puppet error is 0 on a still scene. Per extra player the host's snapshot grows by 28
bytes and its input traffic by about 0.65 KB/s (extrapolated, not measured). Pi CPU cost: not measured. Added latency
(100/250 ms): not measured.

## Seen working (x86_64, two instances)

Lobby flow and every screen above; both instances reach the level and move (positions agree within 1 unit); each
sees the other's body; punching damages and kills, the kill and score agree on both sides and on the score screen
(host 0, client 5); respawn on both sides; a weapon pickup disappears on both; a first-to-5 match was played to its
end and both returned to the lobby. Client killed mid-match: the host leaves the stage with "Everyone else left the
game." and is back in the lobby. Host killed mid-match: the client leaves with "The host left the game." and becomes
host of the lobby. Server killed in a lobby or mid-match: both show "Cannot reach the server" and B returns to the
game's own menu; the server restarted, retry reconnects. A client of another build sees an empty list and cannot join
(the server answers "that game is gone").

## Limits and known problems

- 4 players, one level at a time, no spectators, no chat. No late join. No host migration during a match (the match
  ends); in the lobby the server picks a new host.
- Not seen: 3 or 4 players, stalls and bursts of 1 to 2 s, weapon variety, explosions, latency, the Pi.
- The converter must emit the multiplayer stage setups (`Ump_setup*Z`); re-run `prepare-assets` after this update.
- Death screen delay is the engine's (about 8 s). Test hooks (`GE_NET_DEBUG`, `GE_NET_LOCALTEST`, `GE_NET_AUTO*`,
  `GE_NET_TEST_FLOOD`, `GE_NET_TEST_BUILD`) are for development; they do nothing unless set.
- Patches to GoldenPi's `src/` (hooks only): `ports/goldeneye/patches/0001..0003`.

## Privacy

No accounts, no passwords, no persistent identifiers. The server sees the player's name, the IP address of the
connection and the game/build id while connected. It keeps no files and no logs of who played. Names are reduced to
printable ASCII.
