/*
 * pigames.c - pi-games menu integration: leaving the game (touch corners,
 * Start+Back, web-remote `q`) and the web remote's private pipe.
 * Logic follows sm64pi's pi/controller_pg.c (confirmed on the real Pi).
 * See pigames.h for the threading contract.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <SDL.h>

#include "platform.h"
#include "system.h"
#include "pigames.h"

/* <stdlib.h> is the N64 stub in C TUs (see port/shim/stdlib.h): declare what we use. */
extern int atexit(void (*)(void));

#ifdef __linux__
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define HOLD_MS   2000u    /* corners, or Start + Back, held this long: leave */
#define CORNER_X  0.12f    /* each top corner: this share of the width ...    */
#define CORNER_Y  0.20f    /* ... and of the height                           */

/* ------------------------------------------------------------------------ */
/* Shared state                                                              */
/* ------------------------------------------------------------------------ */

static int          s_inited;
static SDL_atomic_t s_quit;          /* `q` from the remote */
static SDL_atomic_t s_frameReq;      /* requested picture width, 0 = none */
static SDL_atomic_t s_padHeld;       /* Start+Back held on some controller */
static SDL_mutex   *s_padMx;
static PgRemotePad  s_rpad[4];
static int          s_rpadOn[4];

/* Touch points from the remote's d/m/u lines (pump thread only). */
#define MAX_PTS 16
typedef struct { int on; int id; float x, y; } Pt;
static Pt s_pts[MAX_PTS];

static void ptSet(int id, int on, float x, float y)
{
    int freeI = -1;
    for (int i = 0; i < MAX_PTS; i++) {
        if (s_pts[i].on && s_pts[i].id == id) {
            if (on) { s_pts[i].x = x; s_pts[i].y = y; } else s_pts[i].on = 0;
            return;
        }
        if (!s_pts[i].on && freeI < 0) freeI = i;
    }
    if (on && freeI >= 0) { s_pts[freeI].on = 1; s_pts[freeI].id = id; s_pts[freeI].x = x; s_pts[freeI].y = y; }
}

/* ------------------------------------------------------------------------ */
/* BMP writer / scaler (portable)                                            */
/* ------------------------------------------------------------------------ */

static int fitRect(int w, int h, int ow, int oh, int *x, int *y, int *fw, int *fh)
{
    if ((long)w * oh >= (long)h * ow) { *fw = ow; *fh = (int)((long)ow * h / w); }
    else                              { *fh = oh; *fw = (int)((long)oh * w / h); }
    if (*fw < 1) *fw = 1;
    if (*fh < 1) *fh = 1;
    *x = (ow - *fw) / 2; *y = (oh - *fh) / 2;
    return 0;
}

