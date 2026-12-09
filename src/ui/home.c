/* PiDen UI: game list model, the home carousel, and the game pages. */
#include "app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

Game *g_games;
int g_ngames;
char g_games_err[512];

const char *status_label(int st) {
    switch (st) {
    case ST_READY: return "READY";
    case ST_NEED_ROM: return "NEEDS ROM";
    case ST_NEED_BUILD: return "NEEDS BUILD";
    default: return "UNSUPPORTED";
    }
}

void games_free_textures(void) {
    for (int i = 0; i < g_ngames; i++) {
        if (g_games[i].cover) SDL_DestroyTexture(g_games[i].cover);
        g_games[i].cover = NULL;
        g_games[i].cover_tried = 0;
    }
}

/* `games` does not list the optional display order, so ask `game ID` once per id and remember it. */
#define ORDER_NONE 1000000
static struct { char id[48]; int order; } ocache[64];
static int nocache;

static int game_order(const char *id) {
    for (int i = 0; i < nocache; i++) if (!strcmp(ocache[i].id, id)) return ocache[i].order;
    Tsv t;
    char err[200];
    if (ctl(&t, err, sizeof err, "game", id, NULL) != 0) { tsv_free(&t); return ORDER_NONE; }
    int ord = ORDER_NONE;
    for (int i = 0; i < t.n; i++)
        if (!strcmp(rf(&t.r[i], 0), "order") && *rf(&t.r[i], 1)) ord = atoi(rf(&t.r[i], 1));
    tsv_free(&t);
    if (nocache < 64) { SCPY(ocache[nocache].id, id); ocache[nocache].order = ord; nocache++; }
    return ord;
}

static int game_cmp(const Game *a, const Game *b) {
    if (a->order != b->order) return a->order < b->order ? -1 : 1;
    return strcasecmp(a->name, b->name);
}

int games_reload(void) {
    games_free_textures();
    free(g_games);
    g_games = NULL;
    g_ngames = 0;
    g_games_err[0] = 0;
    if (!ctl_available()) {
        snprintf(g_games_err, sizeof g_games_err, "The helper program was not found or is not executable:\n%.400s", g_ctl);
        return -1;
    }
    Tsv t;
    char err[300];
    int rc = ctl(&t, err, sizeof err, "games", NULL);
    if (rc != 0) {
        snprintf(g_games_err, sizeof g_games_err, "pidenctl games failed (code %d)%s%s", rc, err[0] ? ": " : "", err);
        tsv_free(&t);
        return -1;
    }
    g_games = calloc((size_t)t.n + 1, sizeof *g_games);
    if (!g_games) { tsv_free(&t); return -1; }
    for (int i = 0; i < t.n; i++) {
        Game *g = &g_games[g_ngames];
        const Row *r = &t.r[i];
        if (!*rf(r, 0)) continue;
        SCPY(g->id, rf(r, 0));
        SCPY(g->name, *rf(r, 1) ? rf(r, 1) : rf(r, 0));
        const char *st = rf(r, 2);
        g->status = !strcmp(st, "ready") ? ST_READY : !strcmp(st, "need-rom") ? ST_NEED_ROM
                    : !strcmp(st, "need-build") ? ST_NEED_BUILD : ST_UNSUPPORTED;
        SCPY(g->detail, rf(r, 3));
        g_ngames++;
    }
    tsv_free(&t);
    int any = 0;
    for (int i = 0; i < g_ngames; i++) {
        g_games[i].order = game_order(g_games[i].id);
        if (g_games[i].order != ORDER_NONE) any = 1;
    }
    if (any) /* insertion sort: stable and tiny; without any `order` the given order is kept */
        for (int i = 1; i < g_ngames; i++) {
            Game k = g_games[i];
            int j = i - 1;
            while (j >= 0 && game_cmp(&g_games[j], &k) > 0) { g_games[j + 1] = g_games[j]; j--; }
            g_games[j + 1] = k;
        }
    return 0;
}

static SDL_Texture *game_cover(Game *g) {
    if (!g->cover && !g->cover_tried) {
        g->cover_tried = 1;
        char p[700];
        snprintf(p, sizeof p, "%s/games/%.60s/cover.png", g_home, g->id);
        g->cover = gfx_load_tex(p, NULL, NULL);
    }
    return g->cover;
}

static uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
    return h;
}

/* generated placeholder: gradient from the name, abstract circles, the title in plain text */
static void draw_placeholder(const Game *g, int x, int y, int s) {
    uint32_t h = hash_str(g->name);
    Col a = RGBA((Uint8)(40 + (h & 0x3F)), (Uint8)(70 + ((h >> 6) & 0x5F)), (Uint8)(120 + ((h >> 12) & 0x6F)), 255);
    Col b = RGBA((Uint8)(14 + ((h >> 18) & 0x1F)), (Uint8)(18 + ((h >> 22) & 0x1F)), (Uint8)(40 + ((h >> 26) & 0x1F)), 255);
    gfx_gradient(x, y, s, s, a, b);
    gfx_clip(x, y, s, s);
    gfx_circle(x + s * 3 / 4, y + s / 4, s * 3 / 8, RGBA(255, 255, 255, 18));
    gfx_circle(x + s / 5, y + s * 4 / 5, s / 3, RGBA(255, 255, 255, 14));
    gfx_clip_off();
    int fnt = s >= 300 ? F_LARGE : s >= 200 ? F_MEDB : F_BODYB;
    int tw = s - s / 8;
    int th = gfx_wrap_h(fnt, g->name, tw);
    if (th > s - 20) th = s - 20;
    gfx_clip(x, y, s, s);
    gfx_wrap(fnt, g->name, x + s / 16, y + (s - th) / 2, tw, C_TEXT);
    gfx_clip_off();
}

