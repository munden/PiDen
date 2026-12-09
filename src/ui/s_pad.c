/* PiDen UI: Controllers screens (tester, map a controller, button layout, leave combo). */
#include "app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ menu */
static void ctl_select(Screen *s, int idx) {
    switch (s->list.it[idx].id) {
    case 0: screen_push(tester_screen_new()); break;
    case 1: screen_push(mapper_screen_new()); break;
    case 2: screen_push(bindings_screen_new("default", "Button layout")); break;
    case 3: screen_push(combo_screen_new()); break;
    }
}

Screen *controllers_screen_new(void) {
    Screen *s = screen_new("Controllers", "A Select,B Back", 1);
    if (!s) return NULL;
    LItem *it;
    if ((it = list_add(&s->list, LK_ACTION, "Controller tester", NULL))) { it->id = 0; SCPY(it->desc, "See every button and stick of the connected controllers light up"); }
    if ((it = list_add(&s->list, LK_ACTION, "Map a controller", NULL))) { it->id = 1; SCPY(it->desc, "Teach PiDen a controller that does not work properly"); }
    if ((it = list_add(&s->list, LK_ACTION, "Button layout", NULL))) { it->id = 2; SCPY(it->desc, "Choose which button does what in the games"); }
    if ((it = list_add(&s->list, LK_ACTION, "Back to menu combo", NULL))) { it->id = 3; SCPY(it->desc, "The buttons that leave a running game"); }
    s->on_select = ctl_select;
    s->list.rowh = 66;
    return s;
}

/* ---------------------------------------------------------------- tester */
typedef struct { int64_t b_since; } TestP;

static Col lit(int on, Col c) { return on ? c : C_LINE; }

static void draw_pad_gc(int x, int y, int w, SDL_GameController *g) {
    int h = w * 62 / 100;
#define BT(b) SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_##b)
#define AX(a) SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_##a)
    gfx_rrect(x + w * 8 / 100, y + h * 4 / 100, w * 24 / 100, h * 9 / 100, 6, lit(BT(LEFTSHOULDER), C_ACCENT));
    gfx_rrect(x + w * 68 / 100, y + h * 4 / 100, w * 24 / 100, h * 9 / 100, 6, lit(BT(RIGHTSHOULDER), C_ACCENT));
    int lt = AX(TRIGGERLEFT) * 100 / 32767, rt = AX(TRIGGERRIGHT) * 100 / 32767;
    gfx_rrect(x, y, w * 5 / 100, h * 22 / 100, 4, C_PANEL2);
    gfx_rrect(x + w * 95 / 100, y, w * 5 / 100, h * 22 / 100, 4, C_PANEL2);
    if (lt > 3) gfx_rrect(x, y + h * 22 / 100 - h * 22 / 100 * lt / 100, w * 5 / 100, h * 22 / 100 * lt / 100 + 1, 4, C_ACCENT);
    if (rt > 3) gfx_rrect(x + w * 95 / 100, y + h * 22 / 100 - h * 22 / 100 * rt / 100, w * 5 / 100, h * 22 / 100 * rt / 100 + 1, 4, C_ACCENT);
    gfx_rrect(x + w * 4 / 100, y + h * 15 / 100, w * 92 / 100, h * 85 / 100, h * 22 / 100, C_PANEL2);
    /* d-pad */
    int dx = x + w * 22 / 100, dy = y + h * 44 / 100, a = w * 5 / 100, L = w * 8 / 100;
    gfx_rrect(dx - a, dy - L - a, 2 * a, L + a, 3, lit(BT(DPAD_UP), C_ACCENT));
    gfx_rrect(dx - a, dy, 2 * a, L + a, 3, lit(BT(DPAD_DOWN), C_ACCENT));
    gfx_rrect(dx - L - a, dy - a, L + a, 2 * a, 3, lit(BT(DPAD_LEFT), C_ACCENT));
    gfx_rrect(dx, dy - a, L + a, 2 * a, 3, lit(BT(DPAD_RIGHT), C_ACCENT));
    gfx_rrect(dx - a, dy - a, 2 * a, 2 * a, 2, C_LINE);
    /* face buttons */
    int fx = x + w * 78 / 100, fy = y + h * 44 / 100, d = w * 7 / 100, r = w * 4 / 100 + 2;
    gfx_circle(fx, fy + d, r, lit(BT(A), RGBA(70, 190, 105, 255)));
    gfx_circle(fx + d, fy, r, lit(BT(B), RGBA(235, 80, 80, 255)));
    gfx_circle(fx - d, fy, r, lit(BT(X), RGBA(80, 140, 240, 255)));
    gfx_circle(fx, fy - d, r, lit(BT(Y), RGBA(240, 200, 60, 255)));
    /* sticks */
    int sr = w * 8 / 100;
    int lx = x + w * 36 / 100, ly = y + h * 74 / 100, rx = x + w * 64 / 100;
    gfx_circle(lx, ly, sr, C_BG1);
    gfx_circle(lx + AX(LEFTX) * sr / 40000, ly + AX(LEFTY) * sr / 40000, sr * 6 / 10, BT(LEFTSTICK) ? C_ACCENT : C_LINE);
    gfx_circle(rx, ly, sr, C_BG1);
    gfx_circle(rx + AX(RIGHTX) * sr / 40000, ly + AX(RIGHTY) * sr / 40000, sr * 6 / 10, BT(RIGHTSTICK) ? C_ACCENT : C_LINE);
    /* centre buttons */
    int cx = x + w / 2, cy = y + h * 38 / 100, sm = w * 2 / 100 + 3;
    gfx_circle(cx - w * 7 / 100, cy, sm, lit(BT(BACK), C_ACCENT));
    gfx_circle(cx + w * 7 / 100, cy, sm, lit(BT(START), C_ACCENT));
    gfx_circle(cx, cy - h * 12 / 100, sm + 3, lit(BT(GUIDE), C_ACCENT));
#undef BT
#undef AX
}

