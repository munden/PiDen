/* pilobby.c - lobby and relay server for pi-games network play (GoldenEye deathmatch first). See PROTOCOL.md (v2).
 * One process, one thread, poll(). No files, no accounts, nothing stored: lobbies live in memory only.
 *   pilobby [-p port] [-v]        default port 27007
 * Build: cc -O2 -Wall -Wextra -o pilobby pilobby.c */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PROTO        2
#define MAX_CLIENTS  128
#define MAX_LOBBIES  32
#define MAX_SLOTS    4
#define MAX_MSG      1400
#define MAX_SETTINGS 128
#define MAX_RELAY    1200
#define GAME_LEN     16
#define HELLO_SECS   5
#define OUT_CAP      65536
#define IDLE_SECS    30
#define MAX_PER_IP   8

enum { C_HELLO = 1, C_LIST, C_CREATE, C_JOIN, C_LEAVE, C_SETTINGS, C_READY, C_START, C_BCAST, C_END, C_PING, C_TO, C_TOHOST };
enum { S_WELCOME = 64, S_ERROR, S_LOBBIES, S_LOBBY, S_START, S_RELAY, S_DROP, S_PONG, S_ENDED };
enum { E_BAD = 1, E_VERSION, E_FULL, E_NOLOBBY, E_LOBBYFULL, E_PLAYING, E_DENIED, E_TOOMANY, E_RATE, E_GAME };

typedef struct {
    int fd;                              /* -1: free */
    uint32_t id, build, ip;
    char name[16], game[GAME_LEN + 1];
    bool hello, ready, dead;
    double tok_msg, tok_bytes, tok_mgmt;   /* flood limits: token buckets */
    struct timespec tok_t;
    unsigned strikes;
    time_t strike_t;
    uint16_t seq;                        /* stamped on this client's relayed messages */
    int lobby, slot;                     /* lobby index or -1; slot in it */
    int player;                          /* number in the running match, or -1 */
    time_t last;
    uint8_t in[MAX_MSG + 2];
    size_t in_n;
    uint8_t *out;
    size_t out_n;
} Client;

typedef struct {
    bool used, playing;
    uint32_t id, build;
    char game[GAME_LEN + 1];
    int max, host;                       /* host: slot */
    int member[MAX_SLOTS];               /* client index or -1 */
    char title[24];
    uint8_t settings[MAX_SETTINGS];
    int settings_n;
} Lobby;

static Client cl[MAX_CLIENTS];
static Lobby lob[MAX_LOBBIES];
static uint32_t next_client = 1, next_lobby = 1;
static bool verbose;
static volatile sig_atomic_t stop;

static void logf_(const char *fmt, ...)
{
    if (!verbose) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* text from the network: printable ASCII only, padded with 0 */
static void clean(char *dst, const uint8_t *src, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && src[i]; i++) dst[k++] = (src[i] >= 32 && src[i] < 127) ? (char)src[i] : '?';
    for (; k < n; k++) dst[k] = 0;
}

/* game id: 1..16 of a-z 0-9 . _ - */
static bool valid_game(const char *g)
{
    size_t n = 0;
    for (; n < GAME_LEN && g[n]; n++)
        if (!((g[n] >= 'a' && g[n] <= 'z') || (g[n] >= '0' && g[n] <= '9') || g[n] == '.' || g[n] == '_' || g[n] == '-')) return false;
    return n > 0;
}

static void send_msg(Client *c, int type, const uint8_t *payload, size_t n)
{
    if (c->fd < 0 || c->dead) return;
    if (c->out_n + n + 3 > OUT_CAP) { c->dead = true; return; }   /* not reading: drop it */
    uint8_t *p = c->out + c->out_n;
    p[0] = (uint8_t)(n + 1); p[1] = (uint8_t)((n + 1) >> 8); p[2] = (uint8_t)type;
    if (n) memcpy(p + 3, payload, n);
    c->out_n += n + 3;
}

static void send_err(Client *c, int code, const char *text)
{
    uint8_t b[80];
    size_t n = strlen(text);
    if (n > sizeof b - 1) n = sizeof b - 1;
    b[0] = (uint8_t)code;
    memcpy(b + 1, text, n);
    send_msg(c, S_ERROR, b, n + 1);
}

