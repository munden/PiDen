/* Unit test for the EvCore of evwatch.c: synthetic input_event records, no devices needed. */
#include "evwatch.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void key(EvCore *c, int dev, int code, int val, int64_t t) {
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = EV_KEY; e.code = (unsigned short)code; e.value = val;
    evcore_feed(c, dev, &e, t);
}

int main(void) {
    EvCore c;

    /* guide held long enough */
    evcore_init(&c, 1500, EVC_GUIDE | EVC_STARTBACK);
    key(&c, 0, BTN_MODE, 1, 1000);
    CHECK(!evcore_due(&c, 2000));
    CHECK(evcore_deadline(&c) == 2500);
    CHECK(!evcore_due(&c, 2499));
    CHECK(evcore_due(&c, 2500));
    CHECK(!evcore_due(&c, 2600)); /* only once */
    key(&c, 0, BTN_MODE, 0, 2700);
    key(&c, 0, BTN_MODE, 1, 3000);
    CHECK(evcore_due(&c, 4500)); /* fires again after a release */

    /* released early */
    evcore_init(&c, 1500, EVC_GUIDE);
    key(&c, 0, BTN_MODE, 1, 100);
    key(&c, 0, BTN_MODE, 0, 900);
    CHECK(!evcore_due(&c, 5000));
    CHECK(evcore_deadline(&c) == -1);

    /* start+select on the same device */
    evcore_init(&c, 1000, EVC_STARTBACK);
    key(&c, 1, BTN_START, 1, 0 + 10);
    CHECK(!evcore_active(&c));
    key(&c, 1, BTN_SELECT, 1, 20);
    CHECK(evcore_active(&c));
    CHECK(!evcore_due(&c, 1019));
    CHECK(evcore_due(&c, 1020));

    /* start on one pad, select on another: no */
    evcore_init(&c, 1000, EVC_STARTBACK);
    key(&c, 0, BTN_START, 1, 10);
    key(&c, 1, BTN_SELECT, 1, 10);
    CHECK(!evcore_active(&c));
    CHECK(!evcore_due(&c, 99999));

    /* guide disabled by config */
    evcore_init(&c, 1000, EVC_STARTBACK);
    key(&c, 0, BTN_MODE, 1, 10);
    CHECK(!evcore_active(&c));

    /* escape always counts, even with no combos */
    evcore_init(&c, 800, 0);
    key(&c, 3, KEY_ESC, 1, 50);
    CHECK(evcore_active(&c));
    CHECK(evcore_due(&c, 850));

    /* l+r+start */
    evcore_init(&c, 500, EVC_LRSTART);
    key(&c, 0, BTN_TL, 1, 5);
    key(&c, 0, BTN_TR, 1, 5);
    CHECK(!evcore_active(&c));
    key(&c, 0, BTN_START, 1, 6);
    CHECK(evcore_active(&c));
    key(&c, 0, BTN_TL, 0, 100);
    CHECK(!evcore_active(&c));
    CHECK(!evcore_due(&c, 5000));

    /* auto-repeat (value 2), other event types and unrelated keys are ignored */
    evcore_init(&c, 500, EVC_GUIDE);
    key(&c, 0, BTN_MODE, 2, 1);
    CHECK(!evcore_active(&c));
    key(&c, 0, BTN_A, 1, 1);
    CHECK(!evcore_active(&c));
    struct input_event ab;
    memset(&ab, 0, sizeof ab);
    ab.type = EV_ABS; ab.code = BTN_MODE; ab.value = 1;
    evcore_feed(&c, 0, &ab, 1);
    CHECK(!evcore_active(&c));
    key(&c, EVW_MAXDEV + 4, BTN_MODE, 1, 1); /* out of range device */
    CHECK(!evcore_active(&c));

    /* unplug while held */
    evcore_init(&c, 500, EVC_GUIDE);
    key(&c, 2, BTN_MODE, 1, 10);
    CHECK(evcore_active(&c));
    evcore_remove(&c, 2, 200);
    CHECK(!evcore_active(&c));
    CHECK(!evcore_due(&c, 99999));

    /* parsing */
    CHECK(evcombo_parse("guide,start+back") == (EVC_GUIDE | EVC_STARTBACK));
    CHECK(evcombo_parse("l+r+start") == EVC_LRSTART);
    CHECK(evcombo_parse("") == 0);
    CHECK(evcombo_parse(NULL) == 0);

    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("evwatch core: all tests passed\n");
    return 0;
}
