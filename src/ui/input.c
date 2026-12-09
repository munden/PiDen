/* PiDen UI: turns controllers, keyboard and the remote virtual pads into menu button presses. */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

typedef struct {
    SDL_JoystickID id;
    SDL_Joystick *js;
    SDL_GameController *gc;
    int dir[2];
} Pad;

#define MAXPADS 8
static Pad pads[MAXPADS];
static int npads;
static RawHook raw_hook;
static void *raw_ctx;

static int combo_mask = 3, hold_ms = 1500;
static int esc_down, combo_since_set, combo_fired;
static int64_t combo_since;
static int vheld[4];

static int rep_btn;
static int64_t rep_next;

void input_set_raw_hook(RawHook h, void *ctx) { raw_hook = h; raw_ctx = ctx; }
int pads_count(void) { return npads; }
SDL_Joystick *pad_joystick_n(int n) { return (n >= 0 && n < npads) ? pads[n].js : NULL; }
SDL_GameController *pad_controller_n(int n) { return (n >= 0 && n < npads) ? pads[n].gc : NULL; }

/* ------------------------------------------------------------ pads */
static void pad_close_all(void) {
    for (int i = 0; i < npads; i++) {
        if (pads[i].gc) SDL_GameControllerClose(pads[i].gc);
        else if (pads[i].js) SDL_JoystickClose(pads[i].js);
    }
    npads = 0;
}

static void pad_open(int devidx) {
    if (npads >= MAXPADS) return;
    SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(devidx);
    if (id < 0) return;
    for (int i = 0; i < npads; i++) if (pads[i].id == id) return;
    Pad *p = &pads[npads];
    memset(p, 0, sizeof *p);
    p->id = id;
    if (SDL_IsGameController(devidx)) {
        p->gc = SDL_GameControllerOpen(devidx);
        if (p->gc) p->js = SDL_GameControllerGetJoystick(p->gc);
    }
    if (!p->js) p->js = SDL_JoystickOpen(devidx);
    if (!p->js) return;
    npads++;
}

static void pad_remove(SDL_JoystickID id) {
    for (int i = 0; i < npads; i++)
        if (pads[i].id == id) {
            if (pads[i].gc) SDL_GameControllerClose(pads[i].gc);
            else if (pads[i].js) SDL_JoystickClose(pads[i].js);
            memmove(&pads[i], &pads[i + 1], (size_t)(npads - i - 1) * sizeof pads[0]);
            npads--;
            return;
        }
}

void pads_rescan(void) {
    pad_close_all();
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) pad_open(i);
    ui_dirty();
}

void pads_init(void) {
    char db[600];
    if (path_join(db, sizeof db, g_config, "gamecontrollerdb.txt") == 0 && access(db, R_OK) == 0)
        SDL_GameControllerAddMappingsFromFile(db);
    pads_rescan();
}

void pads_shutdown(void) {
    pad_close_all();
    rep_btn = 0;
}

/* ------------------------------------------------------------ presses */
static void emit(int btn, int sym) {
    ui_dirty();
    if (dlg_active()) dlg_press(btn, sym);
    else screen_press(btn, sym);
}

static int repeatable(int b) { return b == B_UP || b == B_DOWN || b == B_LEFT || b == B_RIGHT; }

static void hold_down(int btn, int sym) {
    emit(btn, sym);
    if (repeatable(btn)) { rep_btn = btn; rep_next = g_now + 380; }
}

static void hold_up(int btn) {
    if (rep_btn == btn) rep_btn = 0;
}

void input_release_all(void) { rep_btn = 0; }

int btn_from_name(const char *n) {
    static const struct { const char *n; int b; } t[] = {
        {"up", B_UP}, {"down", B_DOWN}, {"left", B_LEFT}, {"right", B_RIGHT}, {"a", B_A}, {"b", B_B}, {"x", B_X},
        {"y", B_Y}, {"lb", B_LB}, {"rb", B_RB}, {"start", B_START}, {"back", B_BACK}, {"guide", B_GUIDE},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcasecmp(n, t[i].n)) return t[i].b;
    return B_NONE;
}