static int lobby_count(const Lobby *l) { int n = 0; for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) n++; return n; }

static void send_lobby(Lobby *l)
{
    for (int s = 0; s < MAX_SLOTS; s++) {
        if (l->member[s] < 0) continue;
        uint8_t b[16 + MAX_SLOTS * 18 + MAX_SETTINGS], *p = b;
        put32(p, l->id); p += 4;
        *p++ = (uint8_t)s; *p++ = (uint8_t)l->host; *p++ = (uint8_t)l->max; *p++ = l->playing; *p++ = (uint8_t)lobby_count(l);
        for (int k = 0; k < MAX_SLOTS; k++) {
            if (l->member[k] < 0) continue;
            const Client *m = &cl[l->member[k]];
            *p++ = (uint8_t)k; *p++ = m->ready; memcpy(p, m->name, 16); p += 16;
        }
        *p++ = (uint8_t)l->settings_n;
        memcpy(p, l->settings, (size_t)l->settings_n); p += l->settings_n;
        send_msg(&cl[l->member[s]], S_LOBBY, b, (size_t)(p - b));
    }
}

static void send_list(Client *c)
{
    uint8_t b[1 + MAX_LOBBIES * 47], *p = b + 1;
    int n = 0;
    for (int i = 0; i < MAX_LOBBIES && n < 20; i++) {            /* 20 fit in one message */
        const Lobby *l = &lob[i];
        if (!l->used || l->build != c->build || strncmp(l->game, c->game, GAME_LEN)) continue;
        put32(p, l->id); p += 4;
        *p++ = (uint8_t)lobby_count(l); *p++ = (uint8_t)l->max; *p++ = l->playing;
        memcpy(p, l->title, 24); p += 24;
        memcpy(p, cl[l->member[l->host]].name, 16); p += 16;
        n++;
    }
    b[0] = (uint8_t)n;
    send_msg(c, S_LOBBIES, b, (size_t)(p - b));
}

/* take a client out of its lobby or match */
static void leave(Client *c)
{
    if (c->lobby < 0) return;
    Lobby *l = &lob[c->lobby];
    int player = c->player;
    l->member[c->slot] = -1;
    c->lobby = -1; c->player = -1; c->ready = false;
    if (lobby_count(l) == 0) { logf_("lobby %u closed", (unsigned)l->id); l->used = false; return; }
    bool host_left = l->host == c->slot;                         /* c->slot is still valid here */
    if (l->member[l->host] < 0) for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) { l->host = s; break; }
    if (l->playing && player >= 0 && host_left) {                /* the host is the authority: no host, no match */
        l->playing = false;
        for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) { cl[l->member[s]].player = -1; cl[l->member[s]].ready = false; send_msg(&cl[l->member[s]], S_ENDED, NULL, 0); }
    } else if (l->playing && player >= 0) {
        uint8_t b = (uint8_t)player;
        for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) send_msg(&cl[l->member[s]], S_DROP, &b, 1);
        if (lobby_count(l) < 2) {                                /* nobody left to play against: open the lobby again */
            l->playing = false;
            for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) { cl[l->member[s]].player = -1; cl[l->member[s]].ready = false; send_msg(&cl[l->member[s]], S_ENDED, NULL, 0); }
        }
    }
    send_lobby(l);
}

static void drop(Client *c)
{
    if (c->fd < 0) return;
    leave(c);
    logf_("client %u gone", (unsigned)c->id);
    close(c->fd);
    c->fd = -1;
}