static void draw_pad_raw(int x, int y, int w, int h, SDL_Joystick *js) {
    int nb = SDL_JoystickNumButtons(js), na = SDL_JoystickNumAxes(js);
    gfx_text(F_SMALL, "Not recognised: use Map a controller", x, y, C_WARN, AL_LEFT, w);
    int by = y + 36, cols = 8, cell = (w - 7 * 6) / cols;
    for (int i = 0; i < nb && i < 32; i++)
        gfx_rrect(x + (i % cols) * (cell + 6), by + (i / cols) * (cell + 6), cell, cell, 8, lit(SDL_JoystickGetButton(js, i), C_ACCENT));
    int ay = by + ((nb + cols - 1) / cols) * (cell + 6) + 14;
    for (int i = 0; i < na && i < 8 && ay + 16 < y + h; i++) {
        gfx_rrect(x, ay, w, 12, 6, C_BG1);
        int v = SDL_JoystickGetAxis(js, i);
        gfx_circle(x + 6 + (int)((int64_t)(v + 32768) * (w - 12) / 65535), ay + 6, 8, C_ACCENT);
        ay += 22;
    }
}

static void tester_draw(Screen *s) {
    TestP *p = s->priv;
    int n = pads_count();
    int top = TOPBAR_H + 84, bot = UI_H - HINT_H - 14;
    if (n == 0) {
        gfx_text(F_LARGE, "No controller connected", UI_W / 2, top + 100, C_TEXT, AL_CENTER, 1100);
        gfx_text(F_BODY, "Plug one in with a cable, or pair it under Settings > Bluetooth.", UI_W / 2, top + 170, C_DIM, AL_CENTER, 1100);
        return;
    }
    int cols = n <= 2 ? n : 2, rows = n <= 2 ? 1 : 2;
    int gap = 24, cw = (UI_W - 128 - gap * (cols - 1)) / cols, ch = (bot - top - gap * (rows - 1)) / rows;
    if (cw > 600) cw = 600;
    int total_w = cols * cw + (cols - 1) * gap, x0 = (UI_W - total_w) / 2;
    for (int i = 0; i < n; i++) {
        int cx = x0 + (i % cols) * (cw + gap), cy = top + (i / cols) * (ch + gap);
        gfx_rrect(cx, cy, cw, ch, 20, C_PANEL);
        SDL_Joystick *js = pad_joystick_n(i);
        SDL_GameController *gc = pad_controller_n(i);
        char hdr[160];
        snprintf(hdr, sizeof hdr, "Player %d: %s", i + 1, gc ? SDL_GameControllerName(gc) : js ? SDL_JoystickName(js) : "?");
        gfx_text(F_BODYB, hdr, cx + 24, cy + 16, C_TEXT, AL_LEFT, cw - 48);
        int dw = cw - 120;
        if (dw > (ch - 70) * 100 / 62) dw = (ch - 70) * 100 / 62;
        if (gc) draw_pad_gc(cx + (cw - dw) / 2, cy + 58 + (ch - 70 - dw * 62 / 100) / 2, dw, gc);
        else if (js) draw_pad_raw(cx + 24, cy + 62, cw - 48, ch - 70, js);
    }
    if (p->b_since) {
        int64_t held = g_now - p->b_since;
        int fill = (int)(held * 200 / 1000);
        if (fill > 200) fill = 200;
        gfx_rrect(UI_W / 2 - 100, bot - 10, 200, 8, 4, C_LINE);
        gfx_rrect(UI_W / 2 - 100, bot - 10, fill, 8, 4, C_ACCENT);
    }
}

static int tester_hook(const SDL_Event *e, void *ctx) {
    (void)ctx;
    switch (e->type) {
    case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP: case SDL_CONTROLLERAXISMOTION:
        return e->cbutton.which >= 0; /* real pads only; scripted ones navigate */
    default: return 0;
    }
}

