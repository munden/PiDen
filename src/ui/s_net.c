/* PiDen UI: Wi-Fi and Bluetooth screens (including the "Add a controller" wizard). */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =============================================================== Wi-Fi */
typedef struct { char ssid[64]; int signal, secure, known, active; } NetEnt;
typedef struct {
    Job *scan;
    int nnet;
    NetEnt net[48];
    int radio_on;
    int scanned;
} WifiP;

static Screen *wifi_scr;
static char pending_ssid[64];

static void wifi_destroy(Screen *s) {
    WifiP *p = s->priv;
    if (p) { job_free(p->scan); free(p); }
    if (wifi_scr == s) wifi_scr = NULL;
}

static void wifi_fill(Screen *s) {
    WifiP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    LItem *it;
    if ((it = list_add(l, LK_TOGGLE, "Wi-Fi radio", NULL))) { it->id = -1; it->on = p->radio_on; }
    if ((it = list_add(l, LK_ACTION, "Scan again", NULL))) { it->id = -2; it->enabled = p->radio_on && !p->scan; SCPY(it->desc, "Wi-Fi is off or a scan is running"); if (it->enabled) it->desc[0] = 0; }
    if (p->radio_on) {
        list_add(l, LK_HEADER, p->scan && !p->nnet ? "NETWORKS (SCANNING)" : "NETWORKS", NULL);
        for (int i = 0; i < p->nnet; i++) {
            it = list_add(l, LK_NET, p->net[i].ssid, p->net[i].active ? "Connected" : p->net[i].known ? "Saved" : "");
            if (!it) break;
            it->id = i;
            it->num = p->net[i].signal;
            it->flags = (p->net[i].secure ? 1 : 0) | (p->net[i].active ? 2 : 0);
        }
        if (p->scanned && p->nnet == 0) list_add(l, LK_INFO, "No networks found. Move closer to the router and scan again.", NULL);
    }
    list_select(l, keep);
}

static void wifi_scan_start(Screen *s) {
    WifiP *p = s->priv;
    if (p->scan || !p->radio_on) return;
    p->scan = job_startl(NULL, "wifi", "scan", NULL);
    wifi_fill(s);
}

static int net_cmp(const void *a, const void *b) {
    const int *x = a, *y = b; /* [active, signal] pairs */
    if (x[0] != y[0]) return y[0] - x[0];
    return y[1] - x[1];
}

static void wifi_scan_done(Screen *s) {
    WifiP *p = s->priv;
    Tsv t;
    tsv_parse(&t, job_out(p->scan));
    int ok = job_status(p->scan) == 0;
    job_free(p->scan);
    p->scan = NULL;
    p->scanned = 1;
    p->nnet = 0;
    if (ok) {
        NetEnt tmp[48];
        int n = 0;
        for (int i = 0; i < t.n && n < 48; i++) {
            const Row *r = &t.r[i];
            if (!*rf(r, 0)) continue;
            int dup = 0;
            for (int k = 0; k < n; k++) if (!strcmp(tmp[k].ssid, rf(r, 0))) { dup = 1; if (atoi(rf(r, 1)) > tmp[k].signal) tmp[k].signal = atoi(rf(r, 1)); }
            if (dup) continue;
            SCPY(tmp[n].ssid, rf(r, 0));
            tmp[n].signal = atoi(rf(r, 1));
            const char *sec = rf(r, 2);
            tmp[n].secure = *sec && strcmp(sec, "open") != 0 && strcmp(sec, "--") != 0;
            tmp[n].known = atoi(rf(r, 3)) != 0;
            tmp[n].active = atoi(rf(r, 4)) != 0;
            n++;
        }
        /* order: active first, then by signal */
        int order[48][3];
        for (int i = 0; i < n; i++) { order[i][0] = tmp[i].active; order[i][1] = tmp[i].signal; order[i][2] = i; }
        qsort(order, (size_t)n, sizeof order[0], net_cmp);
        for (int i = 0; i < n; i++) p->net[i] = tmp[order[i][2]];
        p->nnet = n;
    } else {
        toast("Scan failed");
    }
    tsv_free(&t);
    wifi_fill(s);
}