static void handle(Client *c, int type, const uint8_t *p, size_t n)
{
    int ci = (int)(c - cl);
    if (!c->hello) {
        if (type != C_HELLO || n < 1) { send_err(c, E_BAD, "HELLO FIRST"); c->dead = true; return; }
        if (p[0] != PROTO) { send_err(c, E_VERSION, "UPDATE THE GAME"); c->dead = true; return; }
        if (n < 5 + 16 + GAME_LEN) { send_err(c, E_BAD, "BAD HELLO"); c->dead = true; return; }
        c->build = get32(p + 1);
        clean(c->name, p + 5, 16);
        clean(c->game, p + 21, GAME_LEN);
        if (!valid_game(c->game)) { send_err(c, E_GAME, "UNKNOWN GAME"); c->dead = true; return; }
        if (!c->name[0]) memcpy(c->name, "PLAYER", 7);
        c->hello = true;
        uint8_t b[5] = { PROTO };
        put32(b + 1, c->id);
        send_msg(c, S_WELCOME, b, 5);
        logf_("client %u hello '%.16s' build %08x", (unsigned)c->id, c->name, (unsigned)c->build);
        return;
    }
    Lobby *l = c->lobby >= 0 ? &lob[c->lobby] : NULL;
    bool host = l && l->host == c->slot;
    switch (type) {
    case C_LIST: send_list(c); break;
    case C_PING: if (n >= 4) send_msg(c, S_PONG, p, 4); break;
    case C_CREATE: {
        if (n < 25) { send_err(c, E_BAD, "BAD MESSAGE"); break; }
        if (l) leave(c);
        int li = -1;
        for (int i = 0; i < MAX_LOBBIES; i++) if (!lob[i].used) { li = i; break; }
        if (li < 0) { send_err(c, E_TOOMANY, "TOO MANY GAMES RIGHT NOW"); break; }
        l = &lob[li];
        memset(l, 0, sizeof *l);
        l->used = true; l->id = next_lobby++; l->build = c->build;
        memcpy(l->game, c->game, sizeof l->game);
        l->max = p[0] < 2 ? 2 : p[0] > MAX_SLOTS ? MAX_SLOTS : p[0];
        clean(l->title, p + 1, 24);
        for (int s = 0; s < MAX_SLOTS; s++) l->member[s] = -1;
        l->member[0] = ci; l->host = 0;
        c->lobby = li; c->slot = 0; c->ready = false; c->player = -1;
        logf_("lobby %u '%.24s' by %u", (unsigned)l->id, l->title, (unsigned)c->id);
        send_lobby(l);
        break;
    }
    case C_JOIN: {
        if (n < 4) { send_err(c, E_BAD, "BAD MESSAGE"); break; }
        uint32_t id = get32(p);
        Lobby *t = NULL;
        for (int i = 0; i < MAX_LOBBIES; i++) if (lob[i].used && lob[i].id == id && lob[i].build == c->build && !strncmp(lob[i].game, c->game, GAME_LEN)) t = &lob[i];
        if (!t) { send_err(c, E_NOLOBBY, "THAT GAME IS GONE"); break; }
        if (t == l) { send_lobby(l); break; }
        if (t->playing) { send_err(c, E_PLAYING, "THAT GAME HAS STARTED"); break; }
        int slot = -1;
        for (int s = 0; s < t->max; s++) if (t->member[s] < 0) { slot = s; break; }
        if (slot < 0) { send_err(c, E_LOBBYFULL, "THAT GAME IS FULL"); break; }
        if (l) leave(c);
        t->member[slot] = ci;
        c->lobby = (int)(t - lob); c->slot = slot; c->ready = false; c->player = -1;
        send_lobby(t);
        break;
    }
    case C_LEAVE: leave(c); break;
    case C_SETTINGS:
        if (!host || l->playing || n > MAX_SETTINGS) { send_err(c, E_DENIED, "NOT ALLOWED"); break; }
        memcpy(l->settings, p, n); l->settings_n = (int)n;
        send_lobby(l);
        break;
    case C_READY:
        if (!l || l->playing || n < 1) break;
        c->ready = p[0] != 0;
        send_lobby(l);
        break;
    case C_START: {
        if (!host || l->playing) { send_err(c, E_DENIED, "NOT ALLOWED"); break; }
        int cnt = lobby_count(l);
        bool all = true;
        for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0 && s != l->host && !cl[l->member[s]].ready) all = false;
        if (cnt < 2 || !all) { send_err(c, E_DENIED, cnt < 2 ? "NEEDS TWO PLAYERS" : "NOT EVERYONE IS READY"); break; }
        uint32_t seed = (uint32_t)time(NULL) * 2654435761u ^ (uint32_t)rand() ^ l->id << 16;
        l->playing = true;
        int k = 0;
        for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) cl[l->member[s]].player = k++;
        for (int s = 0; s < MAX_SLOTS; s++) {
            if (l->member[s] < 0) continue;
            uint8_t b[9 + MAX_SETTINGS];
            put32(b, seed); b[4] = (uint8_t)cnt; b[5] = (uint8_t)cl[l->member[s]].player;
            b[6] = (uint8_t)cl[l->member[l->host]].player; b[7] = (uint8_t)l->settings_n;
            memcpy(b + 8, l->settings, (size_t)l->settings_n);
            send_msg(&cl[l->member[s]], S_START, b, 8 + (size_t)l->settings_n);
        }
        logf_("lobby %u started, %d players", (unsigned)l->id, cnt);
        send_lobby(l);
        break;
    }
    case C_BCAST:                                                /* host to every other player */
    case C_TO:                                                   /* host to one player: u8 player, bytes */
    case C_TOHOST: {                                             /* any other player to the host */
        if (!l || !l->playing || c->player < 0) break;
        size_t skip = type == C_TO ? 1 : 0;
        if (n < 1 + skip || n - skip > MAX_RELAY) { send_err(c, E_BAD, "BAD MESSAGE"); break; }
        if ((type == C_TOHOST) == host) { send_err(c, E_DENIED, "NOT ALLOWED"); break; }
        uint8_t b[4 + MAX_RELAY];
        c->seq++;
        b[0] = (uint8_t)c->player; b[1] = (uint8_t)c->seq; b[2] = (uint8_t)(c->seq >> 8); b[3] = (uint8_t)(type == C_BCAST ? 0 : type == C_TO ? 1 : 2);
        memcpy(b + 4, p + skip, n - skip);
        for (int s = 0; s < MAX_SLOTS; s++) {
            if (l->member[s] < 0 || l->member[s] == ci) continue;
            if (type == C_TO && cl[l->member[s]].player != p[0]) continue;
            if (type == C_TOHOST && s != l->host) continue;
            send_msg(&cl[l->member[s]], S_RELAY, b, 4 + n - skip);
        }
        break;
    }
    case C_END:
        if (!host || !l->playing) break;
        l->playing = false;
        for (int s = 0; s < MAX_SLOTS; s++) if (l->member[s] >= 0) { cl[l->member[s]].player = -1; cl[l->member[s]].ready = false; send_msg(&cl[l->member[s]], S_ENDED, NULL, 0); }
        send_lobby(l);
        break;
    default: send_err(c, E_BAD, "BAD MESSAGE"); break;
    }
}