static int map_cbutton(int b) {
    switch (b) {
    case SDL_CONTROLLER_BUTTON_A: return B_A;
    case SDL_CONTROLLER_BUTTON_B: return B_B;
    case SDL_CONTROLLER_BUTTON_X: return B_X;
    case SDL_CONTROLLER_BUTTON_Y: return B_Y;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return B_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return B_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return B_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return B_RIGHT;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return B_LB;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return B_RB;
    case SDL_CONTROLLER_BUTTON_START: return B_START;
    case SDL_CONTROLLER_BUTTON_BACK: return B_BACK;
    case SDL_CONTROLLER_BUTTON_GUIDE: return B_GUIDE;
    default: return B_NONE;
    }
}

static int map_key(SDL_Keycode k) {
    switch (k) {
    case SDLK_UP: return B_UP;
    case SDLK_DOWN: return B_DOWN;
    case SDLK_LEFT: return B_LEFT;
    case SDLK_RIGHT: return B_RIGHT;
    case SDLK_RETURN: case SDLK_KP_ENTER: return B_A;
    case SDLK_ESCAPE: case SDLK_BACKSPACE: return B_B;
    case SDLK_TAB: return B_Y;
    case SDLK_SPACE: return B_X;
    case SDLK_PAGEUP: return B_LB;
    case SDLK_PAGEDOWN: return B_RB;
    default: return B_NONE;
    }
}

static void stick_axis(int *dirs, int axis, int value, int sym) {
    /* axis 0 = x, 1 = y; hysteresis 55% on, 30% off */
    int idx = axis, cur = dirs[idx], nd = cur;
    if (value > 18000) nd = 1;
    else if (value < -18000) nd = -1;
    else if (abs(value) < 10000) nd = 0;
    if (nd == cur) return;
    int neg = axis == 0 ? B_LEFT : B_UP, pos = axis == 0 ? B_RIGHT : B_DOWN;
    if (cur < 0) hold_up(neg);
    if (cur > 0) hold_up(pos);
    dirs[idx] = nd;
    if (nd < 0) hold_down(neg, sym);
    if (nd > 0) hold_down(pos, sym);
}

void input_event(const SDL_Event *e) {
    if (e->type == SDL_JOYDEVICEADDED) { pad_open(e->jdevice.which); ui_dirty(); return; }
    if (e->type == SDL_JOYDEVICEREMOVED) { pad_remove(e->jdevice.which); ui_dirty(); return; }
    if (raw_hook && raw_hook(e, raw_ctx)) { ui_dirty(); return; }
    switch (e->type) {
    case SDL_CONTROLLERBUTTONDOWN: {
        int b = map_cbutton(e->cbutton.button);
        if (b) hold_down(b, 0);
        break;
    }
    case SDL_CONTROLLERBUTTONUP: {
        int b = map_cbutton(e->cbutton.button);
        if (b) hold_up(b);
        break;
    }
    case SDL_CONTROLLERAXISMOTION: {
        int a = e->caxis.axis;
        if (a != SDL_CONTROLLER_AXIS_LEFTX && a != SDL_CONTROLLER_AXIS_LEFTY) break;
        Pad *p = NULL;
        for (int i = 0; i < npads; i++) if (pads[i].id == e->caxis.which) p = &pads[i];
        static int dummy[2];
        stick_axis(p ? p->dir : dummy, a == SDL_CONTROLLER_AXIS_LEFTX ? 0 : 1, e->caxis.value, 0);
        break;
    }
    case SDL_KEYDOWN: {
        if (e->key.keysym.sym == SDLK_ESCAPE && !e->key.repeat) esc_down = 1;
        if (e->key.repeat && !repeatable(map_key(e->key.keysym.sym))) {
            /* hold Backspace to erase quickly in the keyboard dialog */
            if (e->key.keysym.sym == SDLK_BACKSPACE && dlg_active()) emit(B_B, SDLK_BACKSPACE);
            break;
        }
        if (e->key.repeat) break;
        int b = map_key(e->key.keysym.sym);
        if (b) hold_down(b, e->key.keysym.sym);
        break;
    }
    case SDL_KEYUP: {
        if (e->key.keysym.sym == SDLK_ESCAPE) esc_down = 0;
        int b = map_key(e->key.keysym.sym);
        if (b) hold_up(b);
        break;
    }
    case SDL_TEXTINPUT:
        dlg_text_input(e->text.text);
        break;
    default: break;
    }
}

