/*
 * Headless self-test of the pi-lobby client (port/src/net.c) against a running pilobby server.
 *
 *   cc -O1 -Wall -Wextra -DNET_STANDALONE -I port/include -o net_selftest port/nettest/net_selftest.c \
 *      port/src/net.c -lpthread
 *   net_selftest HOST PORT ROLE          ROLE = host | client | fail | watch
 *
 * run-selftest.sh (next to this file) starts a server and runs host + client against it. Exit status 0 = pass.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "net.h"

static int fails;
#define CHECK(c, ...) do { if (c) printf("  ok    " __VA_ARGS__); else { printf("  FAIL  " __VA_ARGS__); fails++; } printf("\n"); fflush(stdout); } while (0)

static int relayBcast, relayTo, relayToHost, lastSeqOk = 1, lastSeq = -1, drops;
static uint8_t lastTo[8];

static void onRelay(int from, int kind, int seq, const uint8_t *d, int len)
{
    (void)from; (void)len;
    if (kind == 0) { relayBcast++; if (lastSeq >= 0 && seq != ((lastSeq + 1) & 0xffff)) lastSeqOk = 0; lastSeq = seq; }
    else if (kind == 1) { relayTo++; memcpy(lastTo, d, len < 8 ? len : 8); }
    else if (kind == 2) relayToHost++;
}
static void onDrop(int p) { (void)p; drops++; }

static int waitFor(int (*cond)(void), double secs)
{
    uint64_t end = netNowUs() + (uint64_t)(secs * 1e6);
    while (netNowUs() < end) {
        netPump();
        if (cond()) return 1;
        if (netState() == NETC_ERROR) return cond();
        usleep(2000);
    }
    return cond();
}
static int cOnline(void) { return netState() == NETC_ONLINE; }
static int cLobby(void) { return netLobby()->valid; }
static int cLobby2(void) { return netLobby()->valid && netLobby()->n == 2; }
static int cReady(void) { const NetLobby *l = netLobby(); return l->valid && l->n == 2 && l->m[1].ready; }
static int gotStart;
static NetStart st;
static int cStart(void) { if (!gotStart && netTakeStart(&st)) gotStart = 1; return gotStart; }
static int cEnded(void) { return netTakeEnded(); }
static int cErr(void) { return netState() == NETC_ERROR; }
static int cList(void) { int n; netLobbies(&n); return n > 0; }
static int cToHost50(void) { return relayToHost >= 50; }
static int cBcast(void) { return relayBcast >= 20; }
static int cTo(void) { return relayTo >= 1; }
static int cSettings(void) { const NetLobby *l = netLobby(); return l->valid && l->settingsLen == 6; }

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: net_selftest HOST PORT host|client|fail|watch\n"); return 2; }
    const char *host = argv[1];
    int port = atoi(argv[2]);
    const char *role = argv[3];
    NetMatchSink sink = { onRelay, onDrop };
    netSetMatchSink(&sink);
    printf("role %s, build id %08x\n", role, netBuildId());

    if (!strcmp(role, "fail")) {
        uint64_t t0 = netNowUs();
        netStart(host, port, "FAILER");
        CHECK(waitFor(cErr, 20), "connection to a closed port ends in NETC_ERROR");
        CHECK(netErrorKind() == NETE_UNREACHABLE, "error kind is UNREACHABLE (%s)", netErrorText());
        CHECK(netNowUs() - t0 < 10000000, "and it took %.1f s", (netNowUs() - t0) / 1e6);
        netStart("no-such-host.invalid", 27007, "FAILER");
        CHECK(waitFor(cErr, 20), "unknown host name ends in NETC_ERROR (%s)", netErrorText());
        netStart(host, port, "A");
        netStop();
        CHECK(netState() == NETC_OFF, "netStop while the connect thread runs does not block or crash");
        netStart(host, port, "FAILER");
        netStart(host, port, "FAILER2");
        netStop();
        usleep(300000);
        CHECK(1, "start/start/stop abandoned jobs cleanly");
        return fails ? 1 : 0;
    }

    if (!strcmp(role, "watch")) {
        /* connect, stay up until the server dies (the wrapper kills it), then reconnect when it is back */
        netStart(host, port, "WATCHER");
        CHECK(waitFor(cOnline, 10), "online");
        netSendCreate(2, "watch game");
        CHECK(waitFor(cLobby, 5), "in a lobby");
        printf("  (waiting for the server to be killed)\n"); fflush(stdout);
        CHECK(waitFor(cErr, 60), "the lost server shows as NETC_ERROR (%s)", netErrorText());
        CHECK(netErrorKind() == NETE_UNREACHABLE || netErrorKind() == NETE_TIMEOUT, "error kind %d", netErrorKind());
        CHECK(!netLobby()->valid, "the lobby is forgotten");
        printf("  (waiting for the server to come back)\n"); fflush(stdout);
        int ok = 0;
        for (int i = 0; i < 30 && !ok; i++) {
            netStart(host, port, "WATCHER");
            ok = waitFor(cOnline, 3);
            if (!ok) usleep(500000);
        }
        CHECK(ok, "reconnected with netStart after the restart");
        return fails ? 1 : 0;
    }

    netStart(host, port, !strcmp(role, "host") ? "HOSTY" : "CLIENTY");
    CHECK(waitFor(cOnline, 10), "WELCOME received, client id %u", netClientId());
    CHECK(netState() == NETC_ONLINE, "state ONLINE");

    if (!strcmp(role, "host")) {
        uint8_t set[6] = { 1, 2, 3, 4, 5, 6 };
        netSendCreate(3, "selftest game");
        CHECK(waitFor(cLobby, 5), "CREATE answered by LOBBY, slot %d host %d max %d", netLobby()->yourSlot, netLobby()->hostSlot, netLobby()->max);
        netSendSettings(set, 6);
        CHECK(waitFor(cSettings, 5), "SETTINGS echoed back in LOBBY");
        CHECK(waitFor(cLobby2, 30), "a second player joined");
        CHECK(waitFor(cReady, 30), "second player is ready");
        netSendStart();
        CHECK(waitFor(cStart, 5), "START: players %d you %d host %d seed %u settings %d", st.players, st.yourPlayer, st.hostPlayer, st.seed, st.settingsLen);
        CHECK(st.players == 2 && st.yourPlayer == st.hostPlayer && st.settingsLen == 6 && st.settings[5] == 6, "START contents");
        for (int i = 0; i < 30; i++) {
            uint8_t b[40]; memset(b, i, sizeof b);
            netSendBcast(b, sizeof b);
            netPump(); usleep(5000);
        }
        { uint8_t b[4] = { 9, 8, 7, 6 }; netSendTo(1, b, 4); }
        CHECK(waitFor(cToHost50, 20), "50 TOHOST messages received (%d)", relayToHost);
        netSendEnd();
        CHECK(waitFor(cLobby, 2) && waitFor(cEnded, 5), "END -> ENDED");
        NetStats s; netGetStats(&s);
        CHECK(s.rttMs > 0 || s.txMsgs > 0, "stats: tx %llu B %u msgs, rx %llu B %u msgs, rtt %u ms", (unsigned long long)s.txBytes, s.txMsgs, (unsigned long long)s.rxBytes, s.rxMsgs, s.rttMs);
        netSendLeave();
        netPump();
        netStop();
    } else {
        int tries = 0;
        for (;;) {
            netSendList();
            if (waitFor(cList, 1)) break;
            if (++tries > 40) break;
        }
        int n; const NetLobbyInfo *li = netLobbies(&n);
        CHECK(n > 0, "LOBBIES lists %d game(s)", n);
        if (n > 0) CHECK(!strcmp(li[0].title, "selftest game") && !strcmp(li[0].host, "HOSTY") && li[0].max == 3, "listing: '%s' host '%s' %d/%d", li[0].title, li[0].host, li[0].players, li[0].max);
        if (n > 0) netSendJoin(li[0].id);
        CHECK(waitFor(cLobby2, 5), "JOIN answered by LOBBY with 2 players");
        CHECK(netLobby()->settingsLen == 6, "settings visible to the joiner");
        netSendReady(1);
        CHECK(waitFor(cStart, 30), "START: you %d host %d", st.yourPlayer, st.hostPlayer);
        CHECK(waitFor(cBcast, 10) && relayBcast >= 20, "BCAST received (%d), sequence numbers consecutive: %d", relayBcast, lastSeqOk);
        CHECK(waitFor(cTo, 5) && lastTo[0] == 9 && lastTo[3] == 6, "TO received");
        for (int i = 0; i < 50; i++) { uint8_t b[20]; memset(b, i, sizeof b); netSendToHost(b, sizeof b); netPump(); usleep(3000); }
        CHECK(waitFor(cEnded, 20), "ENDED after the host ended the match");
        CHECK(waitFor(cLobby, 5), "back in the (open) lobby");
        netSendLeave();
        netPump();
        netStop();
    }
    printf("%s\n", fails ? "SELFTEST FAILED" : "SELFTEST PASSED");
    return fails ? 1 : 0;
}