int draw_badge(int x, int y, int status, int font, int align) {
    const char *lab = status_label(status);
    int tw = gfx_text_w(font, lab), w = tw + 28, h = gfx_text_h(font) + 8;
    int x0 = align == AL_CENTER ? x - w / 2 : x;
    Col bg, fg;
    if (status == ST_READY) { bg = C_ACCENT; fg = C_BG0; }
    else if (status == ST_UNSUPPORTED) { bg = RGBA(255, 255, 255, 24); fg = C_DIM; }
    else { bg = RGBA(255, 190, 70, 40); fg = C_WARN; }
    gfx_rrect(x0, y, w, h, h / 2, bg);
    gfx_text(font, lab, x0 + 14, y + 4, fg, AL_LEFT, 0);
    return w;
}

/* ------------------------------------------------------------------ home */
typedef struct { int sel; float pos; int inited; } Home;
static char last_id[48]; /* last selected game, kept across launches ("" = on the Settings tile) */
static char g_web_url[160], g_web_ip[64];
static int g_web_known;

/* Address of the web remote, or "". Refreshed when the IP changes (one quick pidenctl call). */
const char *web_url(void) {
    if (!g_web_known || strcmp(g_web_ip, g_net.ip) != 0) {
        char err[100], u[200];
        g_web_known = 1;
        SCPY(g_web_ip, g_net.ip);
        g_web_url[0] = 0;
        if (ctl_text(u, sizeof u, err, sizeof err, "web", "url", NULL) == 0) SCPY(g_web_url, u);
    }
    return g_web_url;
}

static void home_remember(Home *h) {
    if (h->sel < g_ngames) SCPY(last_id, g_games[h->sel].id); else last_id[0] = 0;
}

static int home_find(const char *id) {
    for (int i = 0; i < g_ngames; i++) if (!strcmp(g_games[i].id, id)) return i;
    return -1;
}

/* First start: the last selected game if still there, else the first READY game, else the first one. */
static void home_pick(Home *h) {
    int i = last_id[0] ? home_find(last_id) : -1;
    if (i < 0) for (int k = 0; k < g_ngames; k++) if (g_games[k].status == ST_READY) { i = k; break; }
    if (i < 0) i = 0;
    h->sel = i;
    h->pos = (float)i;
    h->inited = 1;
    home_remember(h);
}

static int home_count(void) { return g_ngames + 1; }

static void card(int cx, int top, int size, int focus, float emph) {
    int x = cx - size / 2;
    gfx_rrect(x - 4, top + 14, size + 8, size + 8, 26, RGBA(0, 0, 0, 70));
    if (focus) gfx_rrect(x - 4, top - 4, size + 8, size + 8, 26, RGBA(255, 179, 71, (Uint8)(120 + 135 * emph)));
    gfx_rrect(x, top, size, size, 22, C_PANEL);
}

static void draw_settings_icon(int x, int y, int s) {
    gfx_gradient(x, y, s, s, RGBA(34, 46, 70, 255), RGBA(18, 24, 38, 255));
    int pad = s / 6, lw = s - 2 * pad, th = s / 22 + 3;
    for (int i = 0; i < 3; i++) {
        int ly = y + s / 4 + i * (s / 5) + 6;
        gfx_rrect(x + pad, ly, lw, th, th / 2, C_LINE);
        int kx = x + pad + (int)((float)lw * (i == 0 ? 0.7f : i == 1 ? 0.3f : 0.55f));
        gfx_circle(kx, ly + th / 2, s / 14 + 2, C_ACCENT);
    }
}

/* First-run hint while no controller is connected. */
static void ctl_hint_parts(const char *tx[3], Col cl[3], int *nt) {
    const char *url = web_url();
    cl[0] = C_DIM; cl[1] = C_ACCENT; cl[2] = C_DIM;
    if (url[0]) {
        tx[0] = "Connect a controller: plug in a USB pad, or pair one from a phone at ";
        tx[1] = url;
        tx[2] = " or with a keyboard in Settings > Bluetooth";
        *nt = 3;
    } else {
        tx[0] = "Connect a controller: plug in a USB pad, or pair one with a keyboard in Settings > Bluetooth";
        *nt = 1;
    }
}

static int ctl_hint_h(void) {
    const char *tx[3];
    Col cl[3];
    int nt;
    ctl_hint_parts(tx, cl, &nt);
    return gfx_rich(F_SMALL, 0, 0, 1120 - 88, tx, cl, nt, 0) + 24;
}