static void tester_update(Screen *s) {
    TestP *p = s->priv;
    int held = 0;
    for (int i = 0; i < pads_count(); i++) {
        SDL_GameController *g = pad_controller_n(i);
        if (g && SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_B)) held = 1;
    }
    if (held) {
        if (!p->b_since) p->b_since = g_now;
        if (g_now - p->b_since >= 1000) { p->b_since = 0; screen_pop(); return; }
        ui_dirty();
        wake_in(50);
    } else p->b_since = 0;
}

static void tester_destroy(Screen *s) {
    input_set_raw_hook(NULL, NULL);
    free(s->priv);
}

Screen *tester_screen_new(void) {
    Screen *s = screen_new("Controller tester", "HOLD B Back,B Back", 0);
    TestP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    SCPY(s->hints, "B Hold to go back");
    s->priv = p;
    s->on_draw = tester_draw;
    s->on_update = tester_update;
    s->on_destroy = tester_destroy;
    input_set_raw_hook(tester_hook, s);
    return s;
}

/* ------------------------------------------------------------ map a pad */
typedef struct { const char *key, *label; int kind; } MStep;
static const MStep msteps[] = {
    {"a", "A (the bottom button)", 0}, {"b", "B (the right button)", 0}, {"x", "X (the left button)", 0}, {"y", "Y (the top button)", 0},
    {"dpup", "D-pad up", 3}, {"dpdown", "D-pad down", 3}, {"dpleft", "D-pad left", 3}, {"dpright", "D-pad right", 3},
    {"leftshoulder", "Left shoulder (LB)", 0}, {"rightshoulder", "Right shoulder (RB)", 0},
    {"lefttrigger", "Left trigger (LT)", 2}, {"righttrigger", "Right trigger (RT)", 2},
    {"leftx", "Left stick: push it RIGHT", 1}, {"lefty", "Left stick: push it DOWN", 1},
    {"rightx", "Right stick: push it RIGHT", 1}, {"righty", "Right stick: push it DOWN", 1},
    {"leftstick", "Click the left stick in", 0}, {"rightstick", "Click the right stick in", 0},
    {"back", "Back / Select / View", 0}, {"start", "Start / Menu", 0}, {"guide", "Guide / Home / Xbox button", 0},
};
#define NSTEPS ((int)(sizeof msteps / sizeof *msteps))

typedef struct {
    int stage; /* 0 waiting for a first press, 1 asking, 2 summary */
    int idx;
    SDL_JoystickID jid;
    SDL_Joystick *js;
    char guid[48], name[96];
    char map[NSTEPS][24];
    int base[16], armed[16];
    int64_t deadline, ignore_until;
} MapP;

static void map_arm(MapP *p) {
    int na = p->js ? SDL_JoystickNumAxes(p->js) : 0;
    for (int i = 0; i < 16; i++) {
        int v = (i < na) ? SDL_JoystickGetAxis(p->js, i) : 0;
        p->armed[i] = abs(v - p->base[i]) < 8000;
    }
}

static void map_next(MapP *p) {
    p->idx++;
    p->deadline = g_now + 10000;
    p->ignore_until = g_now + 350;
    if (p->idx >= NSTEPS) p->stage = 2;
    else map_arm(p);
    ui_dirty();
}

static int map_used(const MapP *p, const char *el) {
    for (int i = 0; i < NSTEPS; i++) if (p->map[i][0] && !strcmp(p->map[i], el)) return 1;
    return 0;
}

static void map_assign(MapP *p, const char *el) {
    if (map_used(p, el)) { toast("That input is already used"); return; }
    SCPY(p->map[p->idx], el);
    map_next(p);
}

static int mapper_hook(const SDL_Event *e, void *ctx) {
    Screen *s = ctx;
    MapP *p = s->priv;
    switch (e->type) {
    case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP: case SDL_CONTROLLERAXISMOTION:
        return e->cbutton.which >= 0;
    case SDL_JOYBUTTONDOWN: case SDL_JOYAXISMOTION: case SDL_JOYHATMOTION: {
        SDL_JoystickID which = e->jbutton.which;
        if (p->stage == 2) return 1;
        if (p->stage == 0) {
            int hit = e->type == SDL_JOYBUTTONDOWN || (e->type == SDL_JOYHATMOTION && e->jhat.value) ||
                      (e->type == SDL_JOYAXISMOTION && abs(e->jaxis.value) > 24000);
            if (!hit) return 1;
            SDL_Joystick *js = SDL_JoystickFromInstanceID(which);
            if (!js) return 1;
            p->jid = which;
            p->js = js;
            SCPY(p->name, SDL_JoystickName(js) ? SDL_JoystickName(js) : "Controller");
            for (char *c = p->name; *c; c++) if (*c == ',') *c = ' ';
            SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(js), p->guid, sizeof p->guid);
            for (int i = 0; i < 16; i++) p->base[i] = i < SDL_JoystickNumAxes(js) ? SDL_JoystickGetAxis(js, i) : 0;
            p->stage = 1;
            p->idx = 0;
            p->deadline = g_now + 10000;
            p->ignore_until = g_now + 600;
            map_arm(p);
            return 1;
        }
        if (which != p->jid || g_now < p->ignore_until) return 1;
        char el[24];
        const MStep *st = &msteps[p->idx];
        if (e->type == SDL_JOYBUTTONDOWN) {
            snprintf(el, sizeof el, "b%d", e->jbutton.button);
            map_assign(p, el);
        } else if (e->type == SDL_JOYHATMOTION) {
            int v = e->jhat.value;
            if (v == SDL_HAT_UP || v == SDL_HAT_DOWN || v == SDL_HAT_LEFT || v == SDL_HAT_RIGHT) {
                snprintf(el, sizeof el, "h%d.%d", e->jhat.hat, v);
                map_assign(p, el);
            }
        } else {
            int a = e->jaxis.axis;
            if (a < 0 || a > 15) return 1;
            int d = e->jaxis.value - p->base[a];
            if (abs(d) < 8000) { p->armed[a] = 1; return 1; }
            if (!p->armed[a] || abs(d) < 20000) return 1;
            p->armed[a] = 0;
            if (st->kind == 1 || st->kind == 2) snprintf(el, sizeof el, "a%d", a);
            else snprintf(el, sizeof el, "%sa%d", d > 0 ? "+" : "-", a);
            map_assign(p, el);
        }
        return 1;
    }
    default: return 0;
    }
}