int pgWriteBMPFile(const char *path, const unsigned char *px, int w, int h,
                   int bpp, int flip_y, int out_w)
{
    if (!px || !path || w < 1 || h < 1 || w > 8192 || h > 8192 ||
        (bpp != 3 && bpp != 4) || out_w < 16 || out_w > 4096)
        return -1;
    const int ow = out_w, oh = out_w * 9 / 16;
    const size_t stride = ((size_t)ow * 3 + 3) & ~(size_t)3;
    const size_t dataSize = stride * (size_t)oh;
    uint8_t *out = (uint8_t *)SDL_calloc(1, dataSize);      /* zero = black bars */
    int *xmap = (int *)SDL_malloc(sizeof(int) * (size_t)ow);
    if (!out || !xmap) { SDL_free(out); SDL_free(xmap); return -1; }

    int fx, fy, fw, fh;
    fitRect(w, h, ow, oh, &fx, &fy, &fw, &fh);
    for (int x = 0; x < fw; x++) xmap[x] = (int)((long)x * w / fw);
    /* BMP rows run bottom-up: out row r (0 = bottom of the picture). */
    for (int y = 0; y < fh; y++) {
        int srcRowFromTop = (int)((long)y * h / fh);              /* y counts from the top of the scaled picture */
        int srcRow = flip_y ? (h - 1 - srcRowFromTop) : srcRowFromTop;
        const uint8_t *row = px + (size_t)srcRow * (size_t)w * (size_t)bpp;
        int outRowFromBottom = oh - 1 - (y + fy);
        uint8_t *o = out + (size_t)outRowFromBottom * stride + (size_t)fx * 3;
        for (int x = 0; x < fw; x++) {
            const uint8_t *s = row + (size_t)xmap[x] * (size_t)bpp;
            o[0] = s[2]; o[1] = s[1]; o[2] = s[0];                /* BMP is BGR */
            o += 3;
        }
    }
    SDL_free(xmap);

    uint32_t size = 54u + (uint32_t)dataSize;
    uint8_t hd[54];
    memset(hd, 0, sizeof hd);
    hd[0] = 'B'; hd[1] = 'M';
    hd[2] = (uint8_t)size; hd[3] = (uint8_t)(size >> 8); hd[4] = (uint8_t)(size >> 16); hd[5] = (uint8_t)(size >> 24);
    hd[10] = 54; hd[14] = 40;
    hd[18] = (uint8_t)ow; hd[19] = (uint8_t)(ow >> 8); hd[20] = (uint8_t)(ow >> 16);
    hd[22] = (uint8_t)oh; hd[23] = (uint8_t)(oh >> 8); hd[24] = (uint8_t)(oh >> 16);
    hd[26] = 1; hd[28] = 24;
    hd[34] = (uint8_t)dataSize; hd[35] = (uint8_t)(dataSize >> 8); hd[36] = (uint8_t)(dataSize >> 16); hd[37] = (uint8_t)(dataSize >> 24);
    FILE *f = fopen(path, "wb");
    int ok = 0;
    if (f) {
        ok = fwrite(hd, 1, 54, f) == 54 && fwrite(out, 1, dataSize, f) == dataSize;
        if (fclose(f) != 0) ok = 0;
    }
    SDL_free(out);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------------ */
/* Linux: remote pipe, /dev/input touch fallback, signals                    */
/* ------------------------------------------------------------------------ */

#ifdef __linux__

static int  s_rfd = -1;
static char s_rdir[96];
static char s_rbuf[1024];
static int  s_rbufN;
static char s_infoPath[160], s_framePath[160], s_tmpPath[160];   /* also used by the signal handler */

static void cleanupFiles(void)
{
    if (s_infoPath[0])  unlink(s_infoPath);
    if (s_framePath[0]) unlink(s_framePath);
    if (s_tmpPath[0])   unlink(s_tmpPath);
}

static void onSignal(int sig)
{
    cleanupFiles();                 /* unlink is async-signal-safe */
    signal(sig, SIG_DFL);
    raise(sig);
}

#define EV_DEVS  4
#define EV_SLOTS 16
typedef struct {
    int fd, cur, minx, maxx, miny, maxy, mt;
    struct { int on; float x, y; } s[EV_SLOTS];
} EvDev;
static EvDev s_evd[EV_DEVS];
static int   s_nEvd;
static int   s_evOn;

static int   evBit(const unsigned long *a, int b) { return (a[b / (int)(8 * sizeof(long))] >> (b % (int)(8 * sizeof(long)))) & 1; }
static float evNorm(int v, int lo, int hi)
{
    float n = hi > lo ? (float)(v - lo) / (float)(hi - lo) : 0.0f;
    return n < 0 ? 0 : n > 1 ? 1 : n;
}

static void evScan(void)
{
    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && s_nEvd < EV_DEVS) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char p[300];
        snprintf(p, sizeof p, "/dev/input/%s", e->d_name);
        int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned long ab[(ABS_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = { 0 };
        unsigned long kb[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = { 0 };
        unsigned long pb[1] = { 0 };
        struct input_absinfo ax, ay;
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof ab), ab);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof kb), kb);
        ioctl(fd, EVIOCGPROP(sizeof pb), pb);
        int mt = evBit(ab, ABS_MT_POSITION_X) && evBit(ab, ABS_MT_POSITION_Y);
        int st = evBit(ab, ABS_X) && evBit(ab, ABS_Y) && evBit(kb, BTN_TOUCH);
        int direct = (pb[0] >> INPUT_PROP_DIRECT) & 1;
        int pad = evBit(kb, BTN_SOUTH) || evBit(kb, BTN_TOOL_FINGER);   /* a gamepad or laptop touchpad: not the screen */
        if ((!mt && !st) || pad || (!direct && !mt) ||
            ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &ax) != 0 ||
            ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &ay) != 0) {
            close(fd);
            continue;
        }
        EvDev *v = &s_evd[s_nEvd];
        memset(v, 0, sizeof *v);
        v->fd = fd; v->mt = mt;
        v->minx = ax.minimum; v->maxx = ax.maximum; v->miny = ay.minimum; v->maxy = ay.maximum;
        sysLogPrintf(LOG_NOTE, "pigames: reading touch from %s", p);
        s_nEvd++;
    }
    closedir(d);
}