static void draw_ctl_hint(int h) {
    const char *tx[3];
    Col cl[3];
    int nt, w = 1120, x = (UI_W - w) / 2, y = UI_H - HINT_H - 8 - h;
    ctl_hint_parts(tx, cl, &nt);
    gfx_rrect(x, y, w, h, 16, RGBA(31, 38, 54, 235));
    gfx_icon("gamepad", x + 16, y + (h - 32) / 2, 32, C_ACCENT);
    gfx_rich(F_SMALL, x + 64, y + 12, w - 88, tx, cl, nt, 1);
}

static void home_draw(Screen *s) {
    Home *h = s->priv;
    int n = home_count();
    if (!h->inited && g_ngames > 0) home_pick(h);
    if (g_ngames == 0 && g_games_err[0]) {
        int w = 900, x = (UI_W - w) / 2;
        int th = gfx_wrap_h(F_BODY, g_games_err, w - 80);
        int ph = 150 + th;
        int y = (UI_H - ph) / 2 - 10;
        gfx_rrect(x - 3, y - 3, w + 6, ph + 6, 26, RGBA(255, 98, 98, 130));
        gfx_rrect(x, y, w, ph, 24, C_PANEL);
        gfx_text(F_LARGE, "PiDen cannot load its games", x + 40, y + 28, C_TEXT, AL_LEFT, w - 80);
        gfx_wrap(F_BODY, g_games_err, x + 40, y + 96, w - 80, C_DIM);
        gfx_text(F_BODY, "Press A to try again", x + 40, y + 108 + th, C_ACCENT, AL_LEFT, w - 80);
        return;
    }
    int hint_h = pads_count() == 0 ? ctl_hint_h() : 0; /* first-run hint takes room at the bottom */
    int avail = UI_H - HINT_H - 10 - TOPBAR_H - (hint_h ? hint_h + 6 : 0);
    int tile = avail - 200;
    if (tile > 400) tile = 400;
    if (tile < 220) tile = 220;
    int block = tile + 150;
    int top = TOPBAR_H + (avail - block) / 2 + 6;
    h->pos = ease_to(h->pos, (float)h->sel, 13.0f);
    int lo = (int)floorf(h->pos) - 3, hi = (int)ceilf(h->pos) + 3;
    if (lo < 0) lo = 0;
    if (hi > n - 1) hi = n - 1;
    int order[16], no = 0;
    for (int i = lo; i <= hi && no < 16; i++) order[no++] = i;
    for (int a = 0; a < no; a++)  /* farthest first so the focused card is on top */
        for (int b = a + 1; b < no; b++)
            if (fabsf((float)order[b] - h->pos) > fabsf((float)order[a] - h->pos)) { int t = order[a]; order[a] = order[b]; order[b] = t; }
    for (int k = 0; k < no; k++) {
        int i = order[k];
        float d = (float)i - h->pos, ad = fabsf(d);
        float sc = 1.0f - 0.3f * (ad > 1 ? 1 : ad);
        int size = (int)((float)tile * sc);
        int cx = UI_W / 2 + (int)(d * (float)tile * 0.94f);
        int ctop = top + (tile - size) / 2 + (int)(ad > 1 ? 1 : ad) * 12;
        float emph = 1.0f - (ad > 1 ? 1 : ad);
        int focus = ad < 0.5f;
        gfx_set_alpha((int)(255 * (1.0f - 0.35f * (ad > 1 ? 1 : ad))));
        card(cx, ctop, size, focus, emph);
        int inset = size / 40 + 6, in = size - 2 * inset;
        if (i < g_ngames) {
            Game *g = &g_games[i];
            SDL_Texture *t = ad < 3 ? game_cover(g) : NULL;
            if (t) gfx_tex(t, cx - size / 2 + inset, ctop + inset, in, in, 255);
            else draw_placeholder(g, cx - size / 2 + inset, ctop + inset, in);
            if (g->status != ST_READY) gfx_fill(cx - size / 2 + inset, ctop + inset, in, in, RGBA(0, 0, 0, 70));
        } else {
            draw_settings_icon(cx - size / 2 + inset, ctop + inset, in);
        }
        gfx_set_alpha(255);
    }
    /* caption of the focused entry */
    int cy = top + tile + 26;
    if (h->sel < g_ngames) {
        Game *g = &g_games[h->sel];
        gfx_text(F_LARGE, g->name, UI_W / 2, cy, C_TEXT, AL_CENTER, 1000);
        draw_badge(UI_W / 2, cy + 56, g->status, F_SMALL, AL_CENTER);
        gfx_text(F_BODY, g->detail, UI_W / 2, cy + 56 + 44, C_DIM, AL_CENTER, 1040);
    } else {
        gfx_text(F_LARGE, "Settings", UI_W / 2, cy, C_TEXT, AL_CENTER, 1000);
        gfx_text(F_BODY, "Wi-Fi, Bluetooth, controllers, remote control, updates", UI_W / 2, cy + 56, C_DIM, AL_CENTER, 1040);
        if (g_ngames == 0)
            gfx_text(F_BODY, "No games installed yet. Add a game package from the web remote (see Settings).", UI_W / 2, cy + 96, C_WARN, AL_CENTER, 1100);
    }
    if (hint_h) draw_ctl_hint(hint_h);
    /* position dots */
    if (n > 1 && n <= 24) {
        int dw = n * 22, dx = (UI_W - dw) / 2 + 8, dy = UI_H - HINT_H - 8 - (hint_h ? hint_h + 8 : 0);
        for (int i = 0; i < n; i++) gfx_circle(dx + i * 22, dy, i == h->sel ? 5 : 3, i == h->sel ? C_ACCENT : C_LINE);
    }
}