static int build_mapping(const MapP *p, char *out, size_t n) {
    snprintf(out, n, "%s,%s", p->guid, p->name);
    int count = 0;
    for (int i = 0; i < NSTEPS; i++) {
        if (!p->map[i][0]) continue;
        char part[64];
        snprintf(part, sizeof part, ",%s:%s", msteps[i].key, p->map[i]);
        scat(out, n, part);
        count++;
    }
    scat(out, n, ",platform:Linux");
    return count;
}

static int mapper_press(Screen *s, int btn, int sym) {
    (void)sym;
    MapP *p = s->priv;
    if (p->stage == 1 && btn == B_A) { p->map[p->idx][0] = 0; map_next(p); return 1; }
    if (p->stage == 2 && btn == B_A) {
        if (!p->map[0][0] || !p->map[1][0]) { toast("Assign at least A and B first"); return 1; }
        char str[1024], err[300];
        int cnt = build_mapping(p, str, sizeof str);
        if (ctl(NULL, err, sizeof err, "padmap", "add", str, NULL) != 0) { toast("Could not save: %s", err); return 1; }
        SDL_GameControllerAddMapping(str);
        pads_rescan();
        char msg[300];
        snprintf(msg, sizeof msg, "%s is set up (%d inputs). Check it with the Controller tester.", p->name, cnt);
        screen_pop();
        dlg_message("Controller saved", msg);
        return 1;
    }
    if (btn == B_B) { screen_pop(); return 1; }
    return 1;
}

static void mapper_update(Screen *s) {
    MapP *p = s->priv;
    scpy(s->hints, sizeof s->hints, p->stage == 0 ? "B Cancel" : p->stage == 1 ? "A Skip,B Cancel" : "A Save,B Discard");
    if (p->stage == 1) {
        if (g_now >= p->deadline) { p->map[p->idx][0] = 0; map_next(p); }
        ui_dirty();
        wake_in(100);
    }
}

static void mapper_draw(Screen *s) {
    MapP *p = s->priv;
    int w = 960, x = (UI_W - w) / 2, y = TOPBAR_H + 70, h = UI_H - HINT_H - 24 - y;
    gfx_rrect(x, y, w, h, 22, C_PANEL);
    int cx = UI_W / 2;
    if (pads_count() == 0 && p->stage == 0) {
        gfx_text(F_LARGE, "No controller connected", cx, y + 90, C_TEXT, AL_CENTER, w - 60);
        gfx_text(F_BODY, "Connect the controller first, then come back here.", cx, y + 160, C_DIM, AL_CENTER, w - 60);
        return;
    }
    if (p->stage == 0) {
        gfx_text(F_LARGE, "Press any button", cx, y + 80, C_TEXT, AL_CENTER, w - 60);
        gfx_text(F_BODY, "on the controller you want to set up", cx, y + 140, C_DIM, AL_CENTER, w - 60);
        gfx_text(F_SMALL, "Esc or B on a keyboard cancels", cx, y + h - 50, C_FAINT, AL_CENTER, w - 60);
        return;
    }
    char b[200];
    snprintf(b, sizeof b, "%s", p->name);
    gfx_text(F_BODY, b, cx, y + 26, C_DIM, AL_CENTER, w - 60);
    if (p->stage == 1) {
        snprintf(b, sizeof b, "Step %d of %d", p->idx + 1, NSTEPS);
        gfx_text(F_SMALL, b, cx, y + 70, C_FAINT, AL_CENTER, 0);
        gfx_text(F_MED, "Press or push", cx, y + 120, C_DIM, AL_CENTER, w - 60);
        gfx_text(F_LARGE, msteps[p->idx].label, cx, y + 168, C_ACCENT, AL_CENTER, w - 60);
        int left = (int)((p->deadline - g_now) * 100 / 10000);
        if (left < 0) left = 0;
        gfx_rrect(cx - 250, y + 250, 500, 10, 5, C_LINE);
        gfx_rrect(cx - 250, y + 250, 5 * left, 10, 5, C_ACCENT);
        gfx_text(F_SMALL, "Nothing happens for 10 s: the step is skipped", cx, y + 272, C_FAINT, AL_CENTER, w - 60);
        gfx_text(F_SMALL, "Keyboard or remote: Enter skips now, Esc cancels", cx, y + 302, C_FAINT, AL_CENTER, w - 60);
    } else {
        int cnt = 0;
        for (int i = 0; i < NSTEPS; i++) if (p->map[i][0]) cnt++;
        snprintf(b, sizeof b, "%d of %d inputs mapped", cnt, NSTEPS);
        gfx_text(F_LARGE, b, cx, y + 90, C_ACCENT, AL_CENTER, w - 60);
        gfx_text(F_BODY, "Save it now, or go back to throw it away.", cx, y + 160, C_DIM, AL_CENTER, w - 60);
    }
    /* progress dots */
    int dx = cx - NSTEPS * 24 / 2 + 12, dy = y + h - 60;
    for (int i = 0; i < NSTEPS; i++) {
        Col c = p->map[i][0] ? C_ACCENT : C_LINE;
        gfx_circle(dx + i * 24, dy, i == p->idx && p->stage == 1 ? 8 : 5, c);
    }
}

