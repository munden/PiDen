#ifndef PORT_NET_H
#define PORT_NET_H

/*
 * pi-lobby client (online deathmatch, see docs/online.md).
 *
 * One TCP connection to the lobby/relay server (default pi.munden.org:27007).
 * Wire format: see PROTOCOL.md of the server (u16 length, u8 type, payload,
 * little-endian). Plain BSD sockets, non-blocking, TCP_NODELAY; the only
 * blocking call (name lookup + connect) runs on a short-lived SDL thread.
 *
 * Everything here is driven from the game thread by calling netPump() often
 * (every frame in the menus, every ~1 ms while a match waits for input).
 * On Windows (MinGW) the client is compiled out: netStart() fails with a
 * readable message and the rest is inert.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_NAME_LEN      16
#define NET_TITLE_LEN     24
#define NET_MAX_PLAYERS   4
#define NET_MAX_SETTINGS  64
#define NET_MAX_LOBBIES   20

enum {
    NETC_OFF = 0,      /* no connection, nothing pending */
    NETC_CONNECTING,   /* resolving / connecting / waiting for WELCOME */
    NETC_ONLINE,       /* WELCOME received */
    NETC_ERROR         /* failed or lost; netErrorText() says why */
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
    uint8_t  players, yourPlayer, settingsLen;
    uint8_t  settings[NET_MAX_SETTINGS];
} NetStart;

/* Called from netPump(), in wire order, for INPUT / DROP messages. */
typedef struct NetMatchSink {
    void (*onInput)(int player, const uint8_t *data, int len);
    void (*onDrop)(int player);
} NetMatchSink;

/* --- connection ------------------------------------------------------- */
/* Begin connecting (returns at once). name <= 15 chars, buildId from
 * netBuildId(). Returns 0, or -1 with netErrorText() set. */
int  netStart(const char *host, int port, const char *name, uint32_t buildId);
void netStop(void);                    /* close, state -> NETC_OFF */
int  netPump(void);                    /* service the socket; returns netState() */
int  netState(void);
const char *netErrorText(void);        /* valid in NETC_ERROR; "" otherwise */

/* Hash of everything that makes two builds simulate differently. */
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
void netSendInput(const uint8_t *data, int len);

/* --- state the server told us ------------------------------------------ */
const NetLobbyInfo *netLobbies(int *n);   /* last LOBBIES answer */
uint32_t netListSerial(void);             /* ++ on every LOBBIES */
const NetLobby *netLobby(void);           /* valid==0 when not in a lobby */
uint32_t netLobbySerial(void);            /* ++ on every LOBBY / leave */
uint32_t netClientId(void);
/* Non-zero once per event; the *Take functions clear the flag. */
int  netTakeStart(NetStart *out);         /* START message arrived */
int  netTakeEnded(void);                  /* ENDED message arrived */
int  netTakeServerError(int *code, char *text, int textLen); /* ERROR in ONLINE state */

void netSetMatchSink(const NetMatchSink *sink);

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_H */
