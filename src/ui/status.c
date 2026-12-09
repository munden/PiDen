/* PiDen UI: background polling of Wi-Fi / Bluetooth state for the top bar (never blocks). */
#include "app.h"

#include <stdio.h>
#include <string.h>

NetState g_net;
static Job *job;
static int stage;
static int64_t next_poll;

static void start_stage(void) {
    if (stage == 1) job = job_startl(NULL, "wifi", "status", NULL);
    else if (stage == 2) job = job_startl(NULL, "bt", "status", NULL);
    else if (stage == 3) job = job_startl(NULL, "net", NULL);
    if (!job) stage = 0;
}

void status_poll_now(void) {
    if (job) return;
    stage = 1;
    start_stage();
}

void status_update(void) {
    if (job) {
        job_pump(job);
        if (job_done(job)) {
            int ok = job_status(job) == 0;
            Tsv t;
            tsv_parse(&t, job_out(job));
            if (stage == 1) {
                if (ok && t.n > 0) {
                    SCPY(g_net.wifi_state, rf(&t.r[0], 0));
                    SCPY(g_net.ssid, rf(&t.r[0], 1));
                    SCPY(g_net.ip, rf(&t.r[0], 2));
                    g_net.signal = atoi(rf(&t.r[0], 3));
                    if (strcmp(g_net.wifi_state, "connected") != 0) g_net.ip[0] = 0;
                } else {
                    SCPY(g_net.wifi_state, "unavailable");
                    g_net.ip[0] = g_net.ssid[0] = 0;
                }
            } else if (stage == 2) {
                if (ok && t.n > 0) g_net.bt_powered = atoi(rf(&t.r[0], 0)) != 0;
            } else if (stage == 3) {
                if (ok) {
                    const char *pick = "";
                    for (int i = 0; i < t.n; i++) {
                        const char *ifc = rf(&t.r[i], 0);
                        if (strncmp(ifc, "wl", 2) != 0 && !*pick) pick = rf(&t.r[i], 1);
                    }
                    if (!*pick && t.n > 0) pick = rf(&t.r[0], 1);
                    if (!g_net.ip[0]) SCPY(g_net.ip, pick);
                }
            }
            tsv_free(&t);
            job_free(job);
            job = NULL;
            stage = (stage == 1) ? 2 : (stage == 2 && !g_net.ip[0]) ? 3 : 0;
            if (stage) start_stage();
            if (!stage) { g_net.valid = 1; next_poll = g_now + 20000; }
            ui_dirty();
        } else wake_in(40);
        return;
    }
    if (next_poll == 0) next_poll = g_now + 20000;
    if (g_now >= next_poll) { next_poll = g_now + 20000; status_poll_now(); }
    else wake_in((int)(next_poll - g_now));
}
