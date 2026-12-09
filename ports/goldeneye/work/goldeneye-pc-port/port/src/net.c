/*
 * pi-lobby client, protocol v2. See port/include/net.h, server/pi-lobby/PROTOCOL.md and docs/online.md.
 *
 * Compiled into the game, and (with -DNET_STANDALONE) into the headless self-test
 * (port/nettest/net_selftest.c).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net.h"

#ifdef NET_STANDALONE
#include <pthread.h>
#define NETLOG(...) do { fprintf(stderr, "net: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#else
#include <SDL.h>
#include "system.h"
extern void *calloc(size_t, size_t);   /* the game build's shimmed stdlib.h does not declare these */
extern void free(void *);
#define NETLOG(...) sysLogPrintf(LOG_NOTE, "net: " __VA_ARGS__)
#endif

#define GAME_ID "goldeneye"
#define ROM_ID_STR "ntsc-final"   /* the only ROM the port runs (GE007_ROMID) */

static uint32_t fnv1a(uint32_t h, const char *s)
{
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

uint32_t netBuildId(void)
{
    char v[16];
    uint32_t h = 2166136261u;
    h = fnv1a(h, GAME_ID);
    h = fnv1a(h, "|v");
    snprintf(v, sizeof v, "%d", NET_VERSION);
    h = fnv1a(h, v);
    h = fnv1a(h, "|");
    h = fnv1a(h, ROM_ID_STR);
    {   /* test hook: GE_NET_TEST_BUILD=<hex> makes this client look like a different build (mismatch tests) */
        const char *o = getenv("GE_NET_TEST_BUILD");
        uint32_t x = 0;
        while (o && *o) { int c = *o++; x = (x << 4) | (uint32_t)((c >= 'a') ? c - 'a' + 10 : (c >= 'A') ? c - 'A' + 10 : c - '0'); }
        h ^= x;
    }
    return h ? h : 1;
}

#if defined(_WIN32)

int netStart(const char *h, int p, const char *n) { (void)h; (void)p; (void)n; return -1; }
void netStop(void) {}
int netPump(void) { return NETC_OFF; }
int netState(void) { return NETC_OFF; }
const char *netErrorText(void) { return "online play is not available on this platform"; }
int netErrorKind(void) { return NETE_UNREACHABLE; }
int netServerErrorCode(void) { return 0; }
void netSendList(void) {}
void netSendCreate(int m, const char *t) { (void)m; (void)t; }
void netSendJoin(uint32_t i) { (void)i; }
void netSendLeave(void) {}
void netSendSettings(const uint8_t *d, int l) { (void)d; (void)l; }
void netSendReady(int r) { (void)r; }
void netSendStart(void) {}
void netSendEnd(void) {}
void netSendBcast(const uint8_t *d, int l) { (void)d; (void)l; }
void netSendTo(int p, const uint8_t *d, int l) { (void)p; (void)d; (void)l; }
void netSendToHost(const uint8_t *d, int l) { (void)d; (void)l; }
void netFlush(void) {}
int netTxQueued(void) { return 0; }
const NetLobbyInfo *netLobbies(int *n) { if (n) *n = 0; return NULL; }
uint32_t netListSerial(void) { return 0; }
const NetLobby *netLobby(void) { static NetLobby l; return &l; }
uint32_t netLobbySerial(void) { return 0; }
uint32_t netClientId(void) { return 0; }
int netTakeStart(NetStart *o) { (void)o; return 0; }
int netTakeEnded(void) { return 0; }
int netTakeServerError(int *c, char *t, int l) { (void)c; (void)t; (void)l; return 0; }
void netSetMatchSink(const NetMatchSink *s) { (void)s; }
void netGetStats(NetStats *o) { if (o) memset(o, 0, sizeof *o); }
uint64_t netNowUs(void) { return 0; }

#else /* POSIX */

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PROTO 2

enum {
    C_HELLO = 1, C_LIST, C_CREATE, C_JOIN, C_LEAVE, C_SETTINGS, C_READY, C_START, C_BCAST, C_END, C_PING, C_TO,
    C_TOHOST,
    S_WELCOME = 64, S_ERROR, S_LOBBIES, S_LOBBY, S_START, S_RELAY, S_DROP, S_PONG, S_ENDED
};

#define RX_MAX 16384
#define TX_MAX 32768
#define PING_EVERY_US   2000000
#define CONNECT_TIMEOUT_US 12000000
#define SILENCE_US      12000000   /* PONGs arrive every PING_EVERY_US; this long without any byte = dead */

uint64_t netNowUs(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* connect job: owned by the game thread until it is abandoned, then by the thread */
enum { JOB_RUNNING = 0, JOB_DONE_OK, JOB_DONE_FAIL, JOB_ABANDONED };
typedef struct ConnJob {
    int  state;                 /* atomic */
    int  fd;
    char host[128];
    int  port;
    char err[192];
} ConnJob;

static struct {
    int      state;
    int      fd;
    int      errKind, srvErr, sendBroken;
    char     err[128];
    char     host[128];
    int      port;
    char     name[NET_NAME_LEN];

    ConnJob *job;

    uint8_t  rx[RX_MAX];
    int      rxLen;
    uint8_t  tx[TX_MAX];
    int      txLen;

    uint64_t lastPing, lastRx, startedAt;
    uint32_t pingToken;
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
    NetStats st;
    int      inMatch;
} N = { .fd = -1 };

static void setErr(int kind, const char *s)
{
    snprintf(N.err, sizeof N.err, "%s", s);
    N.errKind = kind;
    N.state = NETC_ERROR;
    if (N.fd >= 0) { close(N.fd); N.fd = -1; }
    N.lobby.valid = 0;
    N.lobbySerial++;
    N.inMatch = 0;
    NETLOG("error: %s", s);
}

static void jobFree(ConnJob *j)
{
    if (j->fd >= 0) close(j->fd);
    free(j);
}

#ifdef NET_STANDALONE
static void *connectThread(void *arg);
static int startThread(ConnJob *j) { pthread_t th; if (pthread_create(&th, NULL, connectThread, j)) return -1; pthread_detach(th); return 0; }
static void *connectThread(void *arg)
#else
static int connectThread(void *arg);
static int startThread(ConnJob *j) { SDL_Thread *t = SDL_CreateThread(connectThread, "netconnect", j); if (!t) return -1; SDL_DetachThread(t); return 0; }
static int connectThread(void *arg)
#endif
{
    ConnJob *j = (ConnJob *)arg;
    char portStr[16];
    struct addrinfo hints, *res = NULL, *ai;
    int fd = -1, done;
    snprintf(portStr, sizeof portStr, "%d", j->port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(j->host, portStr, &hints, &res) != 0 || !res) {
        snprintf(j->err, sizeof j->err, "cannot find the server %s", j->host);
        goto finish;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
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
    if (fd < 0) snprintf(j->err, sizeof j->err, "cannot connect to %s", j->host);
    else {
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    }
finish:
    j->fd = fd;
    done = fd >= 0 ? JOB_DONE_OK : JOB_DONE_FAIL;
    if (__atomic_exchange_n(&j->state, done, __ATOMIC_ACQ_REL) == JOB_ABANDONED) jobFree(j);
#ifdef NET_STANDALONE
    return NULL;
#else
    return 0;
#endif
}

static void abandonJob(void)
{
    ConnJob *j = N.job;
    N.job = NULL;
    if (!j) return;
    if (__atomic_exchange_n(&j->state, JOB_ABANDONED, __ATOMIC_ACQ_REL) != JOB_RUNNING) jobFree(j);
}

static void txMsg(uint8_t type, const void *payload, int len)
{
    if (N.state == NETC_ERROR || N.state == NETC_OFF || N.sendBroken) return;
    if (len > 1400) return;
    if (N.txLen + 3 + len > TX_MAX) { setErr(NETE_TIMEOUT, "the connection is too slow"); return; }
    uint16_t l = (uint16_t)(len + 1);
    N.tx[N.txLen++] = (uint8_t)(l & 255);
    N.tx[N.txLen++] = (uint8_t)(l >> 8);
    N.tx[N.txLen++] = type;
    if (len) memcpy(N.tx + N.txLen, payload, len);
    N.txLen += len;
    N.st.txMsgs++;
    N.st.txBytes += 3 + (uint64_t)len;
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
            if (n < N.txLen) memmove(N.tx, N.tx + n, N.txLen - n);
            N.txLen -= (int)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            /* the peer is gone: stop writing, but let netPump read what it sent before closing (its last ERROR) */
            N.txLen = 0; N.sendBroken = 1;
            return;
        }
    }
}

static void cstr(char *dst, int dstLen, const uint8_t *src, int srcLen)
{
    int n = srcLen < dstLen - 1 ? srcLen : dstLen - 1, i;
    memcpy(dst, src, n);
    dst[n] = 0;
    for (i = 0; i < n; i++) if (dst[i] == 0) break;
    dst[i < n ? i : n] = 0;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = v >> 24; }

static void handle(uint8_t type, const uint8_t *p, int len)
{
    int i;
    switch (type) {
    case S_WELCOME:
        if (len >= 5) {
            N.clientId = rd32(p + 1);
            N.state = NETC_ONLINE;
            NETLOG("welcome, client id %u", N.clientId);
        }
        break;
    case S_ERROR: {
        int code = len >= 1 ? p[0] : 0;
        char t[96];
        cstr(t, sizeof t, p + 1, len > 1 ? len - 1 : 0);
        NETLOG("server error %d: %s", code, t);
        if (N.state == NETC_CONNECTING) {
            /* refused during the handshake: the server closes the connection after this */
            N.srvErr = code;
            setErr(code == 2 ? NETE_VERSION : (code == 3 ? NETE_FULL : NETE_REFUSED),
                   code == 2 ? "this version of the game is not accepted by the server" :
                   code == 3 ? "the server is full" : (t[0] ? t : "the server refused the connection"));
        } else {
            N.srvErr = code;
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
        if (len >= 8) {
            int sl = p[7];
            if (sl > NET_MAX_SETTINGS) sl = NET_MAX_SETTINGS;
            if (8 + sl > len) sl = len - 8;
            memset(&N.start, 0, sizeof N.start);
            N.start.seed = rd32(p);
            N.start.players = p[4]; N.start.yourPlayer = p[5]; N.start.hostPlayer = p[6];
            N.start.settingsLen = (uint8_t)sl;
            memcpy(N.start.settings, p + 8, sl);
            N.gotStart = 1;
            N.lobby.state = 1;
            N.inMatch = 1;
        }
        break;
    case S_RELAY:
        if (len >= 5 && N.sink.onRelay) N.sink.onRelay(p[0], p[3], p[1] | (p[2] << 8), p + 4, len - 4);
        break;
    case S_DROP:
        if (len >= 1 && N.sink.onDrop) N.sink.onDrop(p[0]);
        break;
    case S_PONG:
        if (len >= 4) {
            N.srvErr = 0;   /* the server is talking normally again: an earlier SLOW DOWN is forgiven */
            uint32_t now = (uint32_t)(netNowUs() / 1000u);
            uint32_t rtt = now - rd32(p);
            if (rtt < 60000) {
                N.st.rttMs = rtt;
                if (rtt > N.st.rttMaxMs) N.st.rttMaxMs = rtt;
            }
        }
        break;
    case S_ENDED:
        N.gotEnded = 1;
        N.inMatch = 0;
        N.lobby.state = 0;
        break;
    default:
        break;
    }
}

int netStart(const char *host, int port, const char *name)
{
    ConnJob *j;
    netStop();
    memset(&N.lobby, 0, sizeof N.lobby);
    N.nLobbies = 0;
    snprintf(N.host, sizeof N.host, "%s", host && *host ? host : "pi.munden.org");
    N.port = port > 0 ? port : 27007;
    memset(N.name, 0, sizeof N.name);
    snprintf(N.name, sizeof N.name, "%s", name && *name ? name : "PLAYER");
    N.err[0] = 0;
    N.errKind = NETE_NONE;
    N.srvErr = 0; N.sendBroken = 0;
    N.rxLen = N.txLen = 0;
    N.gotStart = N.gotEnded = N.gotErr = 0;
    N.inMatch = 0;
    memset(&N.st, 0, sizeof N.st);
    N.state = NETC_CONNECTING;
    N.startedAt = N.lastRx = N.lastPing = netNowUs();
    j = (ConnJob *)calloc(1, sizeof *j);
    if (!j) { setErr(NETE_UNREACHABLE, "out of memory"); return -1; }
    j->fd = -1;
    snprintf(j->host, sizeof j->host, "%s", N.host);
    j->port = N.port;
    N.job = j;
    if (startThread(j) != 0) {
        N.job = NULL;
        free(j);
        setErr(NETE_UNREACHABLE, "cannot start the network thread");
        return -1;
    }
    NETLOG("connecting to %s:%d as %s build %08x", N.host, N.port, N.name, netBuildId());
    return 0;
}

void netStop(void)
{
    abandonJob();
    if (N.fd >= 0) { flushTx(); if (N.fd >= 0) { close(N.fd); N.fd = -1; } }
    N.state = NETC_OFF;
    N.err[0] = 0;
    N.errKind = NETE_NONE;
    N.lobby.valid = 0;
    N.lobbySerial++;
    N.txLen = N.rxLen = 0;
    N.inMatch = 0;
}

int netState(void) { return N.state; }
const char *netErrorText(void) { return N.state == NETC_ERROR ? N.err : ""; }
int netErrorKind(void) { return N.state == NETC_ERROR ? N.errKind : NETE_NONE; }
int netServerErrorCode(void) { return N.srvErr; }

int netPump(void)
{
    uint64_t now = netNowUs();
    int closed = 0;

    if (N.state == NETC_CONNECTING && N.fd < 0 && N.job) {
        int st = __atomic_load_n(&N.job->state, __ATOMIC_ACQUIRE);
        if (st == JOB_DONE_OK) {
            uint8_t hello[37];
            ConnJob *j = N.job;
            N.job = NULL;
            N.fd = j->fd;
            j->fd = -1;
            free(j);
            fcntl(N.fd, F_SETFL, fcntl(N.fd, F_GETFL, 0) | O_NONBLOCK);
            memset(hello, 0, sizeof hello);
            hello[0] = PROTO;
            wr32(hello + 1, netBuildId());
            memcpy(hello + 5, N.name, strlen(N.name) < 15 ? strlen(N.name) : 15);
            memcpy(hello + 21, GAME_ID, strlen(GAME_ID));
            txMsg(C_HELLO, hello, 37);
            N.lastRx = now;
            N.lastPing = now;
        } else if (st == JOB_DONE_FAIL) {
            char e[192];
            ConnJob *j = N.job;
            snprintf(e, sizeof e, "%s", j->err);
            N.job = NULL;
            free(j);
            setErr(NETE_UNREACHABLE, e);
        } else if (now - N.startedAt > (uint64_t)CONNECT_TIMEOUT_US + 3000000) {
            abandonJob();
            setErr(NETE_UNREACHABLE, "cannot connect to the server");
        }
    }
    if (N.fd < 0) return N.state;

    flushTx();
    if (N.fd < 0) return N.state;

    for (;;) {
        ssize_t n = recv(N.fd, N.rx + N.rxLen, RX_MAX - N.rxLen, 0);
        if (n > 0) {
            N.rxLen += (int)n; N.lastRx = now; N.st.rxBytes += (uint64_t)n;
            if (N.rxLen < RX_MAX) continue;
            break;
        }
        if (n == 0) { closed = 1; break; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        closed = 2;   /* reset: still look at what arrived before it (the server's last ERROR) */
        break;
    }
    {
        int off = 0;
        while (N.rxLen - off >= 2) {
            int l = N.rx[off] | (N.rx[off + 1] << 8);
            if (l < 1 || l > 1500) { setErr(NETE_UNREACHABLE, "bad data from the server"); return N.state; }
            if (N.rxLen - off < 2 + l) break;
            N.st.rxMsgs++;
            handle(N.rx[off + 2], N.rx + off + 3, l - 1);
            if (N.fd < 0) return N.state;
            off += 2 + l;
        }
        if (off) { memmove(N.rx, N.rx + off, N.rxLen - off); N.rxLen -= off; }
    }
    if (!closed && N.sendBroken) closed = 2;
    if (closed) {
        if (N.state != NETC_ERROR) {
            if (N.srvErr == 9) setErr(NETE_FLOOD, "too much data was sent too fast");
            else if (closed == 1) setErr(NETE_UNREACHABLE, "the server closed the connection");
            else setErr(NETE_UNREACHABLE, "the connection to the server was lost");
        }
        return N.state;
    }

    if (N.state == NETC_ONLINE && now - N.lastPing > PING_EVERY_US) {
        uint8_t t[4];
        N.pingToken = (uint32_t)(now / 1000u);
        wr32(t, N.pingToken);
        txMsg(C_PING, t, 4);
        N.lastPing = now;
        flushTx();
    }
    if (N.state == NETC_CONNECTING && now - N.lastRx > (uint64_t)CONNECT_TIMEOUT_US) setErr(NETE_TIMEOUT, "the server did not answer");
    else if (N.state == NETC_ONLINE && now - N.lastRx > (uint64_t)SILENCE_US) setErr(NETE_TIMEOUT, "the server stopped answering");
    return N.state;
}

void netFlush(void) { flushTx(); }
int netTxQueued(void) { return N.txLen; }

void netSendList(void) { txMsg(C_LIST, NULL, 0); flushTx(); }
void netSendCreate(int maxPlayers, const char *title)
{
    uint8_t b[25];
    b[0] = (uint8_t)(maxPlayers < 2 ? 2 : maxPlayers > 4 ? 4 : maxPlayers);
    memset(b + 1, 0, 24);
    if (title) memcpy(b + 1, title, strlen(title) < 24 ? strlen(title) : 24);
    txMsg(C_CREATE, b, 25); flushTx();
}
void netSendJoin(uint32_t id) { uint8_t b[4]; wr32(b, id); txMsg(C_JOIN, b, 4); flushTx(); }
void netSendLeave(void)
{
    txMsg(C_LEAVE, NULL, 0); flushTx();
    N.lobby.valid = 0;
    N.lobbySerial++;
    N.inMatch = 0;
}
void netSendSettings(const uint8_t *d, int len)
{
    if (len > NET_MAX_SETTINGS) len = NET_MAX_SETTINGS;
    txMsg(C_SETTINGS, d, len); flushTx();
}
void netSendReady(int ready) { uint8_t b = ready ? 1 : 0; txMsg(C_READY, &b, 1); flushTx(); }
void netSendStart(void) { txMsg(C_START, NULL, 0); flushTx(); }
void netSendEnd(void) { txMsg(C_END, NULL, 0); flushTx(); }
void netSendBcast(const uint8_t *d, int len)
{
    if (len < 1 || len > NET_MAX_RELAY) return;
    txMsg(C_BCAST, d, len); flushTx();
}
void netSendTo(int player, const uint8_t *d, int len)
{
    uint8_t b[NET_MAX_RELAY + 1];
    if (len < 1 || len > NET_MAX_RELAY) return;
    b[0] = (uint8_t)player;
    memcpy(b + 1, d, len);
    txMsg(C_TO, b, len + 1); flushTx();
}
void netSendToHost(const uint8_t *d, int len)
{
    if (len < 1 || len > NET_MAX_RELAY) return;
    txMsg(C_TOHOST, d, len); flushTx();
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
void netGetStats(NetStats *out) { if (out) *out = N.st; }

#endif
