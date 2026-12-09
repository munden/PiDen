#include "evwatch.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ core */
unsigned evcombo_parse(const char *list) {
    unsigned m = 0;
    if (!list) return 0;
    if (strstr(list, "guide")) m |= EVC_GUIDE;
    if (strstr(list, "start+back")) m |= EVC_STARTBACK;
    if (strstr(list, "l+r+start")) m |= EVC_LRSTART;
    return m;
}

void evcore_init(EvCore *c, int hold_ms, unsigned combos) {
    memset(c, 0, sizeof *c);
    c->hold_ms = hold_ms > 0 ? hold_ms : 1500;
    c->combos = combos;
}

int evcore_active(const EvCore *c) {
    for (int i = 0; i < EVW_MAXDEV; i++) {
        const EvDevState *d = &c->dev[i];
        if (c->esc[i]) return 1;
        if ((c->combos & EVC_GUIDE) && d->mode) return 1;
        if ((c->combos & EVC_STARTBACK) && d->start && d->sel) return 1;
        if ((c->combos & EVC_LRSTART) && d->tl && d->tr && d->start) return 1;
    }
    return 0;
}

static void recompute(EvCore *c, int64_t now) {
    if (evcore_active(c)) {
        if (!c->since) c->since = now ? now : 1;
    } else {
        c->since = 0;
        c->fired = 0;
    }
}

void evcore_feed(EvCore *c, int dev, const struct input_event *ev, int64_t now) {
    if (dev < 0 || dev >= EVW_MAXDEV || ev->type != EV_KEY || ev->value > 1 || ev->value < 0) return;
    unsigned char v = (unsigned char)ev->value;
    switch (ev->code) {
    case BTN_MODE: c->dev[dev].mode = v; break;
    case BTN_START: c->dev[dev].start = v; break;
    case BTN_SELECT: c->dev[dev].sel = v; break;
    case BTN_TL: c->dev[dev].tl = v; break;
    case BTN_TR: c->dev[dev].tr = v; break;
    case KEY_ESC: c->esc[dev] = v; break;
    default: return;
    }
    recompute(c, now);
}

void evcore_remove(EvCore *c, int dev, int64_t now) {
    if (dev < 0 || dev >= EVW_MAXDEV) return;
    memset(&c->dev[dev], 0, sizeof c->dev[dev]);
    c->esc[dev] = 0;
    recompute(c, now);
}

int evcore_due(EvCore *c, int64_t now) {
    if (c->since && !c->fired && now - c->since >= c->hold_ms) {
        c->fired = 1;
        return 1;
    }
    return 0;
}

int64_t evcore_deadline(const EvCore *c) {
    return (c->since && !c->fired) ? c->since + c->hold_ms : -1;
}

/* --------------------------------------------------------------- watcher */
typedef struct {
    char path[48];
    int fd; /* -1: ignored (not a pad / keyboard) or gone */
    int dev, seen;
} Slot;

struct Evw {
    EvCore core;
    Slot slot[EVW_MAXDEV];
    int n;
    int64_t next_scan;
};

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int bit(const unsigned char *a, int b) { return (a[b / 8] >> (b % 8)) & 1; }

static int wanted(int fd) {
    unsigned char keys[(KEY_MAX + 7) / 8];
    memset(keys, 0, sizeof keys);
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0) return 0;
    return bit(keys, BTN_GAMEPAD) || bit(keys, BTN_JOYSTICK) || bit(keys, KEY_ESC);
}

static void rescan(Evw *w) {
    for (int i = 0; i < w->n; i++) w->slot[i].seen = 0;
    DIR *d = opendir("/dev/input");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, "event", 5) != 0) continue;
            char path[48];
            if (strlen(e->d_name) > 24) continue;
            snprintf(path, sizeof path, "/dev/input/%.30s", e->d_name);
            int found = -1;
            for (int i = 0; i < w->n; i++) if (!strcmp(w->slot[i].path, path)) found = i;
            if (found >= 0) { w->slot[found].seen = 1; continue; }
            if (w->n >= EVW_MAXDEV) continue;
            Slot *s = &w->slot[w->n];
            memset(s, 0, sizeof *s);
            snprintf(s->path, sizeof s->path, "%s", path);
            s->dev = w->n;
            s->seen = 1;
            s->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (s->fd >= 0 && !wanted(s->fd)) { close(s->fd); s->fd = -1; }
            w->n++;
        }
        closedir(d);
    }
    /* drop vanished devices (keep slot indices stable: mark as dead path) */
    for (int i = 0; i < w->n; i++) {
        Slot *s = &w->slot[i];
        if (!s->seen && s->path[0]) {
            if (s->fd >= 0) close(s->fd);
            s->fd = -1;
            s->path[0] = 0;
            evcore_remove(&w->core, s->dev, mono_ms());
        }
    }
}

Evw *evw_new(int hold_ms, unsigned combos) {
    Evw *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    evcore_init(&w->core, hold_ms, combos);
    rescan(w);
    w->next_scan = mono_ms() + 2000;
    return w;
}

void evw_free(Evw *w) {
    if (!w) return;
    for (int i = 0; i < w->n; i++) if (w->slot[i].fd >= 0) close(w->slot[i].fd);
    free(w);
}

int evw_device_count(const Evw *w) {
    int c = 0;
    for (int i = 0; i < w->n; i++) if (w->slot[i].fd >= 0) c++;
    return c;
}

int evw_wait(Evw *w, int timeout_ms, const sigset_t *mask) {
    int64_t now = mono_ms();
    int64_t limit = now + timeout_ms;
    int64_t dl = evcore_deadline(&w->core);
    if (dl >= 0 && dl < limit) limit = dl;
    if (w->next_scan < limit) limit = w->next_scan;
    int64_t to = limit - now;
    if (to < 0) to = 0;

    struct pollfd p[EVW_MAXDEV];
    int map[EVW_MAXDEV], n = 0;
    for (int i = 0; i < w->n; i++)
        if (w->slot[i].fd >= 0) { p[n].fd = w->slot[i].fd; p[n].events = POLLIN; p[n].revents = 0; map[n++] = i; }
    struct timespec ts = {(time_t)(to / 1000), (long)(to % 1000) * 1000000L};
    int r = ppoll(p, (nfds_t)n, &ts, mask);
    now = mono_ms();
    if (r > 0) {
        for (int k = 0; k < n; k++) {
            if (!p[k].revents) continue;
            Slot *s = &w->slot[map[k]];
            struct input_event evs[32];
            ssize_t len = read(s->fd, evs, sizeof evs);
            if (len < 0 && errno != EAGAIN && errno != EINTR) { /* unplugged */
                close(s->fd);
                s->fd = -1;
                evcore_remove(&w->core, s->dev, now);
                continue;
            }
            for (ssize_t i = 0; i < len / (ssize_t)sizeof evs[0]; i++) evcore_feed(&w->core, s->dev, &evs[i], now);
        }
    }
    if (now >= w->next_scan) { rescan(w); w->next_scan = now + 2000; }
    return evcore_due(&w->core, now);
}