static void mapper_destroy(Screen *s) {
    input_set_raw_hook(NULL, NULL);
    free(s->priv);
}

Screen *mapper_screen_new(void) {
    Screen *s = screen_new("Map a controller", "A Skip,B Cancel", 0);
    MapP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_press = mapper_press;
    s->on_update = mapper_update;
    s->on_draw = mapper_draw;
    s->on_destroy = mapper_destroy;
    s->no_title = 1;
    input_set_raw_hook(mapper_hook, s);
    return s;
}

/* -------------------------------------------------------- button layout */
typedef struct {
    char scope[48];
    int n;
    char act[40][32], src[40][220];
    int capturing, mode, cap_idx;
    int64_t cap_deadline;
    int armed[6];
    int pending;
} BindP;

static const struct { const char *k, *label; } bind_labels[] = {
    {"a", "N64 A button"}, {"b", "N64 B button"}, {"z", "Z trigger"}, {"l", "L button"}, {"r", "R button"},
    {"start", "Start"}, {"dup", "D-pad up"}, {"ddown", "D-pad down"}, {"dleft", "D-pad left"}, {"dright", "D-pad right"},
    {"cup", "C-up"}, {"cdown", "C-down"}, {"cleft", "C-left"}, {"cright", "C-right"},
    {"stick_x", "Analog stick left / right"}, {"stick_y", "Analog stick up / down"}, {"deadzone", "Stick dead zone (%)"},
};

static void action_label(const char *act, char *out, size_t n) {
    const char *base = act;
    int key = 0;
    if (!strncmp(act, "key.", 4)) { base = act + 4; key = 1; }
    for (size_t i = 0; i < sizeof bind_labels / sizeof *bind_labels; i++)
        if (!strcmp(bind_labels[i].k, base)) {
            snprintf(out, n, "%s%.60s", key ? "Keyboard: " : "", bind_labels[i].label);
            return;
        }
    snprintf(out, n, "%.80s", act);
}

static const char *pad_name(const char *n) {
    static const struct { const char *k, *v; } t[] = {
        {"a", "Pad A"}, {"b", "Pad B"}, {"x", "Pad X"}, {"y", "Pad Y"}, {"leftshoulder", "LB"}, {"rightshoulder", "RB"},
        {"lefttrigger", "LT"}, {"righttrigger", "RT"}, {"leftstick", "L3"}, {"rightstick", "R3"}, {"back", "Back"},
        {"start", "Start"}, {"guide", "Guide"}, {"dpup", "D-pad up"}, {"dpdown", "D-pad down"}, {"dpleft", "D-pad left"},
        {"dpright", "D-pad right"},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].k, n)) return t[i].v;
    return NULL;
}

static void pretty_sources(const char *raw, char *out, size_t n) {
    out[0] = 0;
    char buf[260];
    SCPY(buf, raw);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        tok = str_trim(tok);
        if (!*tok) continue;
        char one[80];
        if (!strncmp(tok, "pad:", 4)) {
            const char *a = tok + 4;
            char sign = 0;
            if (*a == '+' || *a == '-') sign = *a++;
            const char *pn = pad_name(a);
            if (pn) snprintf(one, sizeof one, "%s", pn);
            else {
                const char *stick = !strncmp(a, "left", 4) ? "Left stick" : !strncmp(a, "right", 5) ? "Right stick" : NULL;
                int isx = strlen(a) > 0 && a[strlen(a) - 1] == 'x';
                if (stick && sign) snprintf(one, sizeof one, "%s %s", stick, isx ? (sign == '+' ? "right" : "left") : (sign == '+' ? "down" : "up"));
                else if (stick) snprintf(one, sizeof one, "%s %s", stick, isx ? "left/right" : "up/down");
                else snprintf(one, sizeof one, "%.40s", a);
            }
        } else if (!strncmp(tok, "key:", 4)) snprintf(one, sizeof one, "Key %.40s", tok + 4);
        else snprintf(one, sizeof one, "%.60s", tok);
        if (out[0]) scat(out, n, ", ");
        scat(out, n, one);
    }
}