/* Flood limits, per connection, token buckets: relay traffic 200 messages/s and 150 KB/s (bursts of 1 s); lobby
 * management (LIST, CREATE, JOIN, LEAVE, SETTINGS, READY, START, END) 10/s with a burst of 30. A message over the
 * limit is dropped; more than 100 drops in 10 s closes the connection. */
static bool allow(Client *c, int type, size_t bytes)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double dt = (double)(now.tv_sec - c->tok_t.tv_sec) + (double)(now.tv_nsec - c->tok_t.tv_nsec) / 1e9;
    if (dt < 0 || dt > 2) dt = 2;
    c->tok_t = now;
    c->tok_msg = c->tok_msg + dt * 200 > 200 ? 200 : c->tok_msg + dt * 200;
    c->tok_bytes = c->tok_bytes + dt * 150000 > 150000 ? 150000 : c->tok_bytes + dt * 150000;
    c->tok_mgmt = c->tok_mgmt + dt * 10 > 30 ? 30 : c->tok_mgmt + dt * 10;
    bool relay = type == C_BCAST || type == C_TO || type == C_TOHOST || type == C_PING;
    bool ok = relay ? (c->tok_msg >= 1 && c->tok_bytes >= (double)bytes) : c->tok_mgmt >= 1;
    if (ok) { if (relay) { c->tok_msg -= 1; c->tok_bytes -= (double)bytes; } else c->tok_mgmt -= 1; return true; }
    if (now.tv_sec - c->strike_t > 10) { c->strikes = 0; c->strike_t = now.tv_sec; }
    if (!relay && c->strikes == 0) send_err(c, E_RATE, "SLOW DOWN");
    if (++c->strikes > 100) { logf_("client %u flooding, closed", (unsigned)c->id); c->dead = true; }
    return false;
}