static void evPoll(void)
{
    for (int k = 0; k < s_nEvd; k++) {
        EvDev *v = &s_evd[k];
        struct input_event ev[64];
        for (;;) {
            ssize_t r = read(v->fd, ev, sizeof ev);
            if (r < (ssize_t)sizeof ev[0]) break;
            for (int i = 0; i < (int)(r / (ssize_t)sizeof ev[0]); i++) {
                const struct input_event *e = &ev[i];
                if (e->type == EV_ABS) {
                    if (e->code == ABS_MT_SLOT) v->cur = e->value < 0 ? 0 : e->value >= EV_SLOTS ? EV_SLOTS - 1 : e->value;
                    else if (e->code == ABS_MT_TRACKING_ID) v->s[v->cur].on = e->value >= 0;
                    else if (e->code == ABS_MT_POSITION_X) v->s[v->cur].x = evNorm(e->value, v->minx, v->maxx);
                    else if (e->code == ABS_MT_POSITION_Y) v->s[v->cur].y = evNorm(e->value, v->miny, v->maxy);
                    else if (!v->mt && e->code == ABS_X) v->s[0].x = evNorm(e->value, v->minx, v->maxx);
                    else if (!v->mt && e->code == ABS_Y) v->s[0].y = evNorm(e->value, v->miny, v->maxy);
                } else if (e->type == EV_KEY && e->code == BTN_TOUCH && !v->mt) {
                    v->s[0].on = e->value != 0;
                }
            }
        }
    }
}

static void remoteStart(void)
{
    const char *on = getenv("PG_REMOTE");
    if (!on || on[0] != '1') return;
    struct stat st;
    snprintf(s_rdir, sizeof s_rdir, "/dev/shm/pg-remote-%u", (unsigned)getuid());
    if (mkdir(s_rdir, 0700) != 0 && errno != EEXIST) return;
    if (stat(s_rdir, &st) != 0 || st.st_uid != getuid() || !S_ISDIR(st.st_mode)) return;
    char path[160];
    snprintf(path, sizeof path, "%s/in", s_rdir);
    if (mkfifo(path, 0600) != 0 && errno != EEXIST) return;
    s_rfd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (s_rfd < 0) return;
    if (fstat(s_rfd, &st) != 0 || !S_ISFIFO(st.st_mode)) { close(s_rfd); s_rfd = -1; return; }
    char junk[256];
    while (read(s_rfd, junk, sizeof junk) > 0) { }       /* drop stale input */
    snprintf(s_infoPath, sizeof s_infoPath, "%s/info", s_rdir);
    snprintf(s_framePath, sizeof s_framePath, "%s/frame.bmp", s_rdir);
    snprintf(s_tmpPath, sizeof s_tmpPath, "%s/frame.tmp", s_rdir);
    FILE *f = fopen(s_infoPath, "w");
    if (f) { fputs("goldeneye\n", f); fclose(f); }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sysLogPrintf(LOG_NOTE, "pigames: web remote channel on (%s)", s_rdir);
}

