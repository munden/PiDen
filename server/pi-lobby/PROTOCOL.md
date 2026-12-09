# pi-lobby protocol, version 2

One TCP connection per player to `pi.munden.org:27007` (`TCP_NODELAY`). The server keeps the lobbies and relays
messages between the players of a match; it knows nothing about the game. Version 2 is not compatible with version 1
(nothing spoke version 1 outside tests). Every message, both ways:

```
u16 len      little-endian: number of bytes that follow (type + payload), 1..1400
u8  type
...payload   little-endian integers, fixed-size text fields padded with 0 (not necessarily 0-terminated)
```

Text from the network is reduced to printable ASCII by the server. Nothing is stored on the server's disk.

## Client to server

| type | name | payload |
|---|---|---|
| 1 | HELLO | `u8 proto (=2)`, `u32 build_id`, `char name[16]`, `char game[16]`. Must be first, within 5 s. `game` is the game id (`goldeneye`), 1..16 of `a-z 0-9 . _ -`. Only players with the same game and `build_id` see and join each other's lobbies. A wrong `proto` gets ERROR 2 and the connection is closed. |
| 2 | LIST | none. Answer: LOBBIES. |
| 3 | CREATE | `u8 max_players (2..4)`, `char title[24]`. The creator is the host. Answer: LOBBY. |
| 4 | JOIN | `u32 lobby_id`. Answer: LOBBY to everyone in it, or ERROR. |
| 5 | LEAVE | none. Leaves the lobby or the match. |
| 6 | SETTINGS | up to 128 opaque bytes. Host only, while the lobby is open. Stored and sent to everyone in LOBBY. |
| 7 | READY | `u8 ready`. |
| 8 | START | none. Host only, needs 2+ players, everyone but the host ready. Everyone gets START. |
| 9 | BCAST | 1..1200 opaque bytes. Host only, during a match. Relayed to every other player as RELAY (kind 0). |
| 10 | END | none. Host only: the match is over, the lobby opens again (ready flags cleared). Everyone gets ENDED, then LOBBY. |
| 11 | PING | `u32 token`. Answer: PONG. Send one at least every 10 s; a connection silent for 30 s is closed. |
| 12 | TO | `u8 player`, then 1..1200 opaque bytes. Host only, during a match. Relayed to that one player as RELAY (kind 1). Per-recipient state needs this. |
| 13 | TOHOST | 1..1200 opaque bytes. Non-host players only, during a match. Relayed to the host as RELAY (kind 2). |

A message a client may not send (BCAST or TO from a non-host, TOHOST from the host) is answered with ERROR 7.

## Server to client

| type | name | payload |
|---|---|---|
| 64 | WELCOME | `u8 proto`, `u32 client_id` |
| 65 | ERROR | `u8 code`, then text (rest of the message). Codes: 1 bad message, 2 wrong version, 3 server full, 4 no such lobby, 5 lobby full, 6 match already running, 7 not allowed, 8 too many lobbies, 9 slow down (rate limit), 10 unknown game id |
| 66 | LOBBIES | `u8 n`, then n x { `u32 id`, `u8 players`, `u8 max`, `u8 state (0 open, 1 playing)`, `char title[24]`, `char host[16]` }. At most 20, only those of the sender's game and build. |
| 67 | LOBBY | `u32 id`, `u8 your_slot`, `u8 host_slot`, `u8 max`, `u8 state`, `u8 n`, n x { `u8 slot`, `u8 ready`, `char name[16]` }, `u8 settings_len`, settings. Sent whenever anything in the lobby changes. Slots are 0..max-1 and may have gaps. |
| 68 | START | `u32 seed`, `u8 players`, `u8 your_player (0..players-1)`, `u8 host_player`, `u8 settings_len`, settings. Players are numbered in slot order without gaps; this number is the "player" in RELAY, TO and DROP. |
| 69 | RELAY | `u8 from_player`, `u16 seq`, `u8 kind (0 broadcast, 1 to you, 2 to host)`, then the sender's bytes. `seq` counts the sender's relayed messages (wraps at 65536); gaps show loss on the server's side (a connection dropped) and let a receiver discard reordered ones if it ever matters (TCP never reorders). |
| 70 | DROP | `u8 player`: that player left or lost the connection during the match |
| 71 | PONG | `u32 token` |
| 72 | ENDED | none |

## Rules

- If the host leaves an open lobby, the lowest remaining slot becomes host.
- If the host leaves or drops during a match the match ends for everyone (ENDED, then LOBBY): the host is the
  authority and nobody else has the state. If a client leaves, the others get DROP; with fewer than two players left
  the match ends.
- A lobby with nobody in it is removed.
- Flood limits per connection: relay traffic (BCAST, TO, TOHOST, PING) 200 messages/s and 150 KB/s with a burst of one
  second; lobby management (LIST, CREATE, JOIN, LEAVE, SETTINGS, READY, START, END, HELLO) 10/s with a burst of 30
  (ERROR 9 once per burst). Messages over the limit are dropped; more than 100 drops within 10 s close the connection.
- Other limits: 128 connections, 8 per address, 32 lobbies, 1400-byte messages, HELLO within 5 s, 30 s of silence
  closes the connection, a connection that does not read (64 KB queued for it) is closed.
