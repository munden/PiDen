/* PiDen UI: Settings screen and its simple pages (remote control, player name, update, performance, system). */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void free_priv(Screen *s) { free(s->priv); }

static void cfg_get(const char *key, char *out, size_t n) {
    char err[100];
    out[0] = 0;
    if (ctl_text(out, n, err, sizeof err, "config", "get", key, NULL) != 0) out[0] = 0;
}

/* --------------------------------------------------------------- settings */
typedef struct { char name[32]; int web_on; } SetP;

static void settings_fill(Screen *s) {
    SetP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    char v[96];
    LItem *it;
    if (!strcmp(g_net.wifi_state, "connected")) SCPY(v, g_net.ssid); else SCPY(v, g_net.valid ? "Not connected" : "");
    if ((it = list_add(l, LK_ACTION, "Wi-Fi", v))) it->id = 0;
    if ((it = list_add(l, LK_ACTION, "Bluetooth", g_net.valid ? (g_net.bt_powered ? "On" : "Off") : ""))) it->id = 1;
    snprintf(v, sizeof v, "%d connected", pads_count());
    if ((it = list_add(l, LK_ACTION, "Controllers", v))) it->id = 2;
    if ((it = list_add(l, LK_ACTION, "Remote control", p->web_on ? "On" : "Off"))) it->id = 3;
    if ((it = list_add(l, LK_ACTION, "Player name", p->name))) it->id = 4;
    if ((it = list_add(l, LK_ACTION, "Update", NULL))) it->id = 5;
    if ((it = list_add(l, LK_ACTION, "Performance", NULL))) it->id = 6;
    if ((it = list_add(l, LK_ACTION, "System", NULL))) it->id = 7;
    list_select(l, keep);
}

static void name_cb(void *ctx, const char *text) {
    Screen *s = ctx;
    if (!text) return;
    if (!*text) { toast("The name cannot be empty"); return; }
    char err[200];
    if (ctl(NULL, err, sizeof err, "config", "set", "player_name", text, NULL) != 0) { toast("Could not save: %s", err); return; }
    if (screen_top() == s) { SetP *p = s->priv; SCPY(p->name, text); settings_fill(s); }
    toast("Player name saved");
}

static void settings_select(Screen *s, int idx) {
    SetP *p = s->priv;
    switch (s->list.it[idx].id) {
    case 0: screen_push(wifi_screen_new()); break;
    case 1: screen_push(bt_screen_new()); break;
    case 2: screen_push(controllers_screen_new()); break;
    case 3: screen_push(remote_screen_new()); break;
    case 4: dlg_keyboard("Player name", p->name, 15, 0, name_cb, s); break;
    case 5: screen_push(update_screen_new()); break;
    case 6: screen_push(perf_screen_new()); break;
    case 7: screen_push(system_screen_new()); break;
    }
}

static void settings_resume(Screen *s) {
    SetP *p = s->priv;
    char v[16];
    cfg_get("web_enabled", v, sizeof v);
    p->web_on = v[0] ? atoi(v) != 0 : 1;
    settings_fill(s);
}

Screen *settings_new(void) {
    Screen *s = screen_new("Settings", "A Select,B Back", 1);
    SetP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = free_priv;
    s->on_select = settings_select;
    s->on_resume = settings_resume;
    cfg_get("player_name", p->name, sizeof p->name);
    settings_resume(s);
    status_poll_now();
    return s;
}

/* ---------------------------------------------------------- remote control */
typedef struct { char url[200]; int enabled; char pin[24]; } RemP;

static void remote_fill(Screen *s) {
    RemP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    LItem *it;
    if ((it = list_add(l, LK_TOGGLE, "Remote control", NULL))) { it->id = 0; it->on = p->enabled; }
    if ((it = list_add(l, LK_ACTION, "PIN", p->pin[0] ? "Set" : "Not set"))) it->id = 1;
    if ((it = list_add(l, LK_ACTION, "Remove PIN", NULL))) {
        it->id = 2;
        it->enabled = p->pin[0] != 0;
        if (!it->enabled) SCPY(it->desc, "There is no PIN to remove");
    }
    list_select(l, keep);
}

