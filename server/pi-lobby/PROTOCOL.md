# pi-lobby protocol, version 1

One TCP connection per player to `pi.munden.org:27007` (`TCP_NODELAY`). The server keeps the lobbies and relays the
players' inputs during a match; it knows nothing about the game. Every message, both ways:

```
u16 len      little-endian: number of bytes that follow (type + payload), 1..1024
u8  type
...payload   little-endian integers, fixed-size text fields padded with 0 (not necessarily 0-terminated)
```

## Client to server

| type | name | payload |
|---|---|---|
| 1 | HELLO | `u8 proto (=1)`, `u32 build_id`, `char name[16]`. Must be first. Only players with the same `build_id` see and join each other's lobbies (the game needs identical builds to stay in step). |
| 2 | LIST | none. Answer: LOBBIES. |
| 3 | CREATE | `u8 max_players (2..4)`, `char title[24]`. The creator is the host. Answer: LOBBY. |
| 4 | JOIN | `u32 lobby_id`. Answer: LOBBY to everyone in it, or ERROR. |
| 5 | LEAVE | none. Leaves the lobby or the match. |
| 6 | SETTINGS | up to 64 opaque bytes. Host only, while the lobby is open. Stored and sent to everyone in LOBBY. |
| 7 | READY | `u8 ready`. |
| 8 | START | none. Host only, needs 2+ players, everyone but the host ready. Everyone gets START. |
| 9 | INPUT | 1..256 opaque bytes. Only during a match. Relayed to the other players as INPUT. |
| 10 | END | none. Host only: the match is over, the lobby opens again (ready flags cleared). Everyone gets ENDED, then LOBBY. |
| 11 | PING | `u32 token`. Answer: PONG. Send one at least every 10 s; a connection silent for 30 s is closed. |

## Server to client

| type | name | payload |
|---|---|---|
| 64 | WELCOME | `u8 proto`, `u32 client_id` |
| 65 | ERROR | `u8 code`, then text (rest of the message). Codes: 1 bad message, 2 wrong version, 3 server full, 4 no such lobby, 5 lobby full, 6 match already running, 7 not allowed, 8 too many lobbies |
| 66 | LOBBIES | `u8 n`, then n x { `u32 id`, `u8 players`, `u8 max`, `u8 state (0 open, 1 playing)`, `char title[24]`, `char host[16]` } |
| 67 | LOBBY | `u32 id`, `u8 your_slot`, `u8 host_slot`, `u8 max`, `u8 state`, `u8 n`, n x { `u8 slot`, `u8 ready`, `char name[16]` }, `u8 settings_len`, settings. Sent whenever anything in the lobby changes. Slots are 0..max-1 and may have gaps. |
| 68 | START | `u32 seed`, `u8 players`, `u8 your_player (0..players-1)`, `u8 settings_len`, settings. Players are numbered in slot order without gaps; this number is the "player" in INPUT and DROP. |
| 69 | INPUT | `u8 player`, then the sender's bytes |
| 70 | DROP | `u8 player`: that player left or lost the connection during the match |
| 71 | PONG | `u32 token` |
| 72 | ENDED | none |

If the host leaves an open lobby, the lowest remaining slot becomes host. A lobby with nobody in it is removed. If the
host leaves during a match, the next player becomes host (and may send END).
