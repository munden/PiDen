/* PiDen UI: modal dialogs (choice, message, big message, busy/progress, on-screen keyboard). */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DK_NONE, DK_CHOICE, DK_BIG, DK_KB, DK_BUSY };
enum { KA_CHAR, KA_SHIFT, KA_PAGE, KA_SPACE, KA_SHOW, KA_DONE, KA_CANCEL, KA_DEL };

typedef struct { char lab[12]; int act, ch, w, x; } Key;

static struct {
    int kind;
    char title[96];
    char *msg;
    char big[64];
    char opts[8][72];
    int nopts, sel, danger;
    void (*cb_choice)(void *, int);
    void (*cb_kb)(void *, const char *);
    void (*cb_busy)(void *, int, const char *, const char *);
    void *ctx;
    Job *job;
    int cancelable;
    int64_t t0, t_open;
    /* keyboard */
    char text[96];
    int len, maxlen, page, show, flags, row, col, nrows;
    Key keys[6][14];
    int nk[6];
} D;

static void dlg_reset(void) {
    if (D.job) job_free(D.job);
    free(D.msg);
    memset(&D, 0, sizeof D);
}

int dlg_active(void) { return D.kind != DK_NONE; }
void dlg_close_all(void) { dlg_reset(); ui_dirty(); }

static void dlg_open(int kind, const char *title, const char *msg) {
    dlg_reset();
    D.kind = kind;
    SCPY(D.title, title);
    D.msg = strdup(msg ? msg : "");
    D.t_open = g_now;
    ui_dirty();
}

void dlg_choice(const char *title, const char *msg, const char *const *opts, int n, int def,
                void (*cb)(void *, int), void *ctx) {
    dlg_open(DK_CHOICE, title, msg);
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++) SCPY(D.opts[i], opts[i]);
    D.nopts = n;
    D.sel = (def >= 0 && def < n) ? def : 0;
    D.cb_choice = cb;
    D.ctx = ctx;
}

void dlg_confirm(const char *title, const char *msg, const char *yes, int danger, void (*cb)(void *, int), void *ctx) {
    const char *o[2] = {"Cancel", yes ? yes : "OK"};
    dlg_choice(title, msg, o, 2, 0, cb, ctx);
    D.danger = danger;
}

void dlg_message(const char *title, const char *msg) {
    const char *o[1] = {"OK"};
    dlg_choice(title, msg, o, 1, 0, NULL, NULL);
}

void dlg_big(const char *title, const char *big, const char *msg) {
    dlg_open(DK_BIG, title, msg);
    SCPY(D.big, big);
}

void dlg_busy(const char *title, const char *const *args, const char *stdin_data, int cancelable,
              void (*cb)(void *, int, const char *, const char *), void *ctx) {
    dlg_open(DK_BUSY, title, "");
    D.job = job_start(stdin_data, args);
    D.cancelable = cancelable;
    D.cb_busy = cb;
    D.ctx = ctx;
    D.t0 = g_now;
    if (!D.job) {
        void (*c)(void *, int, const char *, const char *) = cb;
        void *x = ctx;
        dlg_reset();
        if (c) c(x, 0, "", "cannot start pidenctl");
    }
}