static int home_press(Screen *s, int btn, int sym) {
    (void)sym;
    Home *h = s->priv;
    int n = home_count();
    if (g_ngames == 0 && g_games_err[0]) {
        if (btn == B_A || btn == B_Y || btn == B_X) { reload_all(); return 1; }
        return 1;
    }
    switch (btn) {
    case B_LEFT: case B_LB: if (h->sel > 0) h->sel--; home_remember(h); return 1;
    case B_RIGHT: case B_RB: if (h->sel < n - 1) h->sel++; home_remember(h); return 1;
    case B_A:
        if (h->sel < g_ngames) gamepage_open(h->sel);
        else screen_push(settings_new());
        return 1;
    case B_X: reload_all(); toast("Game list refreshed"); return 1;
    case B_Y: h->sel = n - 1; home_remember(h); return 1;
    default: return btn == B_B || btn == B_UP || btn == B_DOWN;
    }
}

void home_reload(Screen *s) {
    Home *h = s->priv;
    if (!h->inited) { if (g_ngames > 0) home_pick(h); else if (h->sel > g_ngames) h->sel = g_ngames; return; }
    if (last_id[0]) {
        int i = home_find(last_id);
        if (i < 0) { home_pick(h); return; }
        h->sel = i;
    } else h->sel = g_ngames; /* Settings tile stays selected */
}

static void home_resume(Screen *s) { (void)s; ui_dirty(); }
static void home_destroy(Screen *s) { free(s->priv); }

Screen *home_new(void) {
    Screen *s = screen_new("Home", "A Open,X Refresh,Y Settings", 0);
    if (s) s->no_title = 1;
    Home *h = calloc(1, sizeof *h);
    if (!s || !h) { free(h); return s; }
    s->priv = h;
    s->on_destroy = home_destroy;
    s->on_draw = home_draw;
    s->on_press = home_press;
    s->on_resume = home_resume;
    return s;
}

/* ------------------------------------------------------------- game page */
typedef struct {
    char name[96], status[24], detail[256], res[24], filter[16], rom[256], rom_label[128], players[16];
    char description[512], binary[96], build[24], upstream[160], year[16];
} GInfo;

typedef struct {
    char id[48];
    GInfo gi;
    char url[160];
    int panel_h;
} GP;

static void gp_destroy(Screen *s) { free(s->priv); }

static int gp_status_str(const char *s) {
    return !strcmp(s, "ready") ? ST_READY : !strcmp(s, "need-rom") ? ST_NEED_ROM : !strcmp(s, "need-build") ? ST_NEED_BUILD : ST_UNSUPPORTED;
}

static int gp_load(GP *gp) {
    Tsv t;
    char err[300];
    memset(&gp->gi, 0, sizeof gp->gi);
    gp->url[0] = 0;
    if (ctl(&t, err, sizeof err, "game", gp->id, NULL) != 0) { tsv_free(&t); toast("Cannot read the game: %s", err); return -1; }
    GInfo *g = &gp->gi;
    for (int i = 0; i < t.n; i++) {
        const char *k = rf(&t.r[i], 0), *v = rf(&t.r[i], 1);
        if (!strcmp(k, "name")) SCPY(g->name, v);
        else if (!strcmp(k, "status")) SCPY(g->status, v);
        else if (!strcmp(k, "detail")) SCPY(g->detail, v);
        else if (!strcmp(k, "res")) SCPY(g->res, v);
        else if (!strcmp(k, "filter")) SCPY(g->filter, v);
        else if (!strcmp(k, "rom")) SCPY(g->rom, v);
        else if (!strcmp(k, "rom_label")) SCPY(g->rom_label, v);
        else if (!strcmp(k, "players")) SCPY(g->players, v);
        else if (!strcmp(k, "description")) SCPY(g->description, v);
        else if (!strcmp(k, "binary")) SCPY(g->binary, v);
        else if (!strcmp(k, "build")) SCPY(g->build, v);
        else if (!strcmp(k, "upstream")) SCPY(g->upstream, v);
        else if (!strcmp(k, "year")) SCPY(g->year, v);
    }
    tsv_free(&t);
    if (gp_status_str(g->status) != ST_READY) SCPY(gp->url, web_url());
    return 0;
}

