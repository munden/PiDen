# Online play (GoldenEye deathmatch): design, partly built

Status: lobby, match start, input/pose/health/death/respawn/score mirroring and match end work between two x86_64 instances (untested on the device). Wire formats as built: `PKT_INPUT` client to host, 30 bytes at about 20 Hz (kind, seq, ack, buttons, stick x/y, x y z theta verta as floats, flags); `PKT_SNAP` host broadcast at about 15-20 Hz (kind, seq, host ms, player count, game-over flag, then per player 28 bytes: buttons, stick, five floats, health and armour in 1/200, flags, pad; then an n by n kill matrix); `PKT_END` when the host sees game over. Measured on loopback: host about 1.1 KB/s up, client about 0.65 KB/s up, tick work 27 to 58 us. Not yet measured: 3 and 4 players, latency, Pi CPU. Known problems: end-of-match score numbers are garbage; no pause online; the death screen needs about 8 s before the respawn press counts.

Status: **design only**. The server (`server/pi-lobby/`, protocol v2) is written and tested. The in-game lobby and
the match are not written yet, so nothing here has run in the game, and the feature word `net` is not set by
`games/goldeneye/build.sh`. Everything below the "Server" section is a plan, not a description of working code.
Untested on the device.

## Goals and limits

- 2 to 4 players over the internet, Pi Zero 2 W as a comfortable client (no accounts, a name only), through
  `pi.munden.org:27007`.
- Deathmatch only; level, scenario, weapon set, time and score limit and characters chosen by the host.
- Every machine shows its own player full screen (no split screen online).

## Why not lockstep

GoldenPi is not frame-deterministic (floating point, wall-clock timers, `osGetCount`, different ABIs on x86 and
aarch64), and its own `net.c` is a lockstep input-exchange client that assumes identical simulations. Running it on a
Pi Zero 2 W against an x86 host would desync within seconds. The design is therefore **host-authoritative state
mirroring**, which also tolerates the different float behaviour of the machines.

Reuse of upstream code, evaluated: `port/src/net.c` and `net.h` give a TCP client (connect, framing, the old v1
lobby messages) that we can borrow the socket and framing code from. The lockstep layer and the v1 lobby messages are
not usable. So: transport reused in spirit, protocol and game logic written fresh.

## Roles

- **Server (pi-lobby):** lobby list, ready flags, relay. Knows nothing about the game. Match-blind. See
  `server/pi-lobby/PROTOCOL.md`.
- **Host:** one of the players. Runs the full game simulation for its own player, receives every client's pose and
  fire events, and is the authority for **damage, death, respawn, pickups, score and match end**.
- **Client:** moves its own player locally (client-authoritative movement, so there is no lag in controls), sends its
  pose and shots to the host, and shows the others as interpolated puppets. Its health, ammo, score and the match
  clock come from the host.

Client-authoritative movement allows speed or position cheating. This is accepted: friends' games, no ranking, no
accounts. The host can still reject impossible moves (speed limit check) later; not planned for the first version.

## Tick rates

| Stream | Rate | Direction |
|---|---|---|
| POSE (own position, aim, weapon, flags) | 20 Hz | client to host (TOHOST) |
| SNAPSHOT (all players' poses plus per-player state) | 20 Hz | host to each client (TO, per recipient, since each gets its own health and ammo) |
| EVENT (shots, hits, deaths, pickups, chat-free) | on occurrence, reliable (TCP) | both ways |
| PING | every 2 s inside a match (server idle limit is 30 s) | both |

TCP is used throughout (`TCP_NODELAY`); it gives order and delivery, at the price of head-of-line blocking on a lossy
link. Acceptable for a first version; stale POSE packets are skipped by sequence number (`RELAY.seq`) when they pile
up.

## Packets (inside RELAY, after the sequence number)

All little-endian. The first byte is the message kind.

```
1 POSE      u8 kind, u32 client_tick, i32 x,y,z (game units, 1/16), i16 yaw, i16 pitch (65536 = 360 deg),
            i16 vx,vz, u8 weapon, u8 flags (crouch, firing, reloading, aiming, dead)         ~ 28 bytes
2 FIRE      u8 kind, u8 weapon, i32 origin xyz, i16 yaw, i16 pitch, u32 client_tick           ~ 20 bytes
3 SNAPSHOT  u8 kind, u32 host_tick, u8 n, n x { u8 player, same fields as POSE, u8 health, u8 armor },
            then own ammo[2], score table (u8 kills, u8 deaths per player), u16 seconds left  ~ 30 + 30 n bytes
4 EVENT     u8 kind, u8 type (hit, kill, respawn, pickup, spawn_prop, match_end), type-specific payload, <= 24 bytes
5 BYE       u8 kind (client leaving cleanly)
```

Estimated bandwidth for 4 players: a client sends ~28 B x 20 Hz = 0.6 KB/s and receives ~120 B x 20 Hz = 2.4 KB/s
(TCP/IP headers add about 40 bytes a packet: roughly 3 + 2 KB/s). The host sends 3 x 2.4 KB/s and receives 3 x 0.6 KB/s.
**Estimates, not measurements.**

## What is authoritative

- Movement: the owner of the player.
- Shots: a client sends FIRE; the host replays the ray against the host's world (level collision) and its own copy of
  every player's last known position (a short rewind by the sender's reported latency is a possible refinement, not
  planned) and applies damage. Clients show shot effects immediately (muzzle flash, sound) and wait for the host's
  hit/kill EVENT for health and score.
