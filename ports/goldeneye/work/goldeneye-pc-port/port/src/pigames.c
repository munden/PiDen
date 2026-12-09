/*
 * pigames.c - the PiDen glue: the port's one connection to bridge/piden_bridge.c.
 *
 * Contract: docs/ARCHITECTURE.md ("Remote channel", "Bindings", "Environment"). The bridge opens $PIDEN_RUN (the
 * remote's fifo, `info` = goldeneye, frame.bmp), reads $PIDEN_BINDINGS, watches every pad for the home combo and
 * serves the web remote's virtual controllers. This file keeps the names the port already uses (pigamesInit,
 * pigamesPoll, pgRemoteTakeFrameRequest, ...) so video.c and the renderer needed no change.
 *
 * Leaving: pigamesPoll() returns nonzero after the remote's `q`, the Guide button, Start+Back (held
 * $PIDEN_HOME_HOLD_MS) or a SIGTERM; video.c then runs portQuit(0): save, _exit. SIGTERM/SIGINT/SIGHUP take
 * the same path (the handler only sets a flag; the next poll leaves) and, if the game thread never gets there
 * (a hang), a second signal or a 5 s alarm saves nothing more and _exit()s.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <SDL.h>

#include "platform.h"
#include "system.h"
#include "pigames.h"
#include "pidenglue.h"

/* <stdlib.h> is the N64 stub in C TUs (see port/shim/stdlib.h): declare what we use. */
extern int atexit(void (*)(void));
extern char *getenv(const char *);
extern void _exit(int) __attribute__((noreturn));

#ifdef __linux__
#include <signal.h>
#include <unistd.h>
#endif

static int s_inited;
static volatile int s_sigQuit;

#ifdef __linux__
static void onSignal(int sig)
{
    if (getenv("PIDEN_DEBUG_SIGNALS")) { char m[] = "pigames: signal N\n"; m[15] = (char)('0' + sig / 10 % 10); m[16] = (char)('0' + sig % 10); if (write(2, m, sizeof m - 1)) { } }
    if (s_sigQuit) _exit(0);        /* second signal: the poll never got to run; nothing left to wait for */
    s_sigQuit = 1;
    alarm(5);                       /* SIGALRM (default action) ends a game thread that never polls */
}
#endif

void pigamesInit(void)
{
    if (s_inited) return;
    s_inited = 1;
    /* The port has its own keyboard and mouse scheme (ge007.ini [Input] / [Bind]); the bridge serves pads and the
     * web remote. bindings.ini `key.*` entries are therefore not used by this game. */
    pidenInit("goldeneye");
#ifdef __linux__
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = onSignal;
    sa.sa_flags = SA_RESTART;                 /* Xlib and SDL must not see EINTR on their blocking reads */
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
#endif
    atexit(pigamesShutdown);
}

void pigamesShutdown(void)
{
    pidenShutdown();
}

int pigamesPoll(void)
{
    if (!s_inited) return 0;
    pidenPoll();
    if (s_sigQuit) {
        sysLogPrintf(LOG_INFO, "pigames: leaving (signal)");
        return 1;
    }
    if (pidenShouldQuit()) {
        sysLogPrintf(LOG_INFO, "pigames: leaving (home combo or remote q)");
        return 1;
    }
    return 0;
}

int pgRemoteActive(void) { return pidenRemoteActive(); }

int pgRemoteTakeFrameRequest(void) { return pidenFrameWanted(); }

int pgRemoteWriteFrameBMP(const unsigned char *px, int w, int h, int bpp, int flip_y, int out_w)
{
    (void)out_w;                    /* the bridge writes the width that was asked for */
    if (bpp != 4 || !pidenRemoteActive()) return -1;
    pidenFramePut(px, w, h, flip_y != 0);
    return 0;
}