static int gp_status(const GP *gp) {
    const char *s = gp->gi.status;
    return !strcmp(s, "ready") ? ST_READY : !strcmp(s, "need-rom") ? ST_NEED_ROM : !strcmp(s, "need-build") ? ST_NEED_BUILD : ST_UNSUPPORTED;
}

static int can_build_here(const GP *gp) { return strstr(gp->gi.build, "pi") != NULL; }

static const char *panel_heading(int st) {
    return st == ST_NEED_ROM ? "This game needs your ROM" : st == ST_NEED_BUILD ? "This game needs to be built" : "Not available";
}

/* Panel body for a game that is not ready: the `detail` once, then one line on how to supply what is
   missing, with the web address in amber. Returns the height; draws only when draw != 0. */
static int panel_body(const GP *gp, int st, int x, int y, int w, int draw) {
    const char *tx[3];
    Col cl[3];
    int n = 0;
    int h = 0;
    if (gp->gi.detail[0]) {
        if (draw) gfx_wrap(F_BODY, gp->gi.detail, x, y, w, C_TEXT);
        h += gfx_wrap_h(F_BODY, gp->gi.detail, w);
    }
    if (st == ST_NEED_ROM) {
        if (gp->url[0]) { tx[0] = "Open "; tx[1] = gp->url; tx[2] = " on a phone or PC and upload your ROM."; n = 3; }
        else { tx[0] = "Connect to Wi-Fi first, then upload your ROM from a phone or PC."; n = 1; }
    } else if (st == ST_NEED_BUILD) {
        if (can_build_here(gp)) { tx[0] = "Choose Build now below. It uses your ROM."; n = 1; }
        else if (gp->url[0]) { tx[0] = "Then open "; tx[1] = gp->url; tx[2] = " on a phone or PC and upload the package."; n = 3; }
        else { tx[0] = "Connect to Wi-Fi first, then upload the package from a phone or PC."; n = 1; }
    }
    cl[0] = C_DIM; cl[1] = C_ACCENT; cl[2] = C_DIM;
    if (n) {
        if (h) h += 10;
        h += gfx_rich(F_BODY, x, y + h, w, tx, cl, n, draw);
    }
    return h;
}

static void gp_build_cb(void *ctx, int ok, const char *out, const char *err) {
    (void)ctx;
    if (ok < 0) { toast("Build cancelled"); return; }
    games_reload();
    Screen *s = screen_top();
    if (s && s->on_resume) s->on_resume(s);
    if (ok) toast("Build finished");
    else {
        char tail[600], e2[300];
        str_tail_lines(*err ? err : out, 6, tail, sizeof tail);
        if (!*tail) snprintf(tail, sizeof tail, "The build stopped without a message.");
        (void)e2;
        dlg_message("The build failed", tail);
    }
}

static void gp_rebuild(Screen *s) {
    GP *gp = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    int st = gp_status(gp);
    LItem *it;
    if ((st == ST_NEED_ROM || (st == ST_NEED_BUILD && !can_build_here(gp))) && !gp->url[0]) {
        it = list_add(l, LK_ACTION, "Set up Wi-Fi", "to add it from a phone or PC");
        if (it) it->id = 6;
    }
    if (st == ST_READY) { it = list_add(l, LK_ACTION, "Play", NULL); if (it) it->id = 0; }
    else if (st == ST_NEED_BUILD && can_build_here(gp)) { it = list_add(l, LK_ACTION, "Build now", NULL); if (it) it->id = 1; }
    else { it = list_add(l, LK_ACTION, "Play", "not ready yet"); if (it) { it->id = 0; it->enabled = 0; } }
    char v[160];
    snprintf(v, sizeof v, "%s, %s", gp->gi.res[0] && strcmp(gp->gi.res, "native") ? gp->gi.res : "Native",
             !strcmp(gp->gi.filter, "nearest") ? "Sharp pixels" : "Smooth");
    if ((it = list_add(l, LK_ACTION, "Picture size", v))) it->id = 2;
    if ((it = list_add(l, LK_ACTION, "Modifications", NULL))) it->id = 3;
    if ((it = list_add(l, LK_ACTION, "Controls", NULL))) it->id = 4;
    if ((it = list_add(l, LK_ACTION, "About", NULL))) it->id = 5;
    list_select(l, keep);
    /* panel above the list */
    int tw = 800 - 48;
    if (st == ST_READY) {
        int th = gp->gi.description[0] ? gfx_wrap_h(F_BODY, gp->gi.description, tw) : 0;
        gp->panel_h = th ? th + 36 : 0;
    } else {
        int th = panel_body(gp, st, 0, 0, tw, 0);
        gp->panel_h = th ? th + 36 + 44 : 0;
    }
    s->ly = TOPBAR_H + 24 + (gp->panel_h ? gp->panel_h + 20 : 0);
    s->lh = UI_H - HINT_H - 12 - s->ly;
}