static void pin_cb(void *ctx, const char *text) {
    Screen *s = ctx;
    if (!text) return;
    if (strlen(text) < 4) { toast("Use at least 4 digits"); return; }
    char err[200];
    RemP *p = s->priv;
    if (ctl(NULL, err, sizeof err, "config", "set", "web_pin", text, NULL) != 0) { toast("Could not save: %s", err); return; }
    SCPY(p->pin, text);
    remote_fill(s);
    toast("PIN saved");
}

static void remote_select(Screen *s, int idx) {
    RemP *p = s->priv;
    char err[200];
    switch (s->list.it[idx].id) {
    case 0:
        if (ctl(NULL, err, sizeof err, "config", "set", "web_enabled", p->enabled ? "0" : "1", NULL) != 0) { toast("Could not change it: %s", err); return; }
        p->enabled = !p->enabled;
        remote_fill(s);
        break;
    case 1: dlg_keyboard("Remote control PIN (digits)", p->pin, 8, KB_NUMERIC, pin_cb, s); break;
    case 2:
        if (ctl(NULL, err, sizeof err, "config", "set", "web_pin", "", NULL) != 0) { toast("Could not change it: %s", err); return; }
        p->pin[0] = 0;
        remote_fill(s);
        toast("PIN removed");
        break;
    }
}

static void remote_draw(Screen *s) {
    RemP *p = s->priv;
    int x = s->lx, w = s->lw, y = TOPBAR_H + 84, h = 190;
    gfx_rrect(x, y, w, h, 20, C_PANEL);
    if (p->url[0]) {
        gfx_text(F_BODY, p->enabled ? "Open this address on a phone or PC on the same network" : "Remote control is switched off", x + w / 2, y + 22, C_DIM, AL_CENTER, w - 40);
        int f = gfx_text_w(F_GIANT, p->url) <= w - 60 ? F_GIANT : gfx_text_w(F_HUGE, p->url) <= w - 60 ? F_HUGE : F_MEDB;
        gfx_text(f, p->url, x + w / 2, y + 62 + (F_GIANT - f) * 5, p->enabled ? C_ACCENT : C_FAINT, AL_CENTER, w - 40);
        if (p->pin[0]) gfx_text(F_SMALL, "PIN protected", x + w / 2, y + h - 36, C_DIM, AL_CENTER, 0);
    } else {
        gfx_text(F_LARGE, "No network address yet", x + w / 2, y + 60, C_WARN, AL_CENTER, w - 40);
        gfx_text(F_BODY, "Connect to Wi-Fi first (Settings > Wi-Fi).", x + w / 2, y + 130, C_DIM, AL_CENTER, w - 40);
    }
}

static void remote_read(RemP *p) {
    char v[200], err[100], e[16];
    p->url[0] = 0;
    if (ctl_text(v, sizeof v, err, sizeof err, "web", "url", NULL) == 0) SCPY(p->url, v);
    cfg_get("web_enabled", e, sizeof e);
    p->enabled = e[0] ? atoi(e) != 0 : 1;
    cfg_get("web_pin", p->pin, sizeof p->pin);
}

static void remote_reload(Screen *s) { remote_read(s->priv); remote_fill(s); }

Screen *remote_screen_new(void) {
    Screen *s = screen_new("Remote control", "A Select,B Back", 1);
    RemP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = free_priv;
    s->on_select = remote_select;
    s->on_draw = remote_draw;
    s->on_reload = remote_reload;
    remote_read(p);
    s->ly = TOPBAR_H + 84 + 190 + 16;
    s->lh = UI_H - HINT_H - 14 - s->ly;
    remote_fill(s);
    return s;
}

/* ------------------------------------------------------------------ update */
typedef struct { char cur[64], latest[64]; int state; } UpP; /* 0 unknown 1 up to date 2 available */