/* ------------------------------------------------------------ keyboard */
static const char *PAGES[3][4] = {
    {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm.,_"},
    {"!@#$%^&*()", "QWERTYUIOP", "ASDFGHJKL+", "ZXCVBNM:;?"},
    {"!\"#$%&'()*", "+,-./:;<=>", "?@[\\]^_`{|", "}~"},
};

static void kb_add(int row, const char *lab, int act, int ch, int w) {
    Key *k = &D.keys[row][D.nk[row]++];
    SCPY(k->lab, lab);
    k->act = act; k->ch = ch; k->w = w;
}

static void kb_layout(void) {
    memset(D.nk, 0, sizeof D.nk);
    if (D.flags & KB_NUMERIC) {
        for (const char *p = "1234567890"; *p; p++) { char s[2] = {*p, 0}; kb_add(0, s, KA_CHAR, *p, 76); }
        kb_add(0, "Del", KA_DEL, 0, 110);
        kb_add(1, "Cancel", KA_CANCEL, 0, 200);
        kb_add(1, "Done", KA_DONE, 0, 200);
        D.nrows = 2;
    } else {
        for (int r = 0; r < 4; r++)
            for (const char *p = PAGES[D.page][r]; *p; p++) {
                char s[2] = {*p, 0};
                kb_add(r, s, KA_CHAR, *p, 76);
            }
        kb_add(0, "Del", KA_DEL, 0, 110);
        kb_add(4, "Shift", KA_SHIFT, 0, 110);
        kb_add(4, D.page == 2 ? "abc" : "#+=", KA_PAGE, 0, 90);
        kb_add(4, "Space", KA_SPACE, 0, 250);
        if (D.flags & KB_PASSWORD) kb_add(4, D.show ? "Hide" : "Show", KA_SHOW, 0, 100);
        kb_add(4, "Cancel", KA_CANCEL, 0, 110);
        kb_add(4, "Done", KA_DONE, 0, 100);
        D.nrows = 5;
    }
    for (int r = 0; r < D.nrows; r++) {
        int tw = 0;
        for (int c = 0; c < D.nk[r]; c++) tw += D.keys[r][c].w + (c ? 8 : 0);
        int x = (UI_W - tw) / 2;
        for (int c = 0; c < D.nk[r]; c++) { D.keys[r][c].x = x; x += D.keys[r][c].w + 8; }
    }
    if (D.row >= D.nrows) D.row = D.nrows - 1;
    if (D.col >= D.nk[D.row]) D.col = D.nk[D.row] - 1;
}

void dlg_keyboard(const char *title, const char *initial, int maxlen, int flags, void (*cb)(void *, const char *), void *ctx) {
    dlg_open(DK_KB, title, "");
    D.flags = flags;
    D.maxlen = (maxlen > 0 && maxlen < (int)sizeof D.text - 1) ? maxlen : (int)sizeof D.text - 1;
    SCPY(D.text, initial);
    if ((int)strlen(D.text) > D.maxlen) D.text[D.maxlen] = 0;
    D.len = (int)strlen(D.text);
    D.cb_kb = cb;
    D.ctx = ctx;
    D.row = (flags & KB_NUMERIC) ? 0 : 1;
    D.col = 0;
    kb_layout();
    SDL_StartTextInput();
}

static void kb_finish(int ok) {
    char txt[96];
    SCPY(txt, D.text);
    void (*cb)(void *, const char *) = D.cb_kb;
    void *ctx = D.ctx;
    SDL_StopTextInput();
    dlg_reset();
    ui_dirty();
    if (cb) cb(ctx, ok ? txt : NULL);
}

static void kb_char(int ch) {
    if (D.len >= D.maxlen) return;
    if ((D.flags & KB_NUMERIC) && (ch < '0' || ch > '9')) return;
    D.text[D.len++] = (char)ch;
    D.text[D.len] = 0;
}

static void kb_del(void) {
    if (D.len <= 0) return;
    D.len--;
    while (D.len > 0 && ((unsigned char)D.text[D.len] & 0xC0) == 0x80) D.len--;
    D.text[D.len] = 0;
}

static void kb_activate(void) {
    Key *k = &D.keys[D.row][D.col];
    switch (k->act) {
    case KA_CHAR: kb_char(k->ch); break;
    case KA_DEL: kb_del(); break;
    case KA_SPACE: kb_char(' '); break;
    case KA_SHIFT: D.page = D.page == 1 ? 0 : 1; kb_layout(); break;
    case KA_PAGE: D.page = D.page == 2 ? 0 : 2; kb_layout(); break;
    case KA_SHOW: D.show = !D.show; kb_layout(); break;
    case KA_DONE: kb_finish(1); return;
    case KA_CANCEL: kb_finish(0); return;
    }
}

static void kb_move(int dr, int dc) {
    if (dc) {
        D.col = (D.col + dc + D.nk[D.row]) % D.nk[D.row];
    } else if (dr) {
        Key *k = &D.keys[D.row][D.col];
        int cx = k->x + k->w / 2;
        D.row = (D.row + dr + D.nrows) % D.nrows;
        int best = 0, bd = 1 << 30;
        for (int c = 0; c < D.nk[D.row]; c++) {
            int d = abs(D.keys[D.row][c].x + D.keys[D.row][c].w / 2 - cx);
            if (d < bd) { bd = d; best = c; }
        }
        D.col = best;
    }
}

void dlg_text_input(const char *u) {
    if (D.kind != DK_KB || !u) return;
    for (const unsigned char *p = (const unsigned char *)u; *p; p++)
        if (*p >= 32 && *p < 127) kb_char(*p);
    ui_dirty();
}

/* ---------------------------------------------------------------- input */
void dlg_press(int btn, int sym) {
    ui_dirty();
    switch (D.kind) {
    case DK_CHOICE:
        if (btn == B_UP && D.sel > 0) D.sel--;
        else if (btn == B_DOWN && D.sel < D.nopts - 1) D.sel++;
        else if (btn == B_A || btn == B_B) {
            int idx = btn == B_A ? D.sel : -1;
            void (*cb)(void *, int) = D.cb_choice;
            void *ctx = D.ctx;
            dlg_reset();
            if (cb) cb(ctx, idx);
        }
        break;
    case DK_BIG:
        if (btn == B_A || btn == B_B) dlg_reset();
        break;
    case DK_BUSY:
        if (btn == B_B && D.cancelable) {
            void (*cb)(void *, int, const char *, const char *) = D.cb_busy;
            void *ctx = D.ctx;
            dlg_reset();
            if (cb) cb(ctx, -1, "", "cancelled");
        }
        break;
    case DK_KB:
        if (sym == SDLK_ESCAPE) { kb_finish(0); break; }
        if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER || btn == B_START) { kb_finish(1); break; }
        if (btn == B_UP) kb_move(-1, 0);
        else if (btn == B_DOWN) kb_move(1, 0);
        else if (btn == B_LEFT) kb_move(0, -1);
        else if (btn == B_RIGHT) kb_move(0, 1);
        else if (btn == B_A) kb_activate();
        else if (btn == B_B) kb_del();
        else if (btn == B_X) kb_char(' ');
        else if (btn == B_Y && !(D.flags & KB_NUMERIC)) { D.page = D.page == 1 ? 0 : 1; kb_layout(); }
        break;
    default: break;
    }
}