static void remoteLine(const char *ln)
{
    int a = 0;
    float x = 0, y = 0;
    if ((ln[0] == 'd' || ln[0] == 'm') && sscanf(ln + 1, "%d %f %f", &a, &x, &y) == 3 && a >= 0 && a < 10) {
        ptSet(1000 + a, 1, x / 960.0f, y / 540.0f);
    } else if (ln[0] == 'u' && sscanf(ln + 1, "%d", &a) == 1 && a >= 0 && a < 10) {
        ptSet(1000 + a, 0, 0, 0);
    } else if (ln[0] == 'p') {
        float v[6];
        unsigned held = 0;
        if (sscanf(ln + 1, "%d %f %f %f %f %f %f %u", &a, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &held) == 8 &&
            a >= 0 && a < 4) {
            SDL_LockMutex(s_padMx);
            s_rpadOn[a] = 1;
            s_rpad[a].held = held;
            for (int k = 0; k < 6; k++) s_rpad[a].ax[k] = v[k] < -1 ? -1 : v[k] > 1 ? 1 : v[k];
            SDL_UnlockMutex(s_padMx);
        }
    } else if (ln[0] == 'P' && sscanf(ln + 1, "%d", &a) == 1 && a >= 0 && a < 4) {
        SDL_LockMutex(s_padMx);
        s_rpadOn[a] = 0;
        memset(&s_rpad[a], 0, sizeof s_rpad[a]);
        SDL_UnlockMutex(s_padMx);
    } else if (ln[0] == 'q') {
        SDL_AtomicSet(&s_quit, 1);
    } else if (ln[0] == 's') {
        int w = 320;
        if (sscanf(ln + 1, "%d", &w) != 1) w = 320;
        pgRemoteRequestFrame(w);
    }
}

static void remotePoll(void)
{
    if (s_rfd < 0) return;
    for (int guard = 0; guard < 64; guard++) {
        char *nl;
        while ((nl = (char *)memchr(s_rbuf, '\n', (size_t)s_rbufN))) {
            *nl = 0;
            remoteLine(s_rbuf);
            int used = (int)(nl - s_rbuf) + 1;
            s_rbufN -= used;
            memmove(s_rbuf, nl + 1, (size_t)s_rbufN);
        }
        if (s_rbufN == (int)sizeof s_rbuf) s_rbufN = 0;      /* overlong junk line */
        ssize_t r = read(s_rfd, s_rbuf + s_rbufN, sizeof s_rbuf - (size_t)s_rbufN);
        if (r <= 0) break;
        s_rbufN += (int)r;
    }
}

void pigamesShutdown(void)
{
    cleanupFiles();
    if (s_rfd >= 0) { close(s_rfd); s_rfd = -1; }
    for (int k = 0; k < s_nEvd; k++) close(s_evd[k].fd);
    s_nEvd = 0;
}

int pgRemoteActive(void) { return s_rfd >= 0; }

int pgRemoteWriteFrameBMP(const unsigned char *px, int w, int h, int bpp, int flip_y, int out_w)
{
    if (s_rfd < 0) return -1;
    if (pgWriteBMPFile(s_tmpPath, px, w, h, bpp, flip_y, out_w) != 0) return -1;
    return rename(s_tmpPath, s_framePath) == 0 ? 0 : -1;
}

#else  /* !__linux__ : no pipe, no evdev; stubs */

static int  s_evOn;
static void evScan(void) {}
static void evPoll(void) {}
static void remoteStart(void) {}
static void remotePoll(void) {}
void pigamesShutdown(void) {}
int  pgRemoteActive(void) { return 0; }
int  pgRemoteWriteFrameBMP(const unsigned char *px, int w, int h, int bpp, int flip_y, int out_w)
{ (void)px; (void)w; (void)h; (void)bpp; (void)flip_y; (void)out_w; return -1; }
#endif