static void update_fill(Screen *s) {
    UpP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    LItem *it;
    if ((it = list_add(l, LK_ACTION, "Check for updates", NULL))) it->id = 0;
    if ((it = list_add(l, LK_ACTION, "Update now", NULL))) {
        it->id = 1;
        it->enabled = p->state != 1;
        SCPY(it->desc, "Already up to date");
        if (it->enabled) it->desc[0] = 0;
    }
    list_select(l, keep);
}

static void check_cb(void *ctx, int ok, const char *out, const char *err) {
    Screen *s = ctx;
    if (ok < 0) return;
    if (screen_top() != s) return;
    UpP *p = s->priv;
    Tsv t;
    tsv_parse(&t, out);
    if (ok && t.n > 0) {
        SCPY(p->cur, rf(&t.r[0], 0));
        SCPY(p->latest, rf(&t.r[0], 1));
        p->state = atoi(rf(&t.r[0], 2)) ? 2 : 1;
        update_fill(s);
        toast(p->state == 2 ? "An update is available" : "PiDen is up to date");
    } else {
        char e[300];
        last_line(err, e, sizeof e);
        dlg_message("Could not check for updates", e[0] ? e : "No answer from the update service.");
    }
    tsv_free(&t);
}

static void apply_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx;
    if (ok < 0) return;
    char last[300];
    last_line(out, last, sizeof last);
    if (ok && !strcmp(last, "ok")) {
        dlg_big("Update finished", "Success", "PiDen restarts in a moment.");
        return;
    }
    char tail[900];
    str_tail_lines(*out ? out : err, 8, tail, sizeof tail);
    if (*err && *out) { SCAT(tail, "\n"); char e[200]; last_line(err, e, sizeof e); SCAT(tail, e); }
    dlg_message("The update failed", tail[0] ? tail : "No details were given.");
}

static void update_yes(void *ctx, int yes) {
    (void)ctx;
    if (!yes) return;
    const char *args[] = {"update", "apply", NULL};
    dlg_busy("Updating PiDen", args, NULL, 0, apply_cb, NULL);
}

static void update_select(Screen *s, int idx) {
    if (s->list.it[idx].id == 0) {
        const char *args[] = {"update", "check", NULL};
        dlg_busy("Checking for updates", args, NULL, 1, check_cb, s);
    } else {
        dlg_confirm("Update PiDen?", "PiDen downloads the newest version, rebuilds and restarts. This can take several minutes. Do not unplug the power.", "Update now", 0, update_yes, s);
    }
}

static void update_draw(Screen *s) {
    UpP *p = s->priv;
    int x = s->lx, w = s->lw, y = TOPBAR_H + 84, h = 150;
    gfx_rrect(x, y, w, h, 20, C_PANEL);
    gfx_text(F_BODY, "Installed version", x + 32, y + 26, C_DIM, AL_LEFT, 300);
    gfx_text(F_MEDB, p->cur[0] ? p->cur : "unknown", x + 32, y + 56, C_TEXT, AL_LEFT, 380);
    if (p->state) {
        gfx_text(F_BODY, "Newest version", x + 460, y + 26, C_DIM, AL_LEFT, 300);
        gfx_text(F_MEDB, p->latest[0] ? p->latest : "unknown", x + 460, y + 56, C_TEXT, AL_LEFT, 380);
        gfx_text(F_BODYB, p->state == 2 ? "An update is available" : "PiDen is up to date", x + 32, y + 108, p->state == 2 ? C_ACCENT : C_DIM, AL_LEFT, w - 64);
    } else gfx_text(F_BODY, "Choose Check for updates to look for a newer version.", x + 32, y + 108, C_DIM, AL_LEFT, w - 64);
}

