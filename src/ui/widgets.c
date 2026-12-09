/* PiDen UI: list widget, screen stack, toast, top bar and button hints. Dialogs live in dialogs.c. */
#include "app.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ----------------------------------------------------------------- list */
LItem *list_add(List *l, int kind, const char *label, const char *value) {
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        LItem *ni = realloc(l->it, (size_t)nc * sizeof *ni);
        if (!ni) return NULL;
        l->it = ni;
        l->cap = nc;
    }
    LItem *it = &l->it[l->n++];
    memset(it, 0, sizeof *it);
    it->kind = kind;
    it->enabled = 1;
    SCPY(it->label, label);
    SCPY(it->value, value);
    if (!l->rowh) l->rowh = 64;
    return it;
}

void list_clear(List *l) {
    l->n = 0;
    l->sel = 0;
}

void list_free(List *l) {
    free(l->it);
    memset(l, 0, sizeof *l);
}

static int selectable(const LItem *it) { return it->kind != LK_HEADER && it->kind != LK_INFO; }

void list_select_on(List *l) {
    for (int i = 0; i < l->n; i++) if (l->it[i].on && l->it[i].kind == LK_RADIO) { l->sel = i; return; }
}

int list_first_selectable(const List *l) {
    for (int i = 0; i < l->n; i++) if (selectable(&l->it[i])) return i;
    return 0;
}

void list_select(List *l, int idx) {
    if (idx < 0) idx = 0;
    if (idx >= l->n) idx = l->n - 1;
    if (idx < 0) idx = 0;
    l->sel = idx;
    if (l->n && !selectable(&l->it[l->sel])) l->sel = list_first_selectable(l);
    ui_dirty();
}

int list_press(List *l, int btn) {
    if (l->n == 0) return 0;
    int dir = 0, steps = 1;
    if (btn == B_DOWN) dir = 1;
    else if (btn == B_UP) dir = -1;
    else if (btn == B_RB) { dir = 1; steps = 5; }
    else if (btn == B_LB) { dir = -1; steps = 5; }
    else return 0;
    int cur = l->sel;
    for (int s = 0; s < steps; s++) {
        int i = cur + dir;
        while (i >= 0 && i < l->n && !selectable(&l->it[i])) i += dir;
        if (i < 0 || i >= l->n) break;
        cur = i;
    }
    if (cur != l->sel) { l->sel = cur; ui_dirty(); }
    return 1;
}

/* Width left for the description text: toggles and radios keep their control clear. */
static int desc_w(const LItem *it, int w) {
    return w - 52 - (it->kind == LK_TOGGLE ? 90 : it->kind == LK_RADIO ? 50 : it->kind == LK_ACTION ? 40 : 0);
}

/* Number of description lines shown (1 or 2). */
static int desc_lines(const LItem *it, int w) {
    int lh = gfx_text_h(F_SMALL);
    int n = gfx_wrap_h(F_SMALL, it->desc, desc_w(it, w)) / (lh > 0 ? lh : 1);
    return n >= 2 ? 2 : 1;
}

static int item_h(const List *l, const LItem *it, int w) {
    if (it->kind == LK_HEADER) return 50;
    if (it->kind == LK_INFO) return gfx_wrap_h(F_BODY, it->label, w - 40) + 20;
    if (!it->desc[0]) return l->rowh;
    return l->rowh + 34 + (desc_lines(it, w) - 1) * gfx_text_h(F_SMALL);
}

static void draw_bars(int x, int cy, int sig, Col on, Col off) {
    int lit = sig <= 0 ? 0 : sig < 25 ? 1 : sig < 50 ? 2 : sig < 75 ? 3 : 4;
    for (int i = 0; i < 4; i++) {
        int bh = 8 + i * 7;
        gfx_rrect(x + i * 11, cy + 16 - bh, 7, bh, 2, i < lit ? on : off);
    }
}

static void draw_lock(int cx, int cy, Col c, Col bg) {
    gfx_rrect(cx - 7, cy - 12, 14, 16, 7, c);
    gfx_rrect(cx - 3, cy - 8, 6, 12, 3, bg);
    gfx_rrect(cx - 10, cy - 3, 20, 15, 3, c);
}