- Health, armor, ammo of pickups, death, respawn point and time, score, time and score limit, end of match: host.
- Props the engine spawns (dropped weapons, destroyed items): host announces them in EVENTs; clients do not simulate
  their own.

## Interpolation

Remote players are drawn from the last two snapshots with a fixed delay of two snapshot intervals (100 ms),
linear on position, shortest-arc on yaw. A puppet that has not been updated for 1 s freezes; for 5 s it is removed
as disconnected. The local player is never corrected, except on respawn (host-given position).

## Joining, leaving, host leaving

- Lobby: the player enters a name (`PIDEN_PLAYER_NAME`, default `PLAYER`), connects to `GE_NET_HOST:GE_NET_PORT`
  (defaults `pi.munden.org`, 27007), lists open games, creates one (title, max players 2 to 4, settings) or joins
  one, toggles ready; the host starts when at least one other player is ready. All text and settings errors are
  shown on screen in plain words; the lobby is controller-only.
- Match settings (the 128-byte settings blob in the server's SETTINGS): level, scenario (deathmatch only at first),
  weapon set, time limit (minutes), score limit (kills), characters (one head per player, chosen by the owner).
- Build id: a hash of the program's GoldenPi commit and the PiDen overlay version. The server only shows lobbies of
  the same game id (`goldeneye`) and build id, so mismatched programs never meet.
- A client that leaves: the others get DROP; its player is removed from the match and its score kept in the table.
  With fewer than two players left the match ends.
- The host leaves or loses its connection: the match ends for everyone (the server sends ENDED and the lobby opens
  again). There is no host migration: the host has the only copy of the state.
- Late joining is not supported (the server refuses JOIN while a match runs).

## Limits

- 4 players, one level at a time, no spectators, no voice or text chat.
- The Pi Zero 2 W has to run the game at 426x240 or lower and the network code at about 20 Hz; the network work per
  frame is small (a few hundred bytes), but frame rate is the limit, not bandwidth.
- A host on a slow Pi limits everybody; hosting also needs the host's frame rate to stay near 20+ so that snapshots
  arrive at 20 Hz.
- Server cost: one small droplet (a 512 MB machine is enough). Memory under 10 MB, traffic a few KB/s per player.

## Privacy

No accounts, no passwords, no persistent identifiers. The server sees the player's name, the IP address of the
connection and the game/build id while connected. It keeps no files and no logs of who played (the systemd unit logs
only start and stop messages; verbose logging is off by default). Names are reduced to printable ASCII.

## Open decisions for the implementation

1. Engine seam: remote players need engine player structs on the host (seats) and puppets on clients, drawn by the
   engine's own player/prop code. Plan: use the engine's multiplayer stage with N player structs, drive remote seats
   through the joy playback seam on the host, and show the local view only (a small patch to the viewport code in
   `ports/goldeneye/patches/`).
2. Start of a match from port code, bypassing the MP menu: set the front.c globals and call
   `frontChangeMenu(MENU_RUN_STAGE, 1)`.
3. Where to apply SNAPSHOT puppets: after the engine's player update, before rendering.

These are researched (see the notes in the report) but not implemented.