static void gp_select(Screen *s, int idx) {
    GP *gp = s->priv;
    int id = s->list.it[idx].id;
    int gi = -1;
    for (int i = 0; i < g_ngames; i++) if (!strcmp(g_games[i].id, gp->id)) gi = i;
    char ttl[160];
    switch (id) {
    case 0: launch_request(gp->id); break;
    case 1: {
        const char *args[] = {"build", gp->id, NULL};
        snprintf(ttl, sizeof ttl, "Building %s", gp->gi.name);
        dlg_busy(ttl, args, NULL, 1, gp_build_cb, NULL);
        break;
    }
    case 2: screen_push(res_screen_new(gp->id, gp->gi.name)); break;
    case 3: screen_push(mods_screen_new(gp->id, gp->gi.name)); break;
    case 4:
        snprintf(ttl, sizeof ttl, "Controls: %s", gp->gi.name);
        screen_push(bindings_screen_new(gp->id, ttl));
        break;
    case 5: screen_push(about_screen_new(gp->id)); break;
    case 6: screen_push(wifi_screen_new()); break;
    }
    (void)gi;
}

static void gp_draw(Screen *s) {
    GP *gp = s->priv;
    int st = gp_status(gp);
    int gi = -1;
    for (int i = 0; i < g_ngames; i++) if (!strcmp(g_games[i].id, gp->id)) gi = i;
    int cs = 300, cx = 64, cy = TOPBAR_H + 24;
    gfx_rrect(cx - 4, cy + 12, cs + 8, cs + 8, 26, RGBA(0, 0, 0, 70));
    gfx_rrect(cx, cy, cs, cs, 22, C_PANEL);
    int in = cs - 16;
    if (gi >= 0) {
        SDL_Texture *t = game_cover(&g_games[gi]);
        if (t) gfx_tex(t, cx + 8, cy + 8, in, in, 255);
        else draw_placeholder(&g_games[gi], cx + 8, cy + 8, in);
        if (st != ST_READY) gfx_fill(cx + 8, cy + 8, in, in, RGBA(0, 0, 0, 70));
    }
    int ty = cy + cs + 22;
    int h = gfx_wrap_h(F_MEDB, gp->gi.name, cs);
    if (h > 3 * gfx_text_h(F_MEDB)) h = 3 * gfx_text_h(F_MEDB);
    gfx_clip(cx, ty, cs, h);
    gfx_wrap(F_MEDB, gp->gi.name, cx, ty, cs, C_TEXT);
    gfx_clip_off();
    ty += h + 12;
    int bw = draw_badge(cx, ty, st, F_SMALL, AL_LEFT);
    (void)bw;
    char pl[64] = "";
    if (gp->gi.players[0]) snprintf(pl, sizeof pl, "%.8s player%s", gp->gi.players, strcmp(gp->gi.players, "1") ? "s" : "");
    if (gp->gi.year[0]) { if (pl[0]) SCAT(pl, "  \xC2\xB7  "); SCAT(pl, gp->gi.year); }
    gfx_text(F_SMALL, pl, cx, ty + 44, C_DIM, AL_LEFT, cs);
    if (gp->panel_h) {
        int px = 420, py = TOPBAR_H + 24, pw = 800;
        gfx_rrect(px, py, pw, gp->panel_h, 18, C_PANEL);
        int ty2 = py + 18;
        if (st == ST_READY) gfx_wrap(F_BODY, gp->gi.description, px + 24, ty2, pw - 48, C_DIM);
        else {
            gfx_text(F_MEDB, panel_heading(st), px + 24, ty2, C_WARN, AL_LEFT, pw - 48);
            ty2 += 44;
            panel_body(gp, st, px + 24, ty2, pw - 48, 1);
        }
    }
}

static void gp_resume(Screen *s) {
    GP *gp = s->priv;
    if (gp_load(gp) == 0) gp_rebuild(s);
    ui_dirty();
}

void gamepage_open(int idx) {
    if (idx < 0 || idx >= g_ngames) return;
    Screen *s = screen_new(g_games[idx].name, "A Select,B Back", 1);
    GP *gp = calloc(1, sizeof *gp);
    if (!s || !gp) { free(gp); return; }
    SCPY(gp->id, g_games[idx].id);
    s->priv = gp;
    s->on_destroy = gp_destroy;
    s->lx = 420; s->lw = 800; s->no_title = 1;
    if (gp_load(gp) != 0) { free(gp); s->priv = NULL; s->on_destroy = NULL; list_free(&s->list); free(s); return; }
    s->on_select = gp_select;
    s->on_reload = gp_resume;
    s->on_draw = gp_draw;
    s->on_resume = gp_resume;
    gp_rebuild(s);
    screen_push(s);
}

int gamepage_is_top(const char *id) {
    Screen *s = screen_top();
    return s && s->on_destroy == gp_destroy && s->priv && !strcmp(((GP *)s->priv)->id, id);
}

/* The game page draws its own title through the cover column, so hide the generic one. */

/* ---------------------------------------------------------- picture size */
typedef struct { char id[48]; char vals[24][24]; int nvals; char filter[16]; int pin; } ResP;