void list_draw(List *l, int x, int y, int w, int h) {
    const int gap = 10;
    int total = 0, selTop = 0, selH = 0;
    for (int i = 0; i < l->n; i++) {
        int ih = item_h(l, &l->it[i], w);
        if (i == l->sel) { selTop = total; selH = ih; }
        total += ih + gap;
    }
    if (total > 0) total -= gap;
    float target = l->scroll;
    if (selTop - 6 < target) target = (float)(selTop - 6);
    if (selTop + selH + 6 > target + h) target = (float)(selTop + selH + 6 - h);
    if (target > total - h) target = (float)(total - h);
    if (target < 0) target = 0;
    if (!l->placed) { l->scroll = target; l->placed = 1; }
    l->scroll = ease_to(l->scroll, target, 16.0f);
    int off = (int)lroundf(l->scroll);

    gfx_clip(x - 10, y - 6, w + 20, h + 12);
    int cy = 0;
    for (int i = 0; i < l->n; i++) {
        LItem *it = &l->it[i];
        int ih = item_h(l, it, w);
        int ry = y + cy - off;
        cy += ih + gap;
        if (ry + ih < y - 4 || ry > y + h + 4) continue;
        int sel = (i == l->sel) && !l->hide_sel;
        if (it->kind == LK_HEADER) {
            gfx_text(F_SMALL, it->label, x + 8, ry + 22, C_ACCENT, AL_LEFT, w - 16);
            gfx_fill(x + 8, ry + 46, w - 16, 1, RGBA(62, 73, 96, 160));
            continue;
        }
        if (it->kind == LK_INFO) {
            gfx_wrap(F_BODY, it->label, x + 20, ry + 8, w - 40, C_DIM);
            continue;
        }
        Col rowbg = sel ? C_PANEL2 : C_PANEL;
        if (sel) gfx_rrect(x - 3, ry - 3, w + 6, ih + 6, 18, C_ACCENT);
        gfx_rrect(x, ry, w, ih, 15, rowbg);
        Col fg = !it->enabled ? C_FAINT : C_TEXT;
        int mid = ry + ih / 2;
        int rx = x + w - 26;
        int rightw = 0;
        if (it->kind == LK_TOGGLE) {
            gfx_rrect(rx - 64, mid - 16, 64, 32, 16, it->on ? C_ACCENT : C_LINE);
            gfx_circle(it->on ? rx - 16 : rx - 48, mid, 12, it->enabled ? C_TEXT : C_DIM);
            rightw = 90;
        } else if (it->kind == LK_RADIO) {
            gfx_circle(rx - 14, mid, 14, it->on ? C_ACCENT : C_LINE);
            gfx_circle(rx - 14, mid, 10, rowbg);
            if (it->on) gfx_circle(rx - 14, mid, 6, C_ACCENT);
            rightw = 50;
        } else if (it->kind == LK_NET) {
            draw_bars(rx - 44, mid - 8, it->num, it->enabled ? C_TEXT : C_FAINT, C_LINE);
            rx -= 62;
            if (it->flags & 1) { draw_lock(rx - 10, mid, C_DIM, rowbg); rx -= 36; }
            if (it->value[0]) rx -= gfx_text(F_BODY, it->value, rx, mid - gfx_text_h(F_BODY) / 2, it->flags & 2 ? C_ACCENT : C_DIM, AL_RIGHT, w / 3) + 12;
            rightw = w - (rx - x);
        } else if (it->kind == LK_ACTION) {
            gfx_text(F_LARGE, "\xE2\x80\xBA", rx - 2, mid - gfx_text_h(F_LARGE) / 2 - 3, sel ? C_ACCENT : C_FAINT, AL_RIGHT, 0);
            rightw = 40;
            if (it->value[0]) {
                int vw = gfx_text(F_BODY, it->value, rx - 30, mid - gfx_text_h(F_BODY) / 2, sel ? C_TEXT : C_DIM, AL_RIGHT, w * 45 / 100);
                rightw += vw + 20;
            }
        } else if (it->value[0]) {
            int vw = gfx_text(F_BODY, it->value, rx, mid - gfx_text_h(F_BODY) / 2, it->enabled ? (sel ? C_TEXT : C_DIM) : C_FAINT, AL_RIGHT, w * 55 / 100);
            rightw = vw + 24;
        }
        int lw = w - 52 - rightw;
        if (lw < 100) lw = 100;
        int th1 = gfx_text_h(F_MED), th2 = gfx_text_h(F_SMALL);
        int dl = it->desc[0] ? desc_lines(it, w) : 0;
        int ly = it->desc[0] ? mid - (th1 + th2 * dl + 2) / 2 : mid - th1 / 2;
        gfx_text(F_MED, it->label, x + 26, ly, fg, AL_LEFT, lw);
        if (it->desc[0]) {
            int dw = desc_w(it, w);
            int c0 = ly + th1 + 2, c1 = c0 + th2 * dl + 2;
            if (c0 < y - 6) c0 = y - 6;
            if (c1 > y + h + 6) c1 = y + h + 6;
            gfx_clip(x + 26, c0, dw, c1 > c0 ? c1 - c0 : 0);
            gfx_wrap(F_SMALL, it->desc, x + 26, ly + th1 + 2, dw, C_DIM);
            gfx_clip(x - 10, y - 6, w + 20, h + 12);
        }
    }
    gfx_clip_off();
    if (total > h) {
        int th = h * h / total;
        if (th < 40) th = 40;
        int ty = y + (int)((float)(h - th) * (total > h ? (float)off / (float)(total - h) : 0));
        gfx_rrect(x + w + 12, y, 6, h, 3, RGBA(255, 255, 255, 18));
        gfx_rrect(x + w + 12, ty, 6, th, 3, C_LINE);
    }
}