Screen *update_screen_new(void) {
    Screen *s = screen_new("Update", "A Select,B Back", 1);
    UpP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = free_priv;
    s->on_select = update_select;
    s->on_draw = update_draw;
    char err[100];
    ctl_text(p->cur, sizeof p->cur, err, sizeof err, "sys", "version", NULL);
    s->ly = TOPBAR_H + 84 + 150 + 20;
    s->lh = UI_H - HINT_H - 14 - s->ly;
    update_fill(s);
    return s;
}

/* -------------------------------------------------------------- performance */
typedef struct { char ids[10][48]; char detail[10][300]; int n, pending; } PerfP;

static void restart_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx; (void)out;
    if (ok < 0) return;
    if (!ok) { char e[300]; last_line(err, e, sizeof e); dlg_message("Could not restart", e); }
}

static void reboot_choice(void *ctx, int idx) {
    (void)ctx;
    if (idx == 0) {
        const char *args[] = {"sys", "reboot", NULL};
        dlg_busy("Restarting", args, NULL, 0, restart_cb, NULL);
    }
}

static void perf_fill(Screen *s);

static void oc_cb(void *ctx, int ok, const char *out, const char *err) {
    Screen *s = ctx;
    (void)out;
    if (ok < 0) return;
    if (!ok) { char e[300]; last_line(err, e, sizeof e); dlg_message("Could not change the speed", e[0] ? e : "Unknown error"); return; }
    if (screen_top() == s) perf_fill(s);
    const char *o[2] = {"Restart now", "Later"};
    dlg_choice("Saved", "The new speed is used after the next restart.", o, 2, 0, reboot_choice, NULL);
}

static void perf_yes(void *ctx, int yes) {
    Screen *s = ctx;
    PerfP *p = s->priv;
    if (!yes) return;
    const char *args[] = {"oc", "set", p->ids[p->pending], NULL};
    dlg_busy("Changing the speed", args, NULL, 0, oc_cb, s);
}

static void perf_fill(Screen *s) {
    PerfP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    p->n = 0;
    Tsv t;
    char err[200];
    if (ctl(&t, err, sizeof err, "oc", "list", NULL) != 0) {
        list_add(l, LK_INFO, err[0] ? err : "Cannot read the speed presets.", NULL);
        return;
    }
    for (int i = 0; i < t.n && p->n < 10; i++) {
        const Row *r = &t.r[i];
        LItem *it = list_add(l, LK_RADIO, *rf(r, 1) ? rf(r, 1) : rf(r, 0), NULL);
        if (!it) break;
        SCPY(p->ids[p->n], rf(r, 0));
        SCPY(p->detail[p->n], rf(r, 2));
        it->id = p->n++;
        it->on = atoi(rf(r, 3)) != 0;
    }
    tsv_free(&t);
    list_select(l, keep);
}

static void perf_select(Screen *s, int idx) {
    PerfP *p = s->priv;
    LItem *it = &s->list.it[idx];
    if (it->kind != LK_RADIO) return;
    if (it->on) { toast("This speed is already active"); return; }
    p->pending = it->id;
    char msg[600];
    snprintf(msg, sizeof msg, "%.280s\n\nOverclocking can make the Pi hotter and less stable. It takes effect after a restart.", p->detail[it->id]);
    char ttl[160];
    snprintf(ttl, sizeof ttl, "Switch to %.100s?", it->label);
    dlg_confirm(ttl, msg, "Apply", 0, perf_yes, s);
}

static void perf_draw(Screen *s) {
    PerfP *p = s->priv;
    int x = 700, w = 516, y = s->ly;
    int h = 250;
    gfx_rrect(x, y, w, h, 18, C_PANEL);
    List *l = &s->list;
    if (l->n && l->it[l->sel].kind == LK_RADIO) {
        gfx_text(F_MEDB, l->it[l->sel].label, x + 24, y + 20, C_TEXT, AL_LEFT, w - 48);
        gfx_wrap(F_BODY, p->detail[l->it[l->sel].id], x + 24, y + 68, w - 48, C_DIM);
    }
    int wy = y + h + 18;
    const char *warn = "Warning: higher speeds make the Pi hotter and can make it crash or lose saves. Use a heatsink and a good power supply. Changes apply after a restart.";
    int wh = gfx_wrap_h(F_SMALL, warn, w - 48) + 36;
    gfx_rrect(x, wy, w, wh, 18, RGBA(255, 190, 70, 34));
    gfx_wrap(F_SMALL, warn, x + 24, wy + 18, w - 48, C_WARN);
}