/* ------------------------------------------------------------------------ */
/* Common                                                                    */
/* ------------------------------------------------------------------------ */

void pgRemoteRequestFrame(int width)
{
    SDL_AtomicSet(&s_frameReq, width >= 960 ? 960 : width >= 640 ? 640 : width >= 480 ? 480 : 320);
}

int pgRemoteTakeFrameRequest(void)
{
    if (!pgRemoteActive()) return 0;
    return SDL_AtomicSet(&s_frameReq, 0);      /* returns the previous value */
}

void pigamesNotePadLeaveHeld(int held) { SDL_AtomicSet(&s_padHeld, held ? 1 : 0); }

int pigamesRemotePad(int slot, PgRemotePad *out)
{
    if (slot < 0 || slot > 3 || !s_padMx) return 0;
    SDL_LockMutex(s_padMx);
    int on = s_rpadOn[slot];
    if (on && out) *out = s_rpad[slot];
    SDL_UnlockMutex(s_padMx);
    return on;
}

int pigamesRemoteMask(void)
{
    int m = 0;
    if (!s_padMx) return 0;
    SDL_LockMutex(s_padMx);
    for (int i = 0; i < 4; i++) if (s_rpadOn[i]) m |= 1 << i;
    SDL_UnlockMutex(s_padMx);
    return m;
}

void pigamesInit(void)
{
    if (s_inited) return;
    s_inited = 1;
    s_padMx = SDL_CreateMutex();
    /* Pads must keep reporting while the window is not focused (the menu may
     * own focus for a moment); must be set before the joystick subsystem. */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    remoteStart();
    atexit(pigamesShutdown);
}

int pigamesPoll(void)
{
    static Uint32 touchSince, padSince, nextScan;
    if (!s_inited) return 0;
    Uint32 now = SDL_GetTicks();

    remotePoll();

    if (now >= nextScan) {
        nextScan = now + 1000;
        if (!s_evOn && now > 3000 && SDL_GetNumTouchDevices() == 0) { s_evOn = 1; evScan(); }
    }
    if (s_evOn) evPoll();

    int tl = 0, tr = 0;
#define CORNER(px, py) do { if ((py) < CORNER_Y) { if ((px) < CORNER_X) tl = 1; if ((px) > 1.0f - CORNER_X) tr = 1; } } while (0)
    for (int d = 0, n = SDL_GetNumTouchDevices(); d < n; d++) {
        SDL_TouchID t = SDL_GetTouchDevice(d);
        if (t == (SDL_TouchID)SDL_MOUSE_TOUCHID) continue;
        for (int j = 0, nf = SDL_GetNumTouchFingers(t); j < nf; j++) {
            SDL_Finger *f = SDL_GetTouchFinger(t, j);
            if (f) CORNER(f->x, f->y);
        }
    }
    for (int i = 0; i < MAX_PTS; i++) if (s_pts[i].on) CORNER(s_pts[i].x, s_pts[i].y);
#ifdef __linux__
    for (int k = 0; k < s_nEvd; k++)
        for (int s = 0; s < EV_SLOTS; s++)
            if (s_evd[k].s[s].on) CORNER(s_evd[k].s[s].x, s_evd[k].s[s].y);
#endif
#undef CORNER
    if (tl && tr) { if (!touchSince) touchSince = now ? now : 1; } else touchSince = 0;
    if (SDL_AtomicGet(&s_padHeld)) { if (!padSince) padSince = now ? now : 1; } else padSince = 0;

    if (SDL_AtomicGet(&s_quit) ||
        (touchSince && now - touchSince >= HOLD_MS) ||
        (padSince && now - padSince >= HOLD_MS)) {
        sysLogPrintf(LOG_INFO, "pigames: leaving (%s)",
                     SDL_AtomicGet(&s_quit) ? "remote q" : touchSince && now - touchSince >= HOLD_MS ? "touch corners" : "Start+Back");
        return 1;
    }
    return 0;
}