#define MAXSTACK 16
static Screen *stack[MAXSTACK];
static int depth;

/* Word-wrapped text made of coloured pieces (for example a sentence with the web address in amber).
   Returns the height used. With draw == 0 it only measures. */
int gfx_rich(int font, int x, int y, int w, const char *const *txt, const Col *col, int n, int draw) {
    int lh = gfx_text_h(font), cx = 0, cy = 0, space = gfx_text_w(font, "a a") - gfx_text_w(font, "aa");
    for (int i = 0; i < n; i++) {
        const char *p = txt[i];
        while (*p) {
            if (*p == ' ') { cx += space; p++; continue; }
            if (*p == '\n') { cx = 0; cy += lh; p++; continue; }
            char word[200];
            size_t k = 0;
            while (*p && *p != ' ' && *p != '\n' && k < sizeof word - 1) word[k++] = *p++;
            word[k] = 0;
            int ww = gfx_text_w(font, word);
            if (cx > 0 && cx + ww > w) { cx = 0; cy += lh; }
            if (draw) gfx_text(font, word, x + cx, y + cy, col[i], AL_LEFT, 0);
            cx += ww;
        }
    }
    return cy + lh;
}

Screen *screen_at(int i) { return i >= 0 && i < depth ? stack[i] : NULL; }

/* ------------------------------------------------------------ screens */
static int64_t trans_t0;
static int trans_dir = 1;

Screen *screen_new(const char *title, const char *hints, int has_list) {
    Screen *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    SCPY(s->title, title);
    SCPY(s->hints, hints);
    s->has_list = has_list;
    s->list.rowh = 64;
    s->lx = 200;
    s->lw = 880;
    s->ly = TOPBAR_H + 88;
    s->lh = UI_H - HINT_H - 16 - s->ly;
    return s;
}

static void screen_free(Screen *s) {
    if (s->on_destroy) s->on_destroy(s);
    list_free(&s->list);
    free(s);
}

Screen *screen_top(void) { return depth ? stack[depth - 1] : NULL; }
int screen_depth(void) { return depth; }

void screen_push(Screen *s) {
    if (!s) return;
    if (depth >= MAXSTACK) { screen_free(s); return; }
    stack[depth++] = s;
    trans_t0 = g_now;
    trans_dir = 1;
    input_release_all();
    ui_dirty();
}

void screen_pop(void) {
    if (depth <= 1) return;
    screen_free(stack[--depth]);
    trans_t0 = g_now;
    trans_dir = -1;
    input_release_all();
    if (stack[depth - 1]->on_resume) stack[depth - 1]->on_resume(stack[depth - 1]);
    ui_dirty();
}

void screen_pop_to_root(void) {
    while (depth > 1) screen_free(stack[--depth]);
    trans_t0 = g_now;
    trans_dir = -1;
    if (depth && stack[0]->on_resume) stack[0]->on_resume(stack[0]);
    ui_dirty();
}

void screen_set_root(Screen *s) {
    while (depth > 0) screen_free(stack[--depth]);
    if (s) stack[depth++] = s;
    trans_t0 = g_now;
    ui_dirty();
}