static void wifi_update(Screen *s) {
    WifiP *p = s->priv;
    if (p->scan) {
        job_pump(p->scan);
        if (job_done(p->scan)) wifi_scan_done(s);
        else wake_in(40);
    }
}

static void wifi_status_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx; (void)err;
    if (ok < 0) return;
    Tsv t;
    tsv_parse(&t, out);
    char ip[48] = "", state[24] = "";
    if (ok && t.n > 0) { SCPY(state, rf(&t.r[0], 0)); SCPY(ip, rf(&t.r[0], 2)); SCPY(g_net.wifi_state, state); SCPY(g_net.ssid, rf(&t.r[0], 1)); SCPY(g_net.ip, ip); g_net.signal = atoi(rf(&t.r[0], 3)); g_net.valid = 1; }
    tsv_free(&t);
    char msg[160];
    snprintf(msg, sizeof msg, "Connected to %.100s.", pending_ssid);
    if (ip[0]) dlg_big("Connected", ip, msg);
    else dlg_message("Connected", "Connected, but no IP address has arrived yet. Wait a few seconds and look at the top of the screen.");
    if (wifi_scr) { WifiP *p = wifi_scr->priv; p->scan = NULL; wifi_scan_start(wifi_scr); }
    status_poll_now();
}

static void wifi_connect_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx; (void)out;
    if (ok < 0) { toast("Cancelled"); return; }
    if (ok) {
        const char *args[] = {"wifi", "status", NULL};
        dlg_busy("Getting the address", args, NULL, 0, wifi_status_cb, NULL);
        return;
    }
    char e[300];
    last_line(err, e, sizeof e);
    char msg[420];
    snprintf(msg, sizeof msg, "%s\n\nCheck the password and that the router is in range.", e[0] ? e : "The connection did not work.");
    dlg_message("Could not connect", msg);
}

static void wifi_connect(const char *ssid, const char *psk) {
    SCPY(pending_ssid, ssid);
    char ttl[120];
    snprintf(ttl, sizeof ttl, "Connecting to %.80s", ssid);
    if (psk && *psk) {
        const char *args[] = {"wifi", "connect", pending_ssid, "--psk-stdin", NULL};
        dlg_busy(ttl, args, psk, 1, wifi_connect_cb, NULL);
    } else {
        const char *args[] = {"wifi", "connect", pending_ssid, NULL};
        dlg_busy(ttl, args, NULL, 1, wifi_connect_cb, NULL);
    }
}

static void wifi_psk_cb(void *ctx, const char *text) {
    (void)ctx;
    if (!text) return;
    if (strlen(text) < 8) { toast("Wi-Fi passwords have at least 8 characters"); return; }
    wifi_connect(pending_ssid, text);
}

static void wifi_generic_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)out;
    Screen *s = ctx;
    if (ok < 0) return;
    if (!ok) { char e[300]; last_line(err, e, sizeof e); dlg_message("It did not work", e[0] ? e : "Unknown error"); }
    status_poll_now();
    if (wifi_scr == s) {
        WifiP *p = s->priv;
        char v[8];
        (void)v;
        wifi_scan_start(s);
        (void)p;
    }
}

static void forget_yes(void *ctx, int yes) {
    if (!yes) return;
    const char *args[] = {"wifi", "forget", pending_ssid, NULL};
    dlg_busy("Forgetting the network", args, NULL, 0, wifi_generic_cb, ctx);
}

static void active_choice(void *ctx, int idx) {
    if (idx == 0) forget_yes(ctx, 1);
}