void dlg_update(void) {
    if (D.kind != DK_BUSY) return;
    job_pump(D.job);
    ui_anim();
    if (job_done(D.job)) {
        void (*cb)(void *, int, const char *, const char *) = D.cb_busy;
        void *ctx = D.ctx;
        int ok = job_status(D.job) == 0;
        char *out = strdup(job_out(D.job));
        char *err = strdup(job_err(D.job));
        dlg_reset();
        ui_dirty();
        if (cb) cb(ctx, ok, out ? out : "", err ? err : "");
        free(out);
        free(err);
    }
}

/* ---------------------------------------------------------------- draw */
static void panel(int *x, int *y, int w, int h) {
    *x = (UI_W - w) / 2;
    *y = (UI_H - h) / 2 - 10;
    gfx_rrect(*x - 3, *y - 3, w + 6, h + 6, 26, RGBA(58, 186, 255, 90));
    gfx_rrect(*x, *y, w, h, 24, RGBA(26, 33, 48, 255));
}

static void draw_kb(void) {
    gfx_text(F_LARGE, D.title, UI_W / 2, 92, C_TEXT, AL_CENTER, 1000);
    int fx = (UI_W - 940) / 2, fy = 156;
    gfx_rrect(fx, fy, 940, 76, 16, C_PANEL);
    char shown[300];
    if ((D.flags & KB_PASSWORD) && !D.show) {
        shown[0] = 0;
        for (int i = 0; i < D.len && i < 60; i++) SCAT(shown, "\xE2\x80\xA2");
    } else SCPY(shown, D.text);
    const char *p = shown;
    while (gfx_text_w(F_MED, p) > 880 && *p) { p++; while (((unsigned char)*p & 0xC0) == 0x80) p++; }
    int tw = gfx_text(F_MED, p, fx + 28, fy + 24, C_TEXT, AL_LEFT, 0);
    gfx_fill(fx + 30 + tw, fy + 18, 3, 40, C_ACCENT);
    char cnt[32];
    snprintf(cnt, sizeof cnt, "%d / %d", D.len, D.maxlen);
    gfx_text(F_TINY, cnt, fx + 940 - 16, fy + 80, C_FAINT, AL_RIGHT, 0);
    int top = 262, kh = 64;
    if (UI_H > 760) top += (UI_H - 720) / 4;
    for (int r = 0; r < D.nrows; r++)
        for (int c = 0; c < D.nk[r]; c++) {
            Key *k = &D.keys[r][c];
            int sel = (r == D.row && c == D.col);
            int y = top + r * (kh + 8);
            int active = (k->act == KA_SHIFT && D.page == 1);
            if (sel) gfx_rrect(k->x - 3, y - 3, k->w + 6, kh + 6, 15, C_ACCENT);
            gfx_rrect(k->x, y, k->w, kh, 12, sel ? C_ACCENT : active ? C_ACCENT_D : C_PANEL2);
            Col fg = sel ? C_BG0 : C_TEXT;
            int font = k->act == KA_CHAR ? F_MEDB : F_BODY;
            gfx_text(font, k->lab, k->x + k->w / 2, y + kh / 2 - gfx_text_h(font) / 2, fg, AL_CENTER, k->w - 8);
        }
}

static int count_lines_text(const char *s, int n, char out[][400]) {
    /* last n non-empty lines */
    char tmp[2400];
    str_tail_lines(s, n, tmp, sizeof tmp);
    int c = 0;
    char *save = NULL;
    for (char *l = strtok_r(tmp, "\n", &save); l && c < n; l = strtok_r(NULL, "\n", &save)) {
        char *t = str_trim(l);
        if (*t) SCPY(out[c++], t);
    }
    return c;
}

