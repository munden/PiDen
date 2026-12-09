/* PiDen UI: "always back to the menu" watcher. Plain evdev reads (no grab), independent of the game.
 *
 * EvCore is the testable part: feed it input_event records, ask whether the leave combo has been held long enough.
 * Combos (bit mask): 1 = BTN_MODE (guide), 2 = BTN_START + BTN_SELECT, 4 = BTN_TL + BTN_TR + BTN_START.
 * KEY_ESC held on any device always counts. Combos are evaluated per device. */
#ifndef EVWATCH_H
#define EVWATCH_H

#include <linux/input.h>
#include <signal.h>
#include <stdint.h>

#define EVW_MAXDEV 32
#define EVC_GUIDE 1u
#define EVC_STARTBACK 2u
#define EVC_LRSTART 4u

typedef struct {
    unsigned char mode, start, sel, tl, tr;
} EvDevState;

typedef struct {
    int hold_ms;
    unsigned combos;
    EvDevState dev[EVW_MAXDEV];
    int esc[EVW_MAXDEV];
    int64_t since; /* 0 = no combo held */
    int fired;
} EvCore;

unsigned evcombo_parse(const char *list); /* "guide,start+back" -> mask; unknown words ignored */
void evcore_init(EvCore *c, int hold_ms, unsigned combos);
void evcore_feed(EvCore *c, int dev, const struct input_event *ev, int64_t now_ms);
void evcore_remove(EvCore *c, int dev, int64_t now_ms);
int evcore_active(const EvCore *c);
int evcore_due(EvCore *c, int64_t now_ms);           /* 1 once per hold */
int64_t evcore_deadline(const EvCore *c);            /* absolute ms when due, or -1 */

typedef struct Evw Evw;
Evw *evw_new(int hold_ms, unsigned combos);
void evw_free(Evw *w);
/* Waits up to timeout_ms (ppoll with `mask` installed during the wait). Returns 1 when the leave combo fired. */
int evw_wait(Evw *w, int timeout_ms, const sigset_t *mask);
int evw_device_count(const Evw *w);

#endif