void screen_press(int btn, int sym) {
    Screen *s = screen_top();
    if (!s) return;
    if (s->on_press && s->on_press(s, btn, sym)) { ui_dirty(); return; }
    if (s->has_list) {
        if (list_press(&s->list, btn)) return;
        if (btn == B_A && s->list.n > 0 && s->list.sel < s->list.n) {
            LItem *it = &s->list.it[s->list.sel];
            if (it->kind == LK_HEADER || it->kind == LK_INFO) return;
            if (!it->enabled) { toast("%s", it->desc[0] ? it->desc : "Not available"); return; }
            if (s->on_select) s->on_select(s, s->list.sel);
            ui_dirty();
            return;
        }
    }
    if (btn == B_B) screen_pop();
}

void screen_update(void) {
    Screen *s = screen_top();
    if (s && s->on_update) s->on_update(s);
}

void screen_title_draw(Screen *s) {
    gfx_text(F_LARGE, s->title, s->lx, TOPBAR_H + 14, C_TEXT, AL_LEFT, s->lw);
}

void screen_draw(void) {
    Screen *s = screen_top();
    if (!s) return;
    float t = (float)(g_now - trans_t0) / 190.0f;
    if (t >= 1.0f) t = 1.0f; else ui_anim();
    float e = 1.0f - (1.0f - t) * (1.0f - t);
    gfx_set_alpha((int)(255 * e));
    gfx_set_offset((int)((1.0f - e) * 36.0f * (float)trans_dir), 0);
    if (!s->no_title) screen_title_draw(s);
    if (s->has_list) {
        list_draw(&s->list, s->lx, s->ly, s->lw, s->lh);
    }
    if (s->on_draw) s->on_draw(s);
    gfx_set_alpha(255);
    gfx_set_offset(0, 0);
    if (!dlg_active()) draw_hints(s->hints);
}

/* ---------------------------------------------------------------- toast */
static char toast_txt[200];
static int64_t toast_t0;

void toast(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(toast_txt, sizeof toast_txt, fmt, ap);
    va_end(ap);
    toast_t0 = g_now;
    ui_dirty();
}

void toast_update_draw(int draw) {
    if (!toast_txt[0]) return;
    int64_t age = g_now - toast_t0;
    const int life = 2800;
    if (age >= life) { toast_txt[0] = 0; ui_dirty(); return; }
    float a = 1.0f;
    if (age < 160) { a = (float)age / 160.0f; ui_anim(); }
    else if (age > life - 320) { a = (float)(life - age) / 320.0f; ui_anim(); }
    else wake_in((int)(life - 320 - age));
    if (!draw) return;
    int tw = gfx_text_w(F_BODY, toast_txt);
    if (tw > UI_W - 200) tw = UI_W - 200;
    int w = tw + 64, h = 52, x = (UI_W - w) / 2, y = UI_H - HINT_H - 70 + (int)((1.0f - a) * 14.0f);
    gfx_set_alpha((int)(255 * a));
    gfx_rrect(x - 2, y - 2, w + 4, h + 4, 28, RGBA(255, 179, 71, 120));
    gfx_rrect(x, y, w, h, 26, RGBA(24, 30, 44, 245));
    gfx_text(F_BODY, toast_txt, UI_W / 2, y + 12, C_TEXT, AL_CENTER, UI_W - 200);
    gfx_set_alpha(255);
}

/* ------------------------------------------------------- background etc. */
void draw_background(void) {
    gfx_gradient(0, 0, UI_W, UI_H, C_BG0, C_BG1);
}

static void icon_pad(int x, int cy, Col c) {
    gfx_rrect(x, cy - 11, 40, 24, 10, c);
    gfx_circle(x + 9, cy + 1, 7, C_BG0);
    gfx_circle(x + 31, cy + 1, 7, C_BG0);
    gfx_fill(x + 7, cy - 2, 5, 1, c); /* tiny d-pad hint */
    gfx_circle(x + 31, cy + 1, 3, c);
}