static void bind_fill(Screen *s) {
    BindP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    p->n = 0;
    Tsv t;
    char err[200];
    int game = strcmp(p->scope, "default") != 0;
    int rc = game ? ctl(&t, err, sizeof err, "bind", "list", p->scope, NULL) : ctl(&t, err, sizeof err, "bind", "list", NULL);
    if (rc != 0) {
        list_add(l, LK_INFO, err[0] ? err : "Cannot read the button layout.", NULL);
        tsv_free(&t);
        return;
    }
    if (game) list_add(l, LK_INFO, "Changes here only apply to this game. Everything you leave alone follows the general layout.", NULL);
    for (int i = 0; i < t.n && p->n < 40; i++) {
        const Row *r = &t.r[i];
        if (!*rf(r, 0)) continue;
        char lab[100], pretty[260];
        action_label(rf(r, 0), lab, sizeof lab);
        if (!strcmp(rf(r, 0), "deadzone")) snprintf(pretty, sizeof pretty, "%s%%", rf(r, 1));
        else pretty_sources(rf(r, 1), pretty, sizeof pretty);
        LItem *it = list_add(l, LK_ACTION, lab, pretty[0] ? pretty : "not set");
        if (!it) break;
        SCPY(p->act[p->n], rf(r, 0));
        SCPY(p->src[p->n], rf(r, 1));
        it->id = p->n++;
    }
    tsv_free(&t);
    LItem *it = list_add(l, LK_ACTION, game ? "Reset this game's controls" : "Reset to defaults", NULL);
    if (it) it->id = -1;
    list_select(l, keep > 0 ? keep : list_first_selectable(l));
}

static void bind_set(Screen *s, int idx, const char *value) {
    BindP *p = s->priv;
    char err[200];
    if (ctl(NULL, err, sizeof err, "bind", "set", p->scope, p->act[idx], value, NULL) != 0) { toast("Could not save: %s", err); return; }
    bind_fill(s);
    toast("Saved");
}

static void bind_add(char *list, size_t n, const char *src) {
    char buf[260];
    SCPY(buf, list);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save))
        if (!strcmp(str_trim(tok), src)) return;
    if (list[0]) scat(list, n, ", ");
    scat(list, n, src);
}

static void cap_finish(Screen *s, const char *src) {
    BindP *p = s->priv;
    input_set_raw_hook(NULL, NULL);
    p->capturing = 0;
    ui_dirty();
    if (!src) { toast("Cancelled"); return; }
    char v[260] = "";
    if (p->mode == 0) { SCPY(v, p->src[p->cap_idx]); }
    bind_add(v, sizeof v, src);
    bind_set(s, p->cap_idx, v);
}

static int cap_hook(const SDL_Event *e, void *ctx) {
    Screen *s = ctx;
    BindP *p = s->priv;
    char src[64];
    int stick_action = !strcmp(p->act[p->cap_idx], "stick_x") || !strcmp(p->act[p->cap_idx], "stick_y");
    switch (e->type) {
    case SDL_CONTROLLERBUTTONDOWN:
        if (e->cbutton.which < 0) return 0;
        if (stick_action) return 1;
        snprintf(src, sizeof src, "pad:%s", SDL_GameControllerGetStringForButton((SDL_GameControllerButton)e->cbutton.button));
        cap_finish(s, src);
        return 1;
    case SDL_CONTROLLERBUTTONUP: return e->cbutton.which >= 0;
    case SDL_CONTROLLERAXISMOTION: {
        if (e->caxis.which < 0) return 0;
        int a = e->caxis.axis, v = e->caxis.value;
        if (a < 0 || a > 5) return 1;
        if (abs(v) < 8000) { p->armed[a] = 1; return 1; }
        if (!p->armed[a] || abs(v) < 20000) return 1;
        p->armed[a] = 0;
        const char *nm = SDL_GameControllerGetStringForAxis((SDL_GameControllerAxis)a);
        if (!nm) return 1;
        int trig = a == SDL_CONTROLLER_AXIS_TRIGGERLEFT || a == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
        if (stick_action) { if (trig) return 1; snprintf(src, sizeof src, "pad:%s", nm); }
        else if (trig) snprintf(src, sizeof src, "pad:%s", nm);
        else snprintf(src, sizeof src, "pad:%c%s", v > 0 ? '+' : '-', nm);
        cap_finish(s, src);
        return 1;
    }
    case SDL_KEYDOWN:
        if (e->key.repeat) return 1;
        if (e->key.keysym.sym == SDLK_ESCAPE) { cap_finish(s, NULL); return 1; }
        snprintf(src, sizeof src, "key:%s", SDL_GetKeyName(e->key.keysym.sym));
        cap_finish(s, src);
        return 1;
    case SDL_KEYUP: case SDL_TEXTINPUT: return 1;
    default: return 0;
    }
}