static void wifi_select(Screen *s, int idx) {
    WifiP *p = s->priv;
    LItem *it = &s->list.it[idx];
    if (it->id == -1) {
        const char *args[] = {"wifi", "radio", p->radio_on ? "off" : "on", NULL};
        p->radio_on = !p->radio_on;
        p->nnet = 0;
        p->scanned = 0;
        job_free(p->scan);
        p->scan = NULL;
        wifi_fill(s);
        dlg_busy(p->radio_on ? "Switching Wi-Fi on" : "Switching Wi-Fi off", args, NULL, 0, wifi_generic_cb, s);
        return;
    }
    if (it->id == -2) { wifi_scan_start(s); return; }
    if (it->id < 0 || it->id >= p->nnet) return;
    SCPY(pending_ssid, p->net[it->id].ssid);
    if (p->net[it->id].active) {
        const char *o[2] = {"Forget this network", "Cancel"};
        dlg_choice(pending_ssid, "You are connected to this network.", o, 2, 1, active_choice, s);
    } else if (p->net[it->id].known || !p->net[it->id].secure) {
        wifi_connect(pending_ssid, NULL);
    } else {
        char ttl[120];
        snprintf(ttl, sizeof ttl, "Password for %.80s", pending_ssid);
        dlg_keyboard(ttl, "", 63, KB_PASSWORD, wifi_psk_cb, s);
    }
}

static int wifi_press(Screen *s, int btn, int sym) {
    (void)sym;
    WifiP *p = s->priv;
    if (btn == B_Y && s->list.n) {
        LItem *it = &s->list.it[s->list.sel];
        if (it->kind == LK_NET && it->id >= 0 && it->id < p->nnet && (p->net[it->id].known || p->net[it->id].active)) {
            SCPY(pending_ssid, p->net[it->id].ssid);
            dlg_confirm("Forget this network?", pending_ssid, "Forget", 1, forget_yes, s);
        } else toast("Only saved networks can be forgotten");
        return 1;
    }
    if (btn == B_X) { wifi_scan_start(s); return 1; }
    return 0;
}

static void wifi_draw(Screen *s) {
    WifiP *p = s->priv;
    int x = s->lx, w = s->lw, y = TOPBAR_H + 84, h = 132;
    gfx_rrect(x, y, w, h, 20, C_PANEL);
    int connected = !strcmp(g_net.wifi_state, "connected");
    if (!p->radio_on || !strcmp(g_net.wifi_state, "off")) {
        gfx_text(F_LARGE, "Wi-Fi is off", x + 32, y + 40, C_DIM, AL_LEFT, w - 64);
    } else if (connected) {
        char b[160];
        snprintf(b, sizeof b, "Connected to %s", g_net.ssid);
        gfx_text(F_BODY, b, x + 32, y + 16, C_DIM, AL_LEFT, w - 64);
        gfx_text(F_HUGE, g_net.ip[0] ? g_net.ip : "waiting for an address", x + 32, y + 48, C_ACCENT, AL_LEFT, w - 64);
    } else {
        gfx_text(F_LARGE, g_net.valid ? "Not connected" : "Checking...", x + 32, y + 40, C_TEXT, AL_LEFT, w - 64);
    }
    if (p->scan) {
        gfx_spinner(x + w - 50, y + 44, 18, C_ACCENT);
        gfx_text(F_SMALL, "Scanning", x + w - 50, y + 84, C_DIM, AL_CENTER, 0);
    }
}

Screen *wifi_screen_new(void) {
    Screen *s = screen_new("Wi-Fi", "A Connect,Y Forget,X Rescan,B Back", 1);
    WifiP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = wifi_destroy;
    s->on_select = wifi_select;
    s->on_press = wifi_press;
    s->on_update = wifi_update;
    s->on_draw = wifi_draw;
    s->ly = TOPBAR_H + 84 + 132 + 16;
    s->lh = UI_H - HINT_H - 14 - s->ly;
    wifi_scr = s;
    p->radio_on = strcmp(g_net.wifi_state, "off") != 0;
    status_poll_now();
    wifi_scan_start(s);
    wifi_fill(s);
    return s;
}