void draw_topbar(void) {
    int cy = 44;
    gfx_text(F_LARGE, "Pi", 48, cy - gfx_text_h(F_LARGE) / 2, C_ACCENT, AL_LEFT, 0);
    int pw = gfx_text_w(F_LARGE, "Pi");
    gfx_text(F_LARGE, "Den", 48 + pw, cy - gfx_text_h(F_LARGE) / 2, C_TEXT, AL_LEFT, 0);

    int rx = UI_W - 48;
    char buf[64];
    time_t tt = time(NULL);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    strftime(buf, sizeof buf, "%H:%M", &tmv);
    rx -= gfx_text(F_MEDB, buf, rx, cy - gfx_text_h(F_MEDB) / 2, C_TEXT, AL_RIGHT, 0) + 36;

    int np = pads_count();
    snprintf(buf, sizeof buf, "%d", np);
    Col pc = np > 0 ? C_TEXT : C_FAINT;
    rx -= gfx_text(F_BODYB, buf, rx, cy - gfx_text_h(F_BODYB) / 2, pc, AL_RIGHT, 0) + 8;
    rx -= 36;
    if (gfx_icon("gamepad", rx, cy - 18, 36, pc) != 0) icon_pad(rx - 4, cy, pc);
    rx -= 30;

    /* assets/icons/bluetooth.png reads as a broadcast symbol next to the Wi-Fi bars, so BT stays a text pill */
    Col bc = g_net.bt_powered ? C_ACCENT : C_FAINT;
    gfx_rrect(rx - 46, cy - 14, 46, 28, 14, g_net.bt_powered ? C_ACCENT_D : RGBA(255, 255, 255, 14));
    gfx_text(F_SMALL, "BT", rx - 23, cy - gfx_text_h(F_SMALL) / 2, bc, AL_CENTER, 0);
    rx -= 46 + 30;

    int connected = strcmp(g_net.wifi_state, "connected") == 0;
    const char *label = connected ? (g_net.ip[0] ? g_net.ip : g_net.ssid)
                                  : g_net.ip[0] ? g_net.ip
                                  : strcmp(g_net.wifi_state, "off") == 0 ? "Wi-Fi off"
                                  : g_net.valid ? "No network" : "";
    int lw = gfx_text(F_BODYB, label, rx, cy - gfx_text_h(F_BODYB) / 2, connected || g_net.ip[0] ? C_TEXT : C_DIM, AL_RIGHT, 300);
    rx -= lw + 10;
    int sig = connected ? (g_net.signal > 0 ? g_net.signal : 100) : 0;
    int lvl = sig <= 0 ? 0 : sig < 25 ? 1 : sig < 50 ? 2 : sig < 75 ? 3 : 4;
    char in[16];
    snprintf(in, sizeof in, "wifi%d", lvl);
    rx -= 34;
    if (gfx_icon(in, rx, cy - 17, 34, connected ? C_ACCENT : C_DIM) != 0) draw_bars(rx - 6, cy - 8, sig, C_ACCENT, C_LINE);
}

static void glyph(int x, int cy, const char *g, int *wout) {
    Col col = {0, 0, 0, 255};
    int round = 1;
    char letter[4] = {0};
    if (!strcmp(g, "A")) { col = RGBA(48, 150, 84, 255); letter[0] = 'A'; }
    else if (!strcmp(g, "B")) { col = RGBA(200, 64, 64, 255); letter[0] = 'B'; }
    else if (!strcmp(g, "X")) { col = RGBA(56, 112, 210, 255); letter[0] = 'X'; }
    else if (!strcmp(g, "Y")) { col = RGBA(205, 165, 40, 255); letter[0] = 'Y'; }
    else round = 0;
    if (round) {
        gfx_circle(x + 17, cy, 17, col);
        gfx_text(F_BODYB, letter, x + 17, cy - gfx_text_h(F_BODYB) / 2, C_TEXT, AL_CENTER, 0);
        *wout = 34;
    } else if (!strcmp(g, "DPAD")) {
        gfx_rrect(x + 2, cy - 5, 30, 10, 3, C_DIM);
        gfx_rrect(x + 12, cy - 15, 10, 30, 3, C_DIM);
        *wout = 34;
    } else {
        int tw = gfx_text_w(F_SMALL, g);
        gfx_rrect(x, cy - 15, tw + 20, 30, 10, C_LINE);
        gfx_text(F_SMALL, g, x + 10, cy - gfx_text_h(F_SMALL) / 2, C_TEXT, AL_LEFT, 0);
        *wout = tw + 20;
    }
}

void draw_hints(const char *hints) {
    gfx_gradient(0, UI_H - HINT_H - 24, UI_W, HINT_H + 24, RGBA(0, 0, 0, 0), RGBA(0, 0, 0, 170));
    if (!hints || !*hints) return;
    char buf[200];
    SCPY(buf, hints);
    int x = 48, cy = UI_H - HINT_H / 2 + 6;
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *sp = strchr(tok, ' ');
        const char *label = "";
        if (sp) { *sp = 0; label = sp + 1; }
        int gw = 0;
        glyph(x, cy, tok, &gw);
        x += gw + 10;
        x += gfx_text(F_BODY, label, x, cy - gfx_text_h(F_BODY) / 2, C_DIM, AL_LEFT, 0) + 36;
    }
}