void dlg_draw(void) {
    if (D.kind == DK_NONE) return;
    float f = (float)(g_now - D.t_open) / 140.0f;
    if (f >= 1) f = 1; else ui_anim();
    gfx_set_alpha((int)(255 * f));
    gfx_fill(0, 0, UI_W, UI_H, RGBA(4, 6, 10, D.kind == DK_KB ? 250 : 190));
    int x, y;
    switch (D.kind) {
    case DK_CHOICE: {
        int pw = 820, tw = pw - 90;
        int mh = D.msg && D.msg[0] ? gfx_wrap_h(F_BODY, D.msg, tw) + 18 : 0;
        int ph = 40 + 44 + mh + D.nopts * 66 + 20;
        panel(&x, &y, pw, ph);
        gfx_text(F_MEDB, D.title, x + 45, y + 36, C_TEXT, AL_LEFT, tw);
        int cy = y + 36 + 54;
        if (mh) { gfx_wrap(F_BODY, D.msg, x + 45, cy, tw, C_DIM); cy += mh; }
        for (int i = 0; i < D.nopts; i++) {
            int sel = i == D.sel;
            Col bg = sel ? ((D.danger && i == D.nopts - 1) ? C_DANGER : C_ACCENT) : C_PANEL2;
            gfx_rrect(x + 45, cy, tw, 56, 14, bg);
            gfx_text(F_MED, D.opts[i], x + pw / 2, cy + 28 - gfx_text_h(F_MED) / 2, sel ? C_BG0 : C_TEXT, AL_CENTER, tw - 20);
            cy += 66;
        }
        draw_hints("A Select,B Cancel");
        break;
    }
    case DK_BIG: {
        int pw = 940, tw = pw - 90;
        int bigf = gfx_text_w(F_GIANT, D.big) <= tw ? F_GIANT : F_HUGE;
        int mh = D.msg && D.msg[0] ? gfx_wrap_h(F_BODY, D.msg, tw) + 10 : 0;
        int ph = 40 + 54 + gfx_text_h(bigf) + 20 + mh + 76 + 20;
        panel(&x, &y, pw, ph);
        gfx_text(F_MEDB, D.title, x + pw / 2, y + 36, C_TEXT, AL_CENTER, tw);
        int cy = y + 36 + 60;
        gfx_text(bigf, D.big, x + pw / 2, cy, C_ACCENT, AL_CENTER, tw);
        cy += gfx_text_h(bigf) + 20;
        if (mh) { gfx_wrap(F_BODY, D.msg, x + 45, cy, tw, C_DIM); cy += mh; }
        gfx_rrect(x + 45, cy + 10, tw, 56, 14, C_ACCENT);
        gfx_text(F_MED, "OK", x + pw / 2, cy + 10 + 28 - gfx_text_h(F_MED) / 2, C_BG0, AL_CENTER, 0);
        draw_hints("A OK");
        break;
    }
    case DK_BUSY: {
        char lines[6][400];
        int nl = count_lines_text(job_out(D.job), 6, lines);
        if (nl == 0) nl = count_lines_text(job_err(D.job), 3, lines);
        int pw = 940, rows = nl > 0 ? nl : 1;
        int ph = 60 + 70 + rows * 30 + 40;
        panel(&x, &y, pw, ph);
        gfx_spinner(x + 70, y + 74, 24, C_ACCENT);
        gfx_text(F_MEDB, D.title, x + 130, y + 74 - gfx_text_h(F_MEDB) / 2, C_TEXT, AL_LEFT, pw - 260);
        char el[32];
        snprintf(el, sizeof el, "%ds", (int)((g_now - D.t0) / 1000));
        gfx_text(F_BODY, el, x + pw - 45, y + 74 - gfx_text_h(F_BODY) / 2, C_FAINT, AL_RIGHT, 0);
        int cy = y + 120;
        if (nl == 0) gfx_text(F_SMALL, "Please wait...", x + 45, cy, C_DIM, AL_LEFT, pw - 90);
        for (int i = 0; i < nl; i++) {
            gfx_text(F_SMALL, lines[i], x + 45, cy, i == nl - 1 ? C_TEXT : C_DIM, AL_LEFT, pw - 90);
            cy += 30;
        }
        draw_hints(D.cancelable ? "B Cancel" : "");
        wake_in(500);
        break;
    }
    case DK_KB:
        draw_kb();
        draw_hints("A Type,B Delete,X Space,Y Shift,START Done");
        break;
    default: break;
    }
    gfx_set_alpha(255);
}