/* ============================================================ Bluetooth */
static Screen *bt_scr;

static void bt_done(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx; (void)out;
    if (ok < 0) return;
    if (!ok) { char e[300]; last_line(err, e, sizeof e); dlg_message("It did not work", e[0] ? e : "Unknown error"); }
    status_poll_now();
}

static void bt_fill(Screen *s) {
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    LItem *it;
    if ((it = list_add(l, LK_ACTION, "Add a controller", NULL))) { it->id = 0; SCPY(it->desc, "Step by step: pick the kind of controller, then pair it"); }
    if ((it = list_add(l, LK_ACTION, "Known devices", NULL))) { it->id = 1; SCPY(it->desc, "Connect or remove devices that are already paired"); }
    if ((it = list_add(l, LK_TOGGLE, "Bluetooth power", NULL))) { it->id = 2; it->on = g_net.bt_powered; }
    list_select(l, keep);
}

static void bt_select(Screen *s, int idx) {
    switch (s->list.it[idx].id) {
    case 0: screen_push(bt_types_screen_new()); break;
    case 1: screen_push(bt_known_screen_new()); break;
    case 2: {
        const char *args[] = {"bt", "power", g_net.bt_powered ? "off" : "on", NULL};
        g_net.bt_powered = !g_net.bt_powered;
        bt_fill(s);
        dlg_busy(g_net.bt_powered ? "Switching Bluetooth on" : "Switching Bluetooth off", args, NULL, 0, bt_done, s);
        break;
    }
    }
}

static void bt_destroy(Screen *s) { if (bt_scr == s) bt_scr = NULL; }

Screen *bt_screen_new(void) {
    Screen *s = screen_new("Bluetooth", "A Select,B Back", 1);
    if (!s) return NULL;
    s->on_select = bt_select;
    s->on_destroy = bt_destroy;
    s->list.rowh = 66;
    bt_scr = s;
    status_poll_now();
    bt_fill(s);
    return s;
}

/* -------------------------------------------------------- known devices */
typedef struct {
    Job *job;
    int n;
    struct { char mac[24], name[96]; int connected; } dev[32];
    char pending_mac[24];
} KnownP;

static void known_destroy(Screen *s) {
    KnownP *p = s->priv;
    if (p) { job_free(p->job); free(p); }
}

static void known_load(Screen *s) {
    KnownP *p = s->priv;
    job_free(p->job);
    p->job = job_startl(NULL, "bt", "devices", NULL);
    list_clear(&s->list);
    p->n = 0;
}

static void known_update(Screen *s) {
    KnownP *p = s->priv;
    if (!p->job) return;
    job_pump(p->job);
    if (!job_done(p->job)) { wake_in(40); return; }
    Tsv t;
    tsv_parse(&t, job_out(p->job));
    int ok = job_status(p->job) == 0;
    char e[300];
    last_line(job_err(p->job), e, sizeof e);
    job_free(p->job);
    p->job = NULL;
    List *l = &s->list;
    list_clear(l);
    p->n = 0;
    if (!ok) list_add(l, LK_INFO, e[0] ? e : "Cannot read the Bluetooth devices.", NULL);
    for (int i = 0; ok && i < t.n && p->n < 32; i++) {
        const Row *r = &t.r[i];
        if (atoi(rf(r, 2)) == 0 && atoi(rf(r, 3)) == 0) continue;
        LItem *it = list_add(l, LK_VALUE, *rf(r, 1) ? rf(r, 1) : rf(r, 0), atoi(rf(r, 3)) ? "Connected" : "Not connected");
        if (!it) break;
        const char *kind = rf(r, 4);
        snprintf(it->desc, sizeof it->desc, "%s  %s", !strcmp(kind, "gamepad") ? "Game controller" : !strcmp(kind, "audio") ? "Audio device" : "Device", rf(r, 0));
        SCPY(p->dev[p->n].mac, rf(r, 0));
        SCPY(p->dev[p->n].name, *rf(r, 1) ? rf(r, 1) : rf(r, 0));
        p->dev[p->n].connected = atoi(rf(r, 3)) != 0;
        it->id = p->n++;
        if (it->value[0] == 'C') it->on = 1;
    }
    if (ok && p->n == 0) list_add(l, LK_INFO, "No paired devices yet. Use Add a controller.", NULL);
    tsv_free(&t);
    ui_dirty();
}