static void cap_begin(Screen *s, int mode) {
    BindP *p = s->priv;
    p->capturing = 1;
    p->mode = mode;
    p->cap_idx = p->pending;
    p->cap_deadline = g_now + 8000;
    for (int i = 0; i < 6; i++) {
        int v = 0;
        for (int k = 0; k < pads_count(); k++) {
            SDL_GameController *g = pad_controller_n(k);
            if (g) { int a = SDL_GameControllerGetAxis(g, (SDL_GameControllerAxis)i); if (abs(a) > abs(v)) v = a; }
        }
        p->armed[i] = abs(v) < 8000;
    }
    input_set_raw_hook(cap_hook, s);
    ui_dirty();
}

static void bind_choice(void *ctx, int idx) {
    Screen *s = ctx;
    BindP *p = s->priv;
    if (idx == 0) cap_begin(s, 0);
    else if (idx == 1) cap_begin(s, 1);
    else if (idx == 2) bind_set(s, p->pending, "");
}

static void dz_cb(void *ctx, const char *text) {
    Screen *s = ctx;
    BindP *p = s->priv;
    if (!text || !*text) return;
    int v = atoi(text);
    if (v > 50) v = 50;
    if (v < 0) v = 0;
    char b[16];
    snprintf(b, sizeof b, "%d", v);
    bind_set(s, p->pending, b);
}

static void reset_yes(void *ctx, int yes) {
    Screen *s = ctx;
    BindP *p = s->priv;
    if (!yes) return;
    char err[200];
    if (ctl(NULL, err, sizeof err, "bind", "reset", p->scope, NULL) != 0) { toast("Could not reset: %s", err); return; }
    bind_fill(s);
    toast("Back to the defaults");
}

static void bind_select(Screen *s, int idx) {
    BindP *p = s->priv;
    LItem *it = &s->list.it[idx];
    if (it->id == -1) {
        dlg_confirm("Reset the layout?", !strcmp(p->scope, "default") ? "All buttons go back to the PiDen defaults." : "This game follows the general layout again.", "Reset", 1, reset_yes, s);
        return;
    }
    if (it->id < 0 || it->id >= p->n) return;
    p->pending = it->id;
    char lab[100];
    action_label(p->act[it->id], lab, sizeof lab);
    if (!strcmp(p->act[it->id], "deadzone")) {
        char cur[8];
        SCPY(cur, p->src[it->id]);
        dlg_keyboard("Stick dead zone in percent (0 to 50)", cur, 2, KB_NUMERIC, dz_cb, s);
        return;
    }
    const char *o[4] = {"Add a button or key", "Replace with one button or key", "Clear", "Cancel"};
    dlg_choice(lab, "What do you want to do?", o, 4, 0, bind_choice, s);
}

static int bind_press(Screen *s, int btn, int sym) {
    (void)sym;
    BindP *p = s->priv;
    if (p->capturing) {
        if (btn == B_B) cap_finish(s, NULL);
        return 1;
    }
    return 0;
}

static void bind_update(Screen *s) {
    BindP *p = s->priv;
    if (p->capturing) {
        if (g_now >= p->cap_deadline) { cap_finish(s, NULL); return; }
        ui_dirty();
        wake_in(100);
    }
}

static void bind_draw(Screen *s) {
    BindP *p = s->priv;
    if (!p->capturing) return;
    char lab[100];
    action_label(p->act[p->cap_idx], lab, sizeof lab);
    gfx_fill(0, 0, UI_W, UI_H, RGBA(4, 6, 10, 215));
    int w = 880, h = 300, x = (UI_W - w) / 2, y = (UI_H - h) / 2 - 20;
    gfx_rrect(x - 3, y - 3, w + 6, h + 6, 26, RGBA(255, 179, 71, 120));
    gfx_rrect(x, y, w, h, 24, RGBA(26, 33, 48, 255));
    gfx_text(F_MED, lab, x + w / 2, y + 36, C_DIM, AL_CENTER, w - 60);
    gfx_text(F_LARGE, "Press a button or key", x + w / 2, y + 90, C_ACCENT, AL_CENTER, w - 60);
    gfx_text(F_BODY, "Esc on a keyboard cancels, or wait a few seconds", x + w / 2, y + 160, C_DIM, AL_CENTER, w - 60);
    int left = (int)((p->cap_deadline - g_now) * 100 / 8000);
    if (left < 0) left = 0;
    gfx_rrect(x + w / 2 - 200, y + 230, 400, 10, 5, C_LINE);
    gfx_rrect(x + w / 2 - 200, y + 230, 4 * left, 10, 5, C_ACCENT);
}

static void bind_destroy(Screen *s) {
    input_set_raw_hook(NULL, NULL);
    free(s->priv);
}