static void res_fill(Screen *s) {
    ResP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    p->nvals = 0;
    Tsv t;
    char err[200];
    if (ctl(&t, err, sizeof err, "res-list", p->id, NULL) != 0) {
        list_add(l, LK_INFO, err[0] ? err : "Cannot read the list of sizes.", NULL);
    } else {
        char grp[24] = "";
        for (int i = 0; i < t.n && p->nvals < 24; i++) {
            const Row *r = &t.r[i];
            if (strcmp(grp, rf(r, 2)) != 0) {
                SCPY(grp, rf(r, 2));
                list_add(l, LK_HEADER, !strcmp(grp, "native") ? "Native" : !strcmp(grp, "16:9") ? "Widescreen 16:9" : !strcmp(grp, "4:3") ? "Classic 4:3" : grp, NULL);
            }
            LItem *it = list_add(l, LK_RADIO, *rf(r, 1) ? rf(r, 1) : rf(r, 0), NULL);
            if (!it) break;
            SCPY(p->vals[p->nvals], rf(r, 0));
            it->id = p->nvals++;
            it->on = atoi(rf(r, 3)) != 0;
        }
        tsv_free(&t);
    }
    list_select(l, keep);
}

/* Select the chosen picture size (not the Smooth/Sharp switch). */
static void res_select_current(Screen *s) {
    List *l = &s->list;
    for (int i = 0; i < l->n; i++)
        if (l->it[i].kind == LK_RADIO && l->it[i].on) { l->sel = i; return; }
}

static void res_read_filter(ResP *p) {
    Tsv t;
    char err[100];
    if (ctl(&t, err, sizeof err, "game", p->id, NULL) == 0) {
        for (int i = 0; i < t.n; i++) if (!strcmp(rf(&t.r[i], 0), "filter")) SCPY(p->filter, rf(&t.r[i], 1));
        tsv_free(&t);
    }
}

static void res_reload(Screen *s) { res_read_filter(s->priv); res_fill(s); }

static void res_set_filter(Screen *s, const char *f) {
    ResP *p = s->priv;
    char err[200];
    if (!strcmp(p->filter, f)) return;
    if (ctl(NULL, err, sizeof err, "set", p->id, "filter", f, NULL) != 0) { toast("Could not change it: %s", err); return; }
    SCPY(p->filter, f);
    toast("Saved");
    ui_dirty();
}

static void res_select(Screen *s, int idx) {
    ResP *p = s->priv;
    LItem *it = &s->list.it[idx];
    char err[200];
    if (ctl(NULL, err, sizeof err, "set", p->id, "res", p->vals[it->id], NULL) != 0) { toast("Could not change it: %s", err); return; }
    res_fill(s);
    toast("Saved");
}

/* The Smooth / Sharp switch is pinned above the scrolling list so it is always in view. */
static int res_press(Screen *s, int btn, int sym) {
    (void)sym;
    ResP *p = s->priv;
    if (p->pin) {
        switch (btn) {
        case B_A: res_set_filter(s, !strcmp(p->filter, "nearest") ? "smooth" : "nearest"); return 1;
        case B_LEFT: res_set_filter(s, "smooth"); return 1;
        case B_RIGHT: res_set_filter(s, "nearest"); return 1;
        case B_DOWN: p->pin = 0; s->list.hide_sel = 0; ui_dirty(); return 1;
        case B_UP: return 1;
        default: return btn != B_B;
        }
    }
    if (btn == B_UP && s->list.sel <= list_first_selectable(&s->list)) {
        p->pin = 1;
        s->list.hide_sel = 1;
        ui_dirty();
        return 1;
    }
    return 0;
}

static void res_draw(Screen *s) {
    ResP *p = s->priv;
    int x = s->lx, w = s->lw, y = TOPBAR_H + 88, h = 64;
    if (p->pin) gfx_rrect(x - 3, y - 3, w + 6, h + 6, 18, C_ACCENT);
    gfx_rrect(x, y, w, h, 15, p->pin ? C_PANEL2 : C_PANEL);
    gfx_text(F_MED, "Pixels", x + 26, y + (h - gfx_text_h(F_MED)) / 2, C_TEXT, AL_LEFT, 200);
    gfx_text(F_SMALL, "Smaller sizes run faster", x + 160, y + (h - gfx_text_h(F_SMALL)) / 2, C_FAINT, AL_LEFT, 280);
    int sharp = !strcmp(p->filter, "nearest");
    const char *lab[2] = {"Smooth", "Sharp"};
    int pw = 130, px = x + w - 20 - 2 * pw - 6;
    for (int i = 0; i < 2; i++) {
        int on = (i == 1) == sharp;
        int bx = px + i * (pw + 6);
        gfx_rrect(bx, y + 10, pw, h - 20, 12, on ? C_ACCENT : C_LINE);
        gfx_text(F_BODY, lab[i], bx + pw / 2, y + (h - gfx_text_h(F_BODY)) / 2, on ? C_BG0 : C_DIM, AL_CENTER, pw);
    }
}

static void res_destroy(Screen *s) { free(s->priv); }