static void known_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)out;
    Screen *s = ctx;
    if (ok < 0) return;
    if (!ok) { char e[300]; last_line(err, e, sizeof e); dlg_message("It did not work", e[0] ? e : "Unknown error"); }
    status_poll_now();
    if (screen_top() == s) known_load(s);
}

static void known_choice(void *ctx, int idx) {
    Screen *s = ctx;
    KnownP *p = s->priv;
    if (idx < 0) return;
    int connected = 0;
    for (int i = 0; i < p->n; i++) if (!strcmp(p->dev[i].mac, p->pending_mac)) connected = p->dev[i].connected;
    int act = connected ? (idx == 0 ? 1 : -1) : (idx == 0 ? 0 : idx == 1 ? 1 : -1); /* 0 connect, 1 remove */
    if (act < 0) return;
    const char *args[] = {"bt", act == 0 ? "connect" : "remove", p->pending_mac, NULL};
    dlg_busy(act == 0 ? "Connecting" : "Removing", args, NULL, 1, known_cb, s);
}

static void known_select(Screen *s, int idx) {
    KnownP *p = s->priv;
    LItem *it = &s->list.it[idx];
    if (it->kind != LK_VALUE || it->id < 0 || it->id >= p->n) return;
    SCPY(p->pending_mac, p->dev[it->id].mac);
    if (p->dev[it->id].connected) {
        const char *o[2] = {"Remove (unpair)", "Cancel"};
        dlg_choice(p->dev[it->id].name, "This device is connected.", o, 2, 1, known_choice, s);
    } else {
        const char *o[3] = {"Connect", "Remove (unpair)", "Cancel"};
        dlg_choice(p->dev[it->id].name, "This device is paired but not connected.", o, 3, 0, known_choice, s);
    }
}

static void known_draw(Screen *s) {
    KnownP *p = s->priv;
    if (p->job) {
        gfx_spinner(UI_W / 2, s->ly + 80, 26, C_ACCENT);
        gfx_text(F_BODY, "Reading devices...", UI_W / 2, s->ly + 130, C_DIM, AL_CENTER, 0);
    }
}

Screen *bt_known_screen_new(void) {
    Screen *s = screen_new("Known devices", "A Select,B Back", 1);
    KnownP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = known_destroy;
    s->on_select = known_select;
    s->on_update = known_update;
    s->on_draw = known_draw;
    s->list.rowh = 66;
    known_load(s);
    return s;
}

/* ----------------------------------------------------- pairing guide.ini */
typedef struct {
    char name[96], image[96], hint[240], match[160];
    char steps[10][220];
    int nsteps;
} Guide;

#define MAXGUIDE 24
static Guide guides[MAXGUIDE];
static int nguides;

static void guide_generic(Guide *g, const char *name) {
    memset(g, 0, sizeof *g);
    SCPY(g->name, name);
    SCPY(g->steps[0], "Put the controller into pairing mode. Hold its pairing or sync button until a light blinks quickly (see its manual).");
    SCPY(g->steps[1], "Keep it close to the Pi, then press A to start looking for it.");
    g->nsteps = 2;
    SCPY(g->hint, "Controllers that only work with a cable can simply be plugged in.");
}