/* ------------------------------------------------------- virtual pads */
void vpad_update(int n, const float ax[6], int held) {
    if (n < 0 || n > 3) return;
    static int vdir[4][2];
    static const struct { int bit, btn; } m[] = {
        {1, B_A}, {2, B_B}, {4, B_X}, {8, B_Y}, {16, B_LB}, {32, B_RB}, {64, B_BACK}, {128, B_START},
        {256, B_UP}, {512, B_DOWN}, {1024, B_LEFT}, {2048, B_RIGHT}, {16384, B_GUIDE},
    };
    int old = vheld[n];
    for (size_t i = 0; i < sizeof m / sizeof *m; i++) {
        int was = old & m[i].bit, is = held & m[i].bit;
        if (is && !was) hold_down(m[i].btn, 0);
        if (!is && was) hold_up(m[i].btn);
    }
    vheld[n] = held;
    stick_axis(vdir[n], 0, (int)(ax[0] * 32767.0f), 0);
    stick_axis(vdir[n], 1, (int)(ax[1] * 32767.0f), 0);
}

void vpad_gone(int n) {
    if (n < 0 || n > 3) return;
    float z[6] = {0};
    vpad_update(n, z, 0);
}

/* ------------------------------------------------------------- combo */
void combo_reload(void) {
    char v[160], err[200];
    combo_mask = 3;
    hold_ms = 1500;
    if (ctl_text(v, sizeof v, err, sizeof err, "config", "get", "home_combo", NULL) == 0) {
        combo_mask = 0;
        if (strstr(v, "guide")) combo_mask |= 1;
        if (strstr(v, "start+back")) combo_mask |= 2;
        if (strstr(v, "l+r+start")) combo_mask |= 4;
    }
    if (ctl_text(v, sizeof v, err, sizeof err, "config", "get", "home_hold_ms", NULL) == 0) {
        int h = atoi(v);
        if (h >= 300 && h <= 10000) hold_ms = h;
    }
}

static int combo_active(void) {
    if (esc_down) return 1;
    for (int i = 0; i < npads; i++) {
        SDL_GameController *g = pads[i].gc;
        if (!g) continue;
        int st = SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_START);
        int bk = SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_BACK);
        int lb = SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
        int rb = SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        if ((combo_mask & 1) && SDL_GameControllerGetButton(g, SDL_CONTROLLER_BUTTON_GUIDE)) return 1;
        if ((combo_mask & 2) && st && bk) return 1;
        if ((combo_mask & 4) && st && lb && rb) return 1;
    }
    for (int n = 0; n < 4; n++) {
        int h = vheld[n];
        if ((combo_mask & 1) && (h & 16384)) return 1;
        if ((combo_mask & 2) && (h & 128) && (h & 64)) return 1;
        if ((combo_mask & 4) && (h & 128) && (h & 16) && (h & 32)) return 1;
    }
    return 0;
}

void input_tick(void) {
    if (rep_btn) {
        if (g_now >= rep_next) {
            rep_next = g_now + 85;
            emit(rep_btn, 0);
        }
        wake_in((int)(rep_next - g_now) > 0 ? (int)(rep_next - g_now) : 1);
    }
    if (combo_active()) {
        if (!combo_since_set) { combo_since_set = 1; combo_since = g_now; }
        if (!combo_fired && g_now - combo_since >= hold_ms) {
            combo_fired = 1;
            goto_home();
        }
        wake_in(50);
    } else {
        combo_since_set = 0;
        combo_fired = 0;
    }
}