Screen *perf_screen_new(void) {
    Screen *s = screen_new("Performance", "A Select,B Back", 1);
    PerfP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = free_priv;
    s->on_select = perf_select;
    s->on_draw = perf_draw;
    s->lx = 64; s->lw = 600;
    perf_fill(s);
    list_select_on(&s->list);
    return s;
}

/* ------------------------------------------------------------------ system */
typedef struct { char temp[48], ver[96]; int pending; } SysP;

static void sys_fill(Screen *s) {
    SysP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    LItem *it;
    if ((it = list_add(l, LK_ACTION, "Temperature", p->temp))) { it->id = 0; SCPY(it->desc, "Press A to read it again"); }
    if ((it = list_add(l, LK_VALUE, "Version", p->ver))) it->id = 1;
    if ((it = list_add(l, LK_ACTION, "Restart PiDen", NULL))) it->id = 2;
    if ((it = list_add(l, LK_ACTION, "Reboot", NULL))) it->id = 3;
    if ((it = list_add(l, LK_ACTION, "Shut down", NULL))) it->id = 4;
    list_select(l, keep);
}

static void sys_read(Screen *s) {
    SysP *p = s->priv;
    char err[100], v[48];
    if (ctl_text(v, sizeof v, err, sizeof err, "sys", "temp", NULL) == 0 && v[0]) {
        char *end;
        strtod(v, &end);
        if (end != v && *end == 0) snprintf(p->temp, sizeof p->temp, "%.30s \xC2\xB0""C", v);
        else SCPY(p->temp, v);
    } else SCPY(p->temp, "unknown");
}

static void sys_done(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx; (void)out;
    if (ok < 0) return;
    if (!ok) { char e[300]; last_line(err, e, sizeof e); dlg_message("It did not work", e[0] ? e : "Unknown error"); }
}

static void sys_yes(void *ctx, int yes) {
    SysP *p = ((Screen *)ctx)->priv;
    if (!yes) return;
    static const char *cmd[] = {NULL, NULL, "restart-ui", "reboot", "poweroff"};
    static const char *ttl[] = {NULL, NULL, "Restarting PiDen", "Restarting", "Shutting down"};
    const char *args[] = {"sys", cmd[p->pending], NULL};
    dlg_busy(ttl[p->pending], args, NULL, 0, sys_done, NULL);
}

static void sys_select(Screen *s, int idx) {
    SysP *p = s->priv;
    int id = s->list.it[idx].id;
    if (id == 0) { sys_read(s); sys_fill(s); toast("Updated"); return; }
    if (id < 2) return;
    p->pending = id;
    if (id == 2) dlg_confirm("Restart PiDen?", "The menu closes and starts again.", "Restart PiDen", 0, sys_yes, s);
    else if (id == 3) dlg_confirm("Reboot the Pi?", "The whole system restarts. This takes about a minute.", "Reboot", 0, sys_yes, s);
    else dlg_confirm("Shut down the Pi?", "You will need to unplug and replug the power to start it again.", "Shut down", 1, sys_yes, s);
}

Screen *system_screen_new(void) {
    Screen *s = screen_new("System", "A Select,B Back", 1);
    SysP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = free_priv;
    s->on_select = sys_select;
    char err[100];
    if (ctl_text(p->ver, sizeof p->ver, err, sizeof err, "sys", "version", NULL) != 0) SCPY(p->ver, "unknown");
    sys_read(s);
    s->list.rowh = 66;
    sys_fill(s);
    return s;
}