static void guides_load(void) {
    nguides = 0;
    char path[700];
    snprintf(path, sizeof path, "%s/assets/bt/guide.ini", g_home);
    FILE *f = fopen(path, "r");
    if (f) {
        char line[512];
        Guide *cur = NULL;
        while (fgets(line, sizeof line, f)) {
            char *t = str_trim(line);
            if (!*t || *t == ';' || *t == '#') continue;
            if (*t == '[') {
                if (nguides >= MAXGUIDE) break;
                cur = &guides[nguides++];
                memset(cur, 0, sizeof *cur);
                continue;
            }
            char *eq = strchr(t, '=');
            if (!eq || !cur) continue;
            *eq = 0;
            char *k = str_trim(t), *v = str_trim(eq + 1);
            if (!strcmp(k, "name")) SCPY(cur->name, v);
            else if (!strcmp(k, "image")) SCPY(cur->image, v);
            else if (!strcmp(k, "hint")) SCPY(cur->hint, v);
            else if (!strcmp(k, "match")) SCPY(cur->match, v);
            else if (!strncmp(k, "step", 4) && atoi(k + 4) >= 1 && atoi(k + 4) <= 10) {
                int n = atoi(k + 4);
                SCPY(cur->steps[n - 1], v);
                if (n > cur->nsteps) cur->nsteps = n;
            }
        }
        fclose(f);
    }
    for (int i = 0; i < nguides; i++) if (!guides[i].name[0]) SCPY(guides[i].name, "Controller");
    if (nguides < MAXGUIDE) {
        const char *nm = nguides ? "Other controller" : "Controller";
        guide_generic(&guides[nguides], nm);
        nguides++;
    }
}

static void types_select(Screen *s, int idx) {
    (void)s;
    screen_push(bt_guide_screen_new(s->list.it[idx].id));
}

Screen *bt_types_screen_new(void) {
    Screen *s = screen_new("Which controller?", "A Select,B Back", 1);
    if (!s) return NULL;
    guides_load();
    for (int i = 0; i < nguides; i++) {
        LItem *it = list_add(&s->list, LK_ACTION, guides[i].name, NULL);
        if (it) it->id = i;
    }
    s->on_select = types_select;
    return s;
}

/* ---------------------------------------------------------- guide page */
typedef struct { int g; SDL_Texture *img; int iw, ih; } GuideP;

static void guide_destroy(Screen *s) {
    GuideP *p = s->priv;
    if (p) { if (p->img) SDL_DestroyTexture(p->img); free(p); }
}

static void guide_draw(Screen *s) {
    GuideP *p = s->priv;
    Guide *g = &guides[p->g];
    int x0 = 64, y0 = TOPBAR_H + 84;
    int tx = 64, tw = UI_W - 128;
    if (p->img) {
        int w = 560, h = w * p->ih / (p->iw ? p->iw : 1);
        gfx_rrect(x0 - 4, y0 - 4, w + 8, h + 8, 18, C_PANEL2);
        gfx_tex(p->img, x0, y0, w, h, 255);
        tx = x0 + w + 48;
        tw = UI_W - 64 - tx;
    }
    int y = y0;
    for (int i = 0; i < g->nsteps; i++) {
        if (!g->steps[i][0]) continue;
        int th = gfx_wrap_h(F_MED, g->steps[i], tw - 60);
        int rh = th > 40 ? th : 40;
        gfx_circle(tx + 20, y + 20, 20, C_ACCENT);
        char num[16];
        snprintf(num, sizeof num, "%d", i + 1);
        gfx_text(F_BODYB, num, tx + 20, y + 20 - gfx_text_h(F_BODYB) / 2, C_BG0, AL_CENTER, 0);
        gfx_wrap(F_MED, g->steps[i], tx + 60, y + (rh - th) / 2, tw - 60, C_TEXT);
        y += rh + 22;
    }
    if (g->hint[0]) {
        int hh = gfx_wrap_h(F_SMALL, g->hint, tw - 48) + 28;
        int hy = y + 6;
        if (p->img) { int ih = 560 * p->ih / (p->iw ? p->iw : 1); if (hy < y0 + ih + 24 && tx == 64) hy = y0 + ih + 24; }
        gfx_rrect(tx, hy, tw, hh, 14, C_PANEL);
        gfx_wrap(F_SMALL, g->hint, tx + 24, hy + 14, tw - 48, C_DIM);
    }
}

