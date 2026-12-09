/*
 * pi-lobby client. See port/include/net.h and docs/online.md.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <SDL.h>

#include "net.h"
#include "system.h"
#include "versioninfo.h"

/* Bump whenever a change could make two builds simulate differently but is
 * not visible in the git hash (it always is, but this is a belt and braces). */
#define NET_SIM_VERSION "netsim-1"

static uint32_t fnv1a(uint32_t h, const char *s)
{
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

uint32_t netBuildId(void)
{
    uint32_t h = 2166136261u;
    h = fnv1a(h, GE007_VERSION_HASH);
    h = fnv1a(h, "|");
    h = fnv1a(h, GE007_ROMID);
    h = fnv1a(h, "|");
    h = fnv1a(h, NET_SIM_VERSION);
    return h ? h : 1;
}

#ifdef _WIN32

int netStart(const char *h, int p, const char *n, uint32_t b) { (void)h; (void)p; (void)n; (void)b; return -1; }
void netStop(void) {}
int netPump(void) { return NETC_OFF; }
int netState(void) { return NETC_OFF; }
const char *netErrorText(void) { return "online play is not available on this platform"; }
void netSendList(void) {}
void netSendCreate(int m, const char *t) { (void)m; (void)t; }
void netSendJoin(uint32_t i) { (void)i; }
void netSendLeave(void) {}
void netSendSettings(const uint8_t *d, int l) { (void)d; (void)l; }
void netSendReady(int r) { (void)r; }
void netSendStart(void) {}
void netSendEnd(void) {}
void netSendInput(const uint8_t *d, int l) { (void)d; (void)l; }
const NetLobbyInfo *netLobbies(int *n) { if (n) *n = 0; return NULL; }
uint32_t netListSerial(void) { return 0; }
const NetLobby *netLobby(void) { static NetLobby l; return &l; }
uint32_t netLobbySerial(void) { return 0; }
uint32_t netClientId(void) { return 0; }
int netTakeStart(NetStart *o) { (void)o; return 0; }
int netTakeEnded(void) { return 0; }
int netTakeServerError(int *c, char *t, int l) { (void)c; (void)t; (void)l; return 0; }
void netSetMatchSink(const NetMatchSink *s) { (void)s; }

#else /* POSIX */

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

enum {
    C_HELLO = 1, C_LIST, C_CREATE, C_JOIN, C_LEAVE, C_SETTINGS, C_READY, C_START, C_INPUT, C_END, C_PING,
    S_WELCOME = 64, S_ERROR, S_LOBBIES, S_LOBBY, S_START, S_INPUT, S_DROP, S_PONG, S_ENDED
};

#define RX_MAX 8192
#define TX_MAX 16384

static struct {
    int      state;
    int      fd;
    char     err[128];
    char     host[128];
    int      port;
    char     name[NET_NAME_LEN + 1];
    uint32_t buildId;

    /* connect thread */
    SDL_Thread *thr;
    volatile int thrDone;        /* 0 running, 1 ok, 2 failed */
    volatile int thrFd;
    char     thrErr[128];

    uint8_t  rx[RX_MAX];
    int      rxLen;
    uint8_t  tx[TX_MAX];
    int      txLen;

    uint64_t lastPing;
    uint32_t pingToken;
    uint64_t lastRx;
    uint32_t clientId;

    NetLobbyInfo lobbies[NET_MAX_LOBBIES];
    int      nLobbies;
    uint32_t listSerial;
    NetLobby lobby;
    uint32_t lobbySerial;

    int      gotStart;  NetStart start;
    int      gotEnded;
    int      gotErr;    int errCode; char errText[96];
    NetMatchSink sink;
} N = { .fd = -1, .thrFd = -1 };

static void setErr(const char *s)
{
    snprintf(N.err, sizeof N.err, "%s", s);
    N.state = NETC_ERROR;
    if (N.fd >= 0) { close(N.fd); N.fd = -1; }
    N.lobby.valid = 0;
    N.lobbySerial++;
}

static int connectThread(void *arg)
{
    (void)arg;
    char portStr[16];
    struct addrinfo hints, *res = NULL, *ai;
    int fd = -1;
    snprintf(portStr, sizeof portStr, "%d", N.port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(N.host, portStr, &hints, &res) != 0 || !res) {
        snprintf(N.thrErr, sizeof N.thrErr, "cannot find server %s", N.host);
        N.thrDone = 2;
        return 0;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        /* non-blocking connect with a 8 s timeout */
        int fl = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(s, ai->ai_addr, ai->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            fd_set wf;
            struct timeval tv = { 8, 0 };
            FD_ZERO(&wf);
            FD_SET(s, &wf);
            if (select(s + 1, NULL, &wf, NULL, &tv) > 0) {
                int soerr = 0; socklen_t sl = sizeof soerr;
                getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl);
                rc = soerr ? -1 : 0;
            } else rc = -1;
        }
        if (rc == 0) { fd = s; break; }
        close(s);
    }
    freeaddrinfo(res);
    if (fd < 0) {
        snprintf(N.thrErr, sizeof N.thrErr, "cannot connect to %s", N.host);
        N.thrDone = 2;
        return 0;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    N.thrFd = fd;
    N.thrDone = 1;
    return 0;
}

static void txMsg(uint8_t type, const void *payload, int len)
{
    if (N.state == NETC_ERROR || N.state == NETC_OFF) return;
    if (N.txLen + 3 + len > TX_MAX) { setErr("connection too slow"); return; }
    uint16_t l = (uint16_t)(len + 1);
    N.tx[N.txLen++] = (uint8_t)(l & 255);
    N.tx[N.txLen++] = (uint8_t)(l >> 8);
    N.tx[N.txLen++] = type;
    if (len) memcpy(N.tx + N.txLen, payload, len);
    N.txLen += len;
}

static void flushTx(void)
{
    while (N.fd >= 0 && N.txLen > 0) {
        ssize_t n = send(N.fd, N.tx, N.txLen,
#ifdef MSG_NOSIGNAL
                         MSG_NOSIGNAL
#else
                         0
#endif
                         );
        if (n > 0) {
            memmove(N.tx, N.tx + n, N.txLen - n);
            N.txLen -= (int)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            setErr("connection to the server was lost");
            return;
        }
    }
}

static void cstr(char *dst, int dstLen, const uint8_t *src, int srcLen)
{
    int n = srcLen < dstLen - 1 ? srcLen : dstLen - 1, i;
    memcpy(dst, src, n);
    dst[n] = 0;
    for (i = 0; i < n; i++) if (dst[i] == 0) { break; }
    dst[i < n ? i : n] = 0;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static void handle(uint8_t type, const uint8_t *p, int len)
{
    int i;
    switch (type) {
    case S_WELCOME:
        if (len >= 5) {
            N.clientId = rd32(p + 1);
            N.state = NETC_ONLINE;
            sysLogPrintf(LOG_NOTE, "net: welcome, client id %u", N.clientId);
        }
        break;
    case S_ERROR: {
        int code = len >= 1 ? p[0] : 0;
        char t[96];
        cstr(t, sizeof t, p + 1, len > 1 ? len - 1 : 0);
        sysLogPrintf(LOG_WARNING, "net: server error %d: %s", code, t);
        if (N.state == NETC_CONNECTING) {
            setErr(t[0] ? t : "server refused the connection");
        } else {
            N.gotErr = 1; N.errCode = code;
            snprintf(N.errText, sizeof N.errText, "%s", t);
        }
        break; }
    case S_LOBBIES:
        if (len >= 1) {
            int n = p[0];
            N.nLobbies = 0;
            for (i = 0; i < n && N.nLobbies < NET_MAX_LOBBIES; i++) {
                const uint8_t *q = p + 1 + i * 47;
                if (1 + (i + 1) * 47 > len) break;
                NetLobbyInfo *L = &N.lobbies[N.nLobbies++];
                L->id = rd32(q);
                L->players = q[4]; L->max = q[5]; L->state = q[6];
                cstr(L->title, sizeof L->title, q + 7, NET_TITLE_LEN);
                cstr(L->host, sizeof L->host, q + 31, NET_NAME_LEN);
            }
            N.listSerial++;
        }
        break;
    case S_LOBBY:
        if (len >= 10) {
            NetLobby *L = &N.lobby;
            int n, off;
            memset(L, 0, sizeof *L);
            L->id = rd32(p);
            L->yourSlot = p[4]; L->hostSlot = p[5]; L->max = p[6]; L->state = p[7];
            n = p[8];
            if (n > NET_MAX_PLAYERS) n = NET_MAX_PLAYERS;
            off = 9;
            for (i = 0; i < n; i++) {
                if (off + 18 > len) break;
                L->m[i].slot = p[off]; L->m[i].ready = p[off + 1];
                cstr(L->m[i].name, sizeof L->m[i].name, p + off + 2, NET_NAME_LEN);
                off += 18;
            }
            L->n = (uint8_t)i;
            if (off < len) {
                int sl = p[off++];
                if (sl > NET_MAX_SETTINGS) sl = NET_MAX_SETTINGS;
                if (off + sl > len) sl = len - off;
                memcpy(L->settings, p + off, sl);
                L->settingsLen = (uint8_t)sl;
            }
            L->valid = 1;
            N.lobbySerial++;
        }
        break;
    case S_START:
        if (len >= 7) {
            int sl = p[6];
            if (sl > NET_MAX_SETTINGS) sl = NET_MAX_SETTINGS;
            if (7 + sl > len) sl = len - 7;
            memset(&N.start, 0, sizeof N.start);
            N.start.seed = rd32(p);
            N.start.players = p[4]; N.start.yourPlayer = p[5];
            N.start.settingsLen = (uint8_t)sl;
            memcpy(N.start.settings, p + 7, sl);
            N.gotStart = 1;
            N.lobby.state = 1;
        }
        break;
    case S_INPUT:
        if (len >= 2 && N.sink.onInput) N.sink.onInput(p[0], p + 1, len - 1);
        break;
    case S_DROP:
        if (len >= 1 && N.sink.onDrop) N.sink.onDrop(p[0]);
        break;
    case S_ENDED:
        N.gotEnded = 1;
        break;
    case S_PONG:
    default:
        break;
    }
}

int netStart(const char *host, int port, const char *name, uint32_t buildId)
{
    netStop();
    memset(&N.lobby, 0, sizeof N.lobby);
    N.nLobbies = 0;
    snprintf(N.host, sizeof N.host, "%s", host && *host ? host : "pi.munden.org");
    N.port = port > 0 ? port : 27007;
    snprintf(N.name, sizeof N.name, "%s", name && *name ? name : "PLAYER");
    N.buildId = buildId;
    N.err[0] = 0;
    N.thrDone = 0;
    N.thrFd = -1;
    N.rxLen = N.txLen = 0;
    N.gotStart = N.gotEnded = N.gotErr = 0;
    N.state = NETC_CONNECTING;
    N.lastRx = sysGetMicroseconds();
    N.thr = SDL_CreateThread(connectThread, "netconnect", NULL);
    if (!N.thr) { setErr("cannot start network thread"); return -1; }
    sysLogPrintf(LOG_NOTE, "net: connecting to %s:%d as %s build %08x", N.host, N.port, N.name, buildId);
    return 0;
}

void netStop(void)
{
    if (N.thr) { SDL_WaitThread(N.thr, NULL); N.thr = NULL; }
    if (N.thrFd >= 0 && N.fd < 0) close(N.thrFd);
    N.thrFd = -1;
    if (N.fd >= 0) { flushTx(); close(N.fd); N.fd = -1; }
    N.state = NETC_OFF;
    N.err[0] = 0;
    N.lobby.valid = 0;
    N.lobbySerial++;
    N.txLen = N.rxLen = 0;
}

int netState(void) { return N.state; }
const char *netErrorText(void) { return N.state == NETC_ERROR ? N.err : ""; }

int netPump(void)
{
    uint64_t now = sysGetMicroseconds();

    if (N.state == NETC_CONNECTING && N.fd < 0 && N.thrDone) {
        SDL_WaitThread(N.thr, NULL);
        N.thr = NULL;
        if (N.thrDone == 1) {
            uint8_t hello[21];
            N.fd = N.thrFd;
            N.thrFd = -1;
            fcntl(N.fd, F_SETFL, fcntl(N.fd, F_GETFL, 0) | O_NONBLOCK);
            hello[0] = 1;
            hello[1] = N.buildId & 255; hello[2] = (N.buildId >> 8) & 255;
            hello[3] = (N.buildId >> 16) & 255; hello[4] = N.buildId >> 24;
            memset(hello + 5, 0, 16);
            memcpy(hello + 5, N.name, strlen(N.name) < 16 ? strlen(N.name) : 16);
            txMsg(C_HELLO, hello, 21);
            N.lastRx = now;
            N.lastPing = now;
        } else {
            setErr(N.thrErr);
        }
    }
    if (N.fd < 0) return N.state;

    flushTx();
    if (N.fd < 0) return N.state;

    /* receive */
    for (;;) {
        ssize_t n = recv(N.fd, N.rx + N.rxLen, RX_MAX - N.rxLen, 0);
        if (n > 0) { N.rxLen += (int)n; N.lastRx = now; if (N.rxLen < RX_MAX) continue; break; }
        if (n == 0) { setErr("the server closed the connection"); return N.state; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        setErr("connection to the server was lost");
        return N.state;
    }
    {
        int off = 0;
        while (N.rxLen - off >= 2) {
            int l = N.rx[off] | (N.rx[off + 1] << 8);
            if (l < 1 || l > 1024) { setErr("bad data from the server"); return N.state; }
            if (N.rxLen - off < 2 + l) break;
            handle(N.rx[off + 2], N.rx + off + 3, l - 1);
            if (N.fd < 0) return N.state;
            off += 2 + l;
        }
        if (off) { memmove(N.rx, N.rx + off, N.rxLen - off); N.rxLen -= off; }
    }

    if (N.state == NETC_ONLINE && now - N.lastPing > 3000000) {
        uint8_t t[4];
        N.pingToken++;
        t[0] = N.pingToken & 255; t[1] = (N.pingToken >> 8) & 255; t[2] = (N.pingToken >> 16) & 255; t[3] = N.pingToken >> 24;
        txMsg(C_PING, t, 4);
        N.lastPing = now;
        flushTx();
    }
    if (N.state == NETC_CONNECTING && N.fd >= 0 && now - N.lastRx > 10000000) setErr("the server did not answer");
    else if (N.state == NETC_ONLINE && now - N.lastRx > 25000000) setErr("the server stopped answering");
    return N.state;
}

void netSendList(void) { txMsg(C_LIST, NULL, 0); flushTx(); }
void netSendCreate(int maxPlayers, const char *title)
{
    uint8_t b[25];
    b[0] = (uint8_t)(maxPlayers < 2 ? 2 : maxPlayers > 4 ? 4 : maxPlayers);
    memset(b + 1, 0, 24);
    if (title) memcpy(b + 1, title, strlen(title) < 24 ? strlen(title) : 24);
    txMsg(C_CREATE, b, 25); flushTx();
}
void netSendJoin(uint32_t id)
{
    uint8_t b[4] = { id & 255, (id >> 8) & 255, (id >> 16) & 255, id >> 24 };
    txMsg(C_JOIN, b, 4); flushTx();
}
void netSendLeave(void)
{
    txMsg(C_LEAVE, NULL, 0); flushTx();
    N.lobby.valid = 0;
    N.lobbySerial++;
}
void netSendSettings(const uint8_t *d, int len)
{
    if (len > NET_MAX_SETTINGS) len = NET_MAX_SETTINGS;
    txMsg(C_SETTINGS, d, len); flushTx();
}
void netSendReady(int ready) { uint8_t b = ready ? 1 : 0; txMsg(C_READY, &b, 1); flushTx(); }
void netSendStart(void) { txMsg(C_START, NULL, 0); flushTx(); }
void netSendEnd(void) { txMsg(C_END, NULL, 0); flushTx(); }
void netSendInput(const uint8_t *d, int len)
{
    if (len < 1) return;
    if (len > 256) len = 256;
    txMsg(C_INPUT, d, len);
    flushTx();
}

const NetLobbyInfo *netLobbies(int *n) { if (n) *n = N.nLobbies; return N.lobbies; }
uint32_t netListSerial(void) { return N.listSerial; }
const NetLobby *netLobby(void) { return &N.lobby; }
uint32_t netLobbySerial(void) { return N.lobbySerial; }
uint32_t netClientId(void) { return N.clientId; }

int netTakeStart(NetStart *out) { if (!N.gotStart) return 0; N.gotStart = 0; if (out) *out = N.start; return 1; }
int netTakeEnded(void) { if (!N.gotEnded) return 0; N.gotEnded = 0; return 1; }
int netTakeServerError(int *code, char *text, int textLen)
{
    if (!N.gotErr) return 0;
    N.gotErr = 0;
    if (code) *code = N.errCode;
    if (text && textLen > 0) snprintf(text, textLen, "%s", N.errText);
    return 1;
}

void netSetMatchSink(const NetMatchSink *sink)
{
    if (sink) N.sink = *sink; else memset(&N.sink, 0, sizeof N.sink);
}

#endif
