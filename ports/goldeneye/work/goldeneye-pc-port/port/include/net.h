#ifndef PORT_NET_H
#define PORT_NET_H

/*
 * pi-lobby client, protocol v2 (see server/pi-lobby/PROTOCOL.md and docs/online.md).
 *
 * One TCP connection to the lobby/relay server (default pi.munden.org:27007). Plain BSD sockets, non-blocking,
 * TCP_NODELAY; the only blocking calls (name lookup + connect) run on a short-lived thread that is never joined by
 * the game thread (a stop or retry while it is still running abandons it).
 *
 * Everything is driven from ONE thread (the game thread) by calling netPump(): every frame in the menus and in a
 * match. Nothing here allocates after netStart() (fixed buffers). On Windows the client is compiled out.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bump on ANY change of the wire format between players (packet layouts in netmatch.c, the settings blob, the
 * relay kinds), and on any change of engine behaviour that makes two builds play differently. */
#define NET_VERSION       1

#define NET_NAME_LEN      16
#define NET_TITLE_LEN     24
#define NET_MAX_PLAYERS   4
#define NET_MAX_SETTINGS  128
#define NET_MAX_LOBBIES   20
#define NET_MAX_RELAY     1200

enum {
    NETC_OFF = 0,      /* no connection, nothing pending */
    NETC_CONNECTING,   /* resolving / connecting / waiting for WELCOME */
    NETC_ONLINE,       /* WELCOME received */
    NETC_ERROR         /* failed or lost; netErrorText() / netErrorKind() say why */
};

/* Why the connection ended (netErrorKind). */
enum {
    NETE_NONE = 0,
    NETE_UNREACHABLE,  /* name lookup / connect failed, or the connection was lost */
    NETE_TIMEOUT,      /* the server stopped answering */
    NETE_VERSION,      /* server refused our protocol version */
    NETE_FULL,         /* server full / too many connections */
    NETE_REFUSED,      /* other server refusal (unknown game, flood limit ...) */
    NETE_FLOOD         /* kicked: we sent too much too fast */
};

typedef struct NetLobbyInfo {
    uint32_t id;
    uint8_t  players, max, state;      /* state: 0 open, 1 playing */
    char     title[NET_TITLE_LEN + 1];
    char     host[NET_NAME_LEN + 1];
} NetLobbyInfo;

typedef struct NetMember {
    uint8_t slot, ready;
    char    name[NET_NAME_LEN + 1];
} NetMember;

typedef struct NetLobby {
    int      valid;                    /* 1 while we are inside a lobby */
    uint32_t id;
    uint8_t  yourSlot, hostSlot, max, state, n;
    NetMember m[NET_MAX_PLAYERS];      /* n entries, slot order */
    uint8_t  settingsLen;
    uint8_t  settings[NET_MAX_SETTINGS];
} NetLobby;

typedef struct NetStart {
    uint32_t seed;
    uint8_t  players, yourPlayer, hostPlayer, settingsLen;
    uint8_t  settings[NET_MAX_SETTINGS];
} NetStart;

/* kind: 0 broadcast from the host, 1 sent to us by the host (TO), 2 sent to the host by a client (TOHOST) */
typedef struct NetMatchSink {
    void (*onRelay)(int from, int kind, int seq, const uint8_t *data, int len);
    void (*onDrop)(int player);
} NetMatchSink;

typedef struct NetStats {
    uint64_t txBytes, rxBytes;         /* payload + 2 byte length framing, no TCP/IP headers */
    uint32_t txMsgs, rxMsgs;
    uint32_t rttMs;                    /* last PING/PONG round trip to the server; 0 = none yet */
    uint32_t rttMaxMs;                 /* max since netStart */
} NetStats;

/* --- connection ------------------------------------------------------- */
/* Begin connecting (returns at once). name <= 15 chars. Returns 0, or -1 with netErrorText() set. */
int  netStart(const char *host, int port, const char *name);
void netStop(void);                    /* close, state -> NETC_OFF */
int  netPump(void);                    /* service the socket; returns netState() */
int  netState(void);
const char *netErrorText(void);        /* valid in NETC_ERROR; "" otherwise */
int  netErrorKind(void);
int  netServerErrorCode(void);         /* the server's ERROR code that ended the connection, 0 if none */

/* Hash of everything that must match between players: game id, NET_VERSION, ROM id. NOT the program version
 * or the CPU: an x86 host and an aarch64 client of the same NET_VERSION meet. */
uint32_t netBuildId(void);

/* --- requests ---------------------------------------------------------- */
void netSendList(void);
void netSendCreate(int maxPlayers, const char *title);
void netSendJoin(uint32_t lobbyId);
void netSendLeave(void);               /* also forgets the local lobby */
void netSendSettings(const uint8_t *data, int len);
void netSendReady(int ready);
void netSendStart(void);
void netSendEnd(void);
void netSendBcast(const uint8_t *data, int len);              /* host only */
void netSendTo(int player, const uint8_t *data, int len);     /* host only */
void netSendToHost(const uint8_t *data, int len);             /* clients only */
void netFlush(void);                   /* try to write what is queued now (also done by every send and netPump) */
int  netTxQueued(void);                /* bytes waiting in the send queue (a stalled link shows here) */

/* --- state the server told us ------------------------------------------ */
const NetLobbyInfo *netLobbies(int *n);   /* last LOBBIES answer */
uint32_t netListSerial(void);             /* ++ on every LOBBIES */
const NetLobby *netLobby(void);           /* valid==0 when not in a lobby */
uint32_t netLobbySerial(void);            /* ++ on every LOBBY / leave */
uint32_t netClientId(void);
/* Non-zero once per event; the *Take functions clear the flag. */
int  netTakeStart(NetStart *out);         /* START message arrived */
int  netTakeEnded(void);                  /* ENDED message arrived */
int  netTakeServerError(int *code, char *text, int textLen); /* ERROR while ONLINE (lobby full, flood ...) */

void netSetMatchSink(const NetMatchSink *sink);
void netGetStats(NetStats *out);
uint64_t netNowUs(void);                  /* monotonic microseconds, the clock used by everything here */

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_H */