static int guide_press(Screen *s, int btn, int sym) {
    (void)sym;
    GuideP *p = s->priv;
    if (btn == B_A) { screen_push(bt_scan_screen_new(p->g)); return 1; }
    return 0;
}

Screen *bt_guide_screen_new(int g) {
    if (g < 0 || g >= nguides) return NULL;
    Screen *s = screen_new(guides[g].name, "A Start scanning,B Back", 0);
    GuideP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    p->g = g;
    if (guides[g].image[0]) {
        char path[700];
        snprintf(path, sizeof path, "%s/assets/bt/%.90s", g_home, guides[g].image);
        p->img = gfx_load_tex(path, &p->iw, &p->ih);
    }
    s->priv = p;
    s->on_destroy = guide_destroy;
    s->on_draw = guide_draw;
    s->on_press = guide_press;
    return s;
}

/* ----------------------------------------------------------- scan page */
typedef struct {
    Job *job;
    int g, attempts, stage; /* stage 0 scanning, 1 results */
    int ndev;
    struct { char mac[24], name[96]; int kind; int match; } dev[24];
    char note[200];
    char pending_name[96];
} ScanP;

static void scan_destroy(Screen *s) {
    ScanP *p = s->priv;
    if (p) { job_free(p->job); free(p); }
}

static void scan_start(Screen *s) {
    ScanP *p = s->priv;
    job_free(p->job);
    p->stage = 0;
    p->attempts++;
    list_clear(&s->list);
    p->job = job_startl(NULL, "bt", "scan", "12", NULL);
    if (!p->job) { p->stage = 1; SCPY(p->note, "Cannot start the scan."); }
}