Screen *res_screen_new(const char *id, const char *name) {
    char ttl[160];
    snprintf(ttl, sizeof ttl, "Picture size: %.80s", name);
    Screen *s = screen_new(ttl, "A Select,B Back", 1);
    ResP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    SCPY(p->id, id);
    s->priv = p;
    s->on_destroy = res_destroy;
    s->on_select = res_select;
    s->on_press = res_press;
    s->on_draw = res_draw;
    s->on_reload = res_reload;
    s->ly = TOPBAR_H + 88 + 64 + 14;
    s->lh = UI_H - HINT_H - 16 - s->ly;
    res_read_filter(p);
    res_fill(s);
    res_select_current(s);
    return s;
}

/* ----------------------------------------------------------------- mods */
typedef struct { char id[48]; char ids[40][48]; int n; } ModP;

static void mods_fill(Screen *s) {
    ModP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    p->n = 0;
    Tsv t;
    char err[200];
    if (ctl(&t, err, sizeof err, "mods", p->id, NULL) != 0) {
        list_add(l, LK_INFO, err[0] ? err : "Cannot read the modifications.", NULL);
        return;
    }
    for (int i = 0; i < t.n && p->n < 40; i++) {
        const Row *r = &t.r[i];
        LItem *it = list_add(l, LK_TOGGLE, rf(r, 3), NULL);
        if (!it) break;
        SCPY(p->ids[p->n], rf(r, 0));
        it->id = p->n++;
        it->on = !strcmp(rf(r, 1), "on");
        it->enabled = atoi(rf(r, 2)) != 0;
        if (it->enabled) SCPY(it->desc, rf(r, 4));
        else snprintf(it->desc, sizeof it->desc, "Not available: %s", rf(r, 4));
    }
    tsv_free(&t);
    if (p->n == 0) list_add(l, LK_INFO, "This game has no modifications.", NULL);
    list_select(l, keep);
}

static void mods_reload(Screen *s) { mods_fill(s); }

static void mods_select(Screen *s, int idx) {
    ModP *p = s->priv;
    LItem *it = &s->list.it[idx];
    if (it->kind != LK_TOGGLE) return;
    char err[200];
    if (ctl(NULL, err, sizeof err, "mod", p->id, p->ids[it->id], it->on ? "off" : "on", NULL) != 0) {
        toast("Could not change it: %s", err);
        return;
    }
    it->on = !it->on;
}

Screen *mods_screen_new(const char *id, const char *name) {
    char ttl[160];
    snprintf(ttl, sizeof ttl, "Modifications: %.80s", name);
    Screen *s = screen_new(ttl, "A Switch,B Back", 1);
    ModP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    SCPY(p->id, id);
    s->priv = p;
    s->on_destroy = res_destroy;
    s->on_select = mods_select;
    s->on_reload = mods_reload;
    s->list.rowh = 66;
    mods_fill(s);
    return s;
}

/* ---------------------------------------------------------------- about */
static void about_draw(Screen *s) {
    GP *gp = s->priv;
    GInfo *g = &gp->gi;
    int x = 200, w = 880, y = s->ly;
    gfx_rrect(x, y, w, UI_H - HINT_H - 16 - y, 18, C_PANEL);
    int cx = x + 32, cw = w - 64;
    if (g->description[0]) y += 28, y += gfx_wrap(F_BODY, g->description, cx, y, cw, C_TEXT) + 22;
    else y += 28;
    struct { const char *k; char v[300]; Col c; } rows[8];
    int n = 0;
#define ROW(key, ...) do { rows[n].k = key; snprintf(rows[n].v, sizeof rows[n].v, __VA_ARGS__); rows[n].c = C_TEXT; n++; } while (0)
    ROW("Status", "%s", status_label(gp_status(gp)));
    if (g->rom_label[0]) {
        ROW("ROM", "%s", g->rom_label);
        rows[n - 1].c = C_TEXT;
        ROW("ROM found", "%s", g->rom[0] ? "Yes" : "No, not yet");
        rows[n - 1].c = g->rom[0] ? C_ACCENT : C_WARN;
    }
    if (g->players[0]) ROW("Players", "%s", g->players);
    if (g->year[0]) ROW("Year", "%s", g->year);
    if (g->binary[0]) ROW("Program", "%s", g->binary);
    if (g->upstream[0]) ROW("Upstream", "%s", g->upstream);
#undef ROW
    for (int i = 0; i < n; i++) {
        gfx_text(F_BODY, rows[i].k, cx, y, C_DIM, AL_LEFT, 200);
        gfx_text(F_BODY, rows[i].v, cx + 220, y, rows[i].c, AL_LEFT, cw - 220);
        y += 40;
    }
}

static void about_reload(Screen *s) { GP *gp = s->priv; gp_load(gp); ui_dirty(); }

Screen *about_screen_new(const char *id) {
    Screen *s = screen_new("About", "B Back", 0);
    GP *gp = calloc(1, sizeof *gp);
    if (!s || !gp) { free(gp); return s; }
    SCPY(gp->id, id);
    gp_load(gp);
    SCPY(s->title, gp->gi.name[0] ? gp->gi.name : "About");
    s->priv = gp;
    s->on_destroy = gp_destroy;
    s->on_draw = about_draw;
    s->on_reload = about_reload;
    return s;
}