static void on_readable(Client *c)
{
    ssize_t r = recv(c->fd, c->in + c->in_n, sizeof c->in - c->in_n, 0);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { c->dead = true; return; }
    if (r < 0) return;
    c->in_n += (size_t)r;
    c->last = time(NULL);
    size_t off = 0;
    while (!c->dead && c->in_n - off >= 2) {
        size_t len = (size_t)c->in[off] | (size_t)c->in[off + 1] << 8;
        if (len < 1 || len > MAX_MSG) { c->dead = true; break; }
        if (c->in_n - off < len + 2) break;
        if (allow(c, c->in[off + 2], len + 2)) handle(c, c->in[off + 2], c->in + off + 3, len - 1);
        off += len + 2;
    }
    memmove(c->in, c->in + off, c->in_n - off);
    c->in_n -= off;
}

static void on_writable(Client *c)
{
    while (c->out_n) {
        ssize_t w = send(c->fd, c->out, c->out_n, MSG_NOSIGNAL);
        if (w < 0) { if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) c->dead = true; return; }
        memmove(c->out, c->out + w, c->out_n - (size_t)w);
        c->out_n -= (size_t)w;
    }
}

static void on_accept(int ls)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    int fd = accept(ls, (struct sockaddr *)&a, &al);
    if (fd < 0) return;
    int ci = -1, same = 0, one = 1;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (cl[i].fd < 0) { if (ci < 0) ci = i; }
        else if (cl[i].ip == a.sin_addr.s_addr) same++;
    }
    if (ci < 0 || same >= MAX_PER_IP) { close(fd); return; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    Client *c = &cl[ci];
    uint8_t *out = c->out;
    memset(c, 0, sizeof *c);
    c->out = out; c->fd = fd; c->id = next_client++; c->ip = a.sin_addr.s_addr; c->lobby = -1; c->player = -1; c->last = time(NULL);
    c->tok_msg = 200; c->tok_bytes = 150000; c->tok_mgmt = 30; clock_gettime(CLOCK_MONOTONIC, &c->tok_t);
}

static void on_signal(int s) { (void)s; stop = 1; }

int main(int argc, char **argv)
{
    int port = 27007;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-v")) verbose = true;
        else { fprintf(stderr, "usage: pilobby [-p port] [-v]\n"); return 2; }
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
    for (int i = 0; i < MAX_CLIENTS; i++) {
        cl[i].fd = -1;
        cl[i].out = malloc(OUT_CAP);
        if (!cl[i].out) { fprintf(stderr, "pilobby: out of memory\n"); return 1; }
    }
    int ls = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (ls < 0) { perror("socket"); return 1; }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((uint16_t)port);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) < 0 || listen(ls, 16) < 0) { perror("pilobby: bind/listen"); return 1; }
    fcntl(ls, F_SETFL, fcntl(ls, F_GETFL, 0) | O_NONBLOCK);
    fprintf(stderr, "pilobby: listening on port %d\n", port);

    struct pollfd pf[MAX_CLIENTS + 1];
    int who[MAX_CLIENTS + 1];
    while (!stop) {
        int n = 0;
        pf[n].fd = ls; pf[n].events = POLLIN; pf[n].revents = 0; who[n++] = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (cl[i].fd < 0) continue;
            pf[n].fd = cl[i].fd; pf[n].events = (short)(POLLIN | (cl[i].out_n ? POLLOUT : 0)); pf[n].revents = 0; who[n++] = i;
        }
        if (poll(pf, (nfds_t)n, 1000) < 0 && errno != EINTR) break;
        time_t now = time(NULL);
        for (int k = 0; k < n; k++) {
            if (who[k] < 0) { if (pf[k].revents & POLLIN) on_accept(ls); continue; }
            Client *c = &cl[who[k]];
            if (c->fd < 0) continue;
            if (pf[k].revents & (POLLERR | POLLHUP | POLLNVAL)) c->dead = true;
            if (!c->dead && (pf[k].revents & POLLIN)) on_readable(c);
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {                  /* send what the handlers queued, then tidy up */
            Client *c = &cl[i];
            if (c->fd < 0) continue;
            if (c->out_n) on_writable(c);
            if (now - c->last > IDLE_SECS || (!c->hello && now - c->last > HELLO_SECS)) c->dead = true;
            if (c->dead) drop(c);
        }
    }
    for (int i = 0; i < MAX_CLIENTS; i++) { if (cl[i].fd >= 0) close(cl[i].fd); free(cl[i].out); }
    close(ls);
    return 0;
}