static void bind_reload(Screen *s) {
    BindP *p = s->priv;
    if (!p->capturing) bind_fill(s); /* never rebuild the list under a running capture */
}

Screen *bindings_screen_new(const char *scope, const char *title) {
    Screen *s = screen_new(title, "A Change,B Back", 1);
    BindP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    SCPY(p->scope, scope);
    s->priv = p;
    s->on_select = bind_select;
    s->on_press = bind_press;
    s->on_update = bind_update;
    s->on_draw = bind_draw;
    s->on_destroy = bind_destroy;
    s->on_reload = bind_reload;
    s->list.rowh = 62;
    bind_fill(s);
    return s;
}

/* ------------------------------------------------------------ leave combo */
static const int hold_opts[] = {800, 1000, 1500, 2000, 3000, 4000};
#define NHOLD ((int)(sizeof hold_opts / sizeof *hold_opts))
typedef struct { unsigned mask; int hold; } ComboP;

static void combo_fill(Screen *s) {
    ComboP *p = s->priv;
    List *l = &s->list;
    int keep = l->sel;
    list_clear(l);
    LItem *it;
    if ((it = list_add(l, LK_TOGGLE, "Guide / Home button", NULL))) { it->id = 0; it->on = (p->mask & 1) != 0; SCPY(it->desc, "The big centre button of Xbox and PlayStation pads"); }
    if ((it = list_add(l, LK_TOGGLE, "Start + Back together", NULL))) { it->id = 1; it->on = (p->mask & 2) != 0; SCPY(it->desc, "Works on every controller"); }
    if ((it = list_add(l, LK_TOGGLE, "L + R + Start together", NULL))) { it->id = 2; it->on = (p->mask & 4) != 0; SCPY(it->desc, "For controllers without Back or Guide"); }
    char v[32];
    snprintf(v, sizeof v, "%.1f s", (double)p->hold / 1000.0);
    if ((it = list_add(l, LK_ACTION, "Hold time", v))) { it->id = 3; SCPY(it->desc, "How long to hold it. Esc held on a keyboard always works too."); }
    list_select(l, keep);
}

static void combo_save(Screen *s) {
    ComboP *p = s->priv;
    char v[64] = "", err[200], h[16];
    if (p->mask & 1) SCAT(v, "guide");
    if (p->mask & 2) { if (v[0]) SCAT(v, ","); SCAT(v, "start+back"); }
    if (p->mask & 4) { if (v[0]) SCAT(v, ","); SCAT(v, "l+r+start"); }
    snprintf(h, sizeof h, "%d", p->hold);
    if (ctl(NULL, err, sizeof err, "config", "set", "home_combo", v, NULL) != 0 ||
        ctl(NULL, err, sizeof err, "config", "set", "home_hold_ms", h, NULL) != 0) toast("Could not save: %s", err);
    combo_reload();
    combo_fill(s);
}

static void combo_cycle(Screen *s, int dir) {
    ComboP *p = s->priv;
    int cur = 0;
    for (int i = 0; i < NHOLD; i++) if (hold_opts[i] == p->hold) cur = i;
    cur = (cur + dir + NHOLD) % NHOLD;
    p->hold = hold_opts[cur];
    combo_save(s);
}

static void combo_select(Screen *s, int idx) {
    ComboP *p = s->priv;
    int id = s->list.it[idx].id;
    if (id == 3) { combo_cycle(s, 1); return; }
    unsigned bit = 1u << id;
    if ((p->mask & bit) && (p->mask & ~bit) == 0) { toast("Keep at least one, so you can always leave a game"); return; }
    p->mask ^= bit;
    combo_save(s);
}

static int combo_press(Screen *s, int btn, int sym) {
    (void)sym;
    if ((btn == B_LEFT || btn == B_RIGHT) && s->list.n && s->list.it[s->list.sel].id == 3) {
        combo_cycle(s, btn == B_RIGHT ? 1 : -1);
        return 1;
    }
    return 0;
}

static void combo_destroy(Screen *s) { free(s->priv); }

Screen *combo_screen_new(void) {
    Screen *s = screen_new("Back to menu combo", "A Change,B Back", 1);
    ComboP *p = calloc(1, sizeof *p);
    if (!s || !p) { free(p); return s; }
    s->priv = p;
    s->on_destroy = combo_destroy;
    s->on_select = combo_select;
    s->on_press = combo_press;
    s->list.rowh = 62;
    char v[160], err[100];
    p->mask = 3;
    p->hold = 1500;
    if (ctl_text(v, sizeof v, err, sizeof err, "config", "get", "home_combo", NULL) == 0) {
        p->mask = 0;
        if (strstr(v, "guide")) p->mask |= 1;
        if (strstr(v, "start+back")) p->mask |= 2;
        if (strstr(v, "l+r+start")) p->mask |= 4;
        if (!p->mask) p->mask = 3;
    }
    if (ctl_text(v, sizeof v, err, sizeof err, "config", "get", "home_hold_ms", NULL) == 0 && atoi(v) >= 300) p->hold = atoi(v);
    combo_fill(s);
    return s;
}