static int name_matches(const char *match, const char *name) {
    char m[160];
    SCPY(m, match);
    char *save = NULL;
    for (char *t = strtok_r(m, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        t = str_trim(t);
        if (*t && strcasestr(name, t)) return 1;
    }
    return 0;
}

static void scan_results(Screen *s) {
    ScanP *p = s->priv;
    List *l = &s->list;
    list_clear(l);
    for (int i = 0; i < p->ndev; i++) {
        LItem *it = list_add(l, LK_ACTION, p->dev[i].name, p->dev[i].kind == 0 ? "Game controller" : p->dev[i].kind == 1 ? "Audio" : "Other");
        if (it) { it->id = i; if (p->dev[i].match) SCPY(it->desc, "Looks like the controller you chose"); }
    }
    if (p->ndev == 0) list_add(l, LK_INFO, p->note[0] ? p->note : "Nothing found. Put the controller in pairing mode again and scan again.", NULL);
    LItem *it = list_add(l, LK_ACTION, "Scan again", NULL);
    if (it) it->id = -1;
    list_select(l, 0);
}

static void scan_update(Screen *s) {
    ScanP *p = s->priv;
    if (!p->job) return;
    job_pump(p->job);
    if (!job_done(p->job)) { wake_in(40); return; }
    int ok = job_status(p->job) == 0;
    Tsv t;
    tsv_parse(&t, job_out(p->job));
    char e[200];
    last_line(job_err(p->job), e, sizeof e);
    job_free(p->job);
    p->job = NULL;
    p->ndev = 0;
    p->note[0] = 0;
    if (!ok) {
        SCPY(p->note, e[0] ? e : "The scan failed.");
        p->stage = 1;
        scan_results(s);
        tsv_free(&t);
        return;
    }
    Guide *g = &guides[p->g];
    int gamepads = 0;
    for (int pass = 0; pass < 3; pass++) /* matching gamepads, other gamepads, the rest */
        for (int i = 0; i < t.n && p->ndev < 24; i++) {
            const Row *r = &t.r[i];
            const char *kind = rf(r, 4);
            int gp = !strcmp(kind, "gamepad");
            int name_match = g->match[0] && name_matches(g->match, rf(r, 1));
            int want = pass == 0 ? (gp && name_match) || (!gp && name_match) : pass == 1 ? (gp && !name_match) : (!gp && !name_match);
            if (!want) continue;
            SCPY(p->dev[p->ndev].mac, rf(r, 0));
            SCPY(p->dev[p->ndev].name, *rf(r, 1) ? rf(r, 1) : rf(r, 0));
            p->dev[p->ndev].kind = gp ? 0 : !strcmp(kind, "audio") ? 1 : 2;
            p->dev[p->ndev].match = name_match;
            if (gp) gamepads++;
            p->ndev++;
        }
    tsv_free(&t);
    if (gamepads > 0 || (p->ndev > 0 && p->attempts >= 3) || p->attempts >= 10) {
        p->stage = 1;
        if (p->ndev == 0) SCPY(p->note, "Nothing found after several scans. Check that the controller is in pairing mode, then scan again.");
        scan_results(s);
        ui_dirty();
    } else {
        scan_start(s); /* nothing yet: keep looking */
    }
}

static void bt_pop_to_menu(void) {
    while (screen_depth() > 1 && screen_top() != bt_scr) screen_pop();
}

static void pair_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)out;
    Screen *s = ctx;
    ScanP *p = s->priv;
    if (ok < 0) { toast("Cancelled"); return; }
    if (ok) {
        char name[96];
        SCPY(name, p->pending_name);
        status_poll_now();
        bt_pop_to_menu();
        char msg[200];
        snprintf(msg, sizeof msg, "%.100s is paired and connected. Press a button on it to try it under Settings > Controllers.", name[0] ? name : "The controller");
        dlg_big("Controller connected", "Success", msg);
        pads_rescan();
        return;
    }
    char e[300];
    last_line(err, e, sizeof e);
    char msg[500];
    snprintf(msg, sizeof msg, "%s\n\nPut the controller into pairing mode again (see the steps) and try once more.", e[0] ? e : "The controller did not accept the connection.");
    dlg_message("Pairing failed", msg);
}

static void scan_select(Screen *s, int idx) {
    ScanP *p = s->priv;
    LItem *it = &s->list.it[idx];
    if (it->id == -1) { p->attempts = 0; scan_start(s); return; }
    if (it->id < 0 || it->id >= p->ndev) return;
    SCPY(p->pending_name, p->dev[it->id].name);
    char ttl[160];
    snprintf(ttl, sizeof ttl, "Pairing %.100s", p->dev[it->id].name);
    static char mac[24];
    SCPY(mac, p->dev[it->id].mac);
    const char *args[] = {"bt", "pair", mac, NULL};
    dlg_busy(ttl, args, NULL, 1, pair_cb, s);
}

static void scan_draw(Screen *s) {
    ScanP *p = s->priv;
    if (p->stage == 0) {
        int cx = UI_W / 2, y = s->ly + 40;
        gfx_spinner(cx, y + 40, 40, C_ACCENT);
        gfx_text(F_LARGE, "Looking for your controller", cx, y + 120, C_TEXT, AL_CENTER, 1000);
        char b[120];
        snprintf(b, sizeof b, "Scan %d. Keep the controller in pairing mode and close to the Pi.", p->attempts);
        gfx_text(F_BODY, b, cx, y + 180, C_DIM, AL_CENTER, 1000);
        wake_in(500);
    }
}

Screen *bt_scan_screen_new(int g) {
    Screen *s = screen_new("Add a controller", "A Pair,B Back", 1);
    ScanP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    p->g = g;
    s->priv = p;
    s->on_destroy = scan_destroy;
    s->on_update = scan_update;
    s->on_select = scan_select;
    s->on_draw = scan_draw;
    s->list.rowh = 70;
    scan_start(s);
    return s;
}
