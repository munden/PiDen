/* piden_bridge.c - see piden_bridge.h. One portable C99 file: SDL2 only, Linux, no GL.
 *
 * Contents: bindings ($PIDEN_BINDINGS), controllers (every pad, hot-plug, generic mapping for pads SDL does
 * not know), keyboard, press latching, the remote channel ($PIDEN_RUN: fifo `in`, `info`, `frame.bmp`), the
 * home combo, render-size parsing and the preview scaler.
 * Reference implementations it replaces: SM64pi's pi/controller_pg.c and GoldenPi's port/src/pigames.c.
 *
 * Locking: SDL's joystick lock first, then `mx`, everywhere (SDL posts joystick events with its lock held,
 * and our event watch runs inside that). All bridge state lives behind both.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "piden_bridge.h"

#define MAX_SRC        8
#define HOME_HOLD_DEF  1500
#define TRIGGER_ON     0.30f     /* trigger axes count as pressed above this */
#define AXIS_BTN_ON    0.50f     /* sticks used as buttons */
#define SCAN_MS        1000

/* ------------------------------------------------------------------------------------------------ bindings */

enum { ACT_A, ACT_B, ACT_Z, ACT_START, ACT_DUP, ACT_DDOWN, ACT_DLEFT, ACT_DRIGHT, ACT_L, ACT_R,
       ACT_CUP, ACT_CDOWN, ACT_CLEFT, ACT_CRIGHT, NBTN };

static const struct { const char *name; uint16_t bit; } k_btn[NBTN] = {
    { "a", PDB_A }, { "b", PDB_B }, { "z", PDB_Z }, { "start", PDB_START },
    { "dup", PDB_DUP }, { "ddown", PDB_DDOWN }, { "dleft", PDB_DLEFT }, { "dright", PDB_DRIGHT },
    { "l", PDB_L }, { "r", PDB_R },
    { "cup", PDB_CUP }, { "cdown", PDB_CDOWN }, { "cleft", PDB_CLEFT }, { "cright", PDB_CRIGHT },
};

enum { SRC_BTN = 1, SRC_AXIS = 2, SRC_KEY = 3 };
typedef struct { uint8_t kind; int8_t sign; int code; } Src;       /* sign: axis direction as a button; as a stick, the multiplier */
typedef struct { Src s[MAX_SRC]; int n; } SrcList;

static struct {
    SrcList pad[NBTN], key[NBTN];
    SrcList stick_pad[2];          /* [0] x  [1] y: pad axes (sign = multiplier, +y already flipped to up) */
    SrcList stick_key[2][2];       /* [axis][0 = negative (left / down), 1 = positive (right / up)] */
    int deadzone;                  /* percent */
} B;

/* Mirrors DEFAULTS in piden/bindings.py (pidenctl); bridge/test_bridge.c compares the two (`make -C bridge test`). */
static const char k_defaults[] =
    "[default]\n"
    "a = pad:a\n"
    "b = pad:x, pad:b\n"
    "z = pad:lefttrigger, pad:leftshoulder\n"
    "l = pad:back\n"
    "r = pad:righttrigger, pad:rightshoulder\n"
    "start = pad:start\n"
    "dup = pad:dpup\n"
    "ddown = pad:dpdown\n"
    "dleft = pad:dpleft\n"
    "dright = pad:dpright\n"
    "cup = pad:-righty\n"
    "cdown = pad:+righty\n"
    "cleft = pad:-rightx\n"
    "cright = pad:+rightx, pad:y\n"
    "stick_x = pad:leftx\n"
    "stick_y = pad:lefty\n"
    "deadzone = 12\n"
    "key.a = key:X\n"
    "key.b = key:C\n"
    "key.z = key:Z\n"
    "key.l = key:A\n"
    "key.r = key:S\n"
    "key.start = key:Return\n"
    "key.dup = key:T\n"
    "key.ddown = key:G\n"
    "key.dleft = key:F\n"
    "key.dright = key:H\n"
    "key.cup = key:I\n"
    "key.cdown = key:K\n"
    "key.cleft = key:J\n"
    "key.cright = key:L\n"
    "key.stick_up = key:Up\n"
    "key.stick_down = key:Down\n"
    "key.stick_left = key:Left\n"
    "key.stick_right = key:Right\n";

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* one source token: "pad:a", "pad:-righty", "pad:+rightx", "key:Left Shift". Returns false if unknown. */
static bool parse_source(const char *tok, Src *out) {
    if (!strncasecmp(tok, "pad:", 4)) {
        const char *n = tok + 4;
        int sign = 0;
        char low[40];
        size_t i = 0;
        if (*n == '+' || *n == '-') { sign = *n == '-' ? -1 : 1; n++; }
        for (; n[i] && i + 1 < sizeof low; i++) low[i] = (char)tolower((unsigned char)n[i]);
        low[i] = 0;
        if (!low[0]) return false;
        SDL_GameControllerAxis ax = SDL_GameControllerGetAxisFromString(low);
        if (ax != SDL_CONTROLLER_AXIS_INVALID) { out->kind = SRC_AXIS; out->sign = (int8_t)sign; out->code = (int)ax; return true; }
        if (sign) return false;
        SDL_GameControllerButton bt = SDL_GameControllerGetButtonFromString(low);
        if (bt != SDL_CONTROLLER_BUTTON_INVALID) { out->kind = SRC_BTN; out->sign = 0; out->code = (int)bt; return true; }
        return false;
    }
    if (!strncasecmp(tok, "key:", 4)) {
        const char *n = tok + 4;
        SDL_Scancode sc = SDL_SCANCODE_UNKNOWN;
        SDL_Keycode kc = SDL_GetKeyFromName(n);
        if (kc != SDLK_UNKNOWN) sc = SDL_GetScancodeFromKey(kc);
        if (sc == SDL_SCANCODE_UNKNOWN) sc = SDL_GetScancodeFromName(n);
        if (sc == SDL_SCANCODE_UNKNOWN || (int)sc >= SDL_NUM_SCANCODES) return false;
        out->kind = SRC_KEY; out->sign = 0; out->code = (int)sc;
        return true;
    }
    return false;
}

/* a comma list. Fills pad-kind and key-kind sources separately; returns the number of tokens that were bad. */
static int parse_list(char *val, SrcList *pad, SrcList *key) {
    int bad = 0;
    pad->n = key->n = 0;
    for (char *tok = val; tok;) {
        char *comma = strchr(tok, ',');
        if (comma) *comma = 0;
        char *t = trim(tok);
        if (*t) {
            Src s;
            if (!parse_source(t, &s)) bad++;
            else if (s.kind == SRC_KEY) { if (key->n < MAX_SRC) key->s[key->n++] = s; }
            else if (pad->n < MAX_SRC) pad->s[pad->n++] = s;
        }
        tok = comma ? comma + 1 : NULL;
    }
    return bad;
}

/* one "key = value" line. Returns true when the line was understood. */
static bool apply_line(char *key, char *val) {
    for (char *c = key; *c; c++) *c = (char)tolower((unsigned char)*c);
    if (!strcmp(key, "deadzone")) {
        char *end;
        long v = strtol(val, &end, 10);
        if (end == val || *trim(end) || v < 0 || v > 60) return false;
        B.deadzone = (int)v;
        return true;
    }
    bool is_key = !strncmp(key, "key.", 4);
    const char *name = is_key ? key + 4 : key;
    int act = -1;
    for (int i = 0; i < NBTN; i++) if (!strcmp(name, k_btn[i].name)) act = i;
    SrcList pad, kl;
    if (act >= 0) {
        if (!*val) { if (is_key) B.key[act].n = 0; else B.pad[act].n = 0; return true; }
        int bad = parse_list(val, &pad, &kl);
        if (!pad.n && !kl.n) return false;
        (void)bad;                                    /* bad tokens next to good ones are dropped */
        if (pad.n) B.pad[act] = pad;
        if (kl.n) B.key[act] = kl;
        return true;
    }
    if (!is_key && (!strcmp(name, "stick_x") || !strcmp(name, "stick_y"))) {
        int ax = name[6] == 'y';
        if (!*val) { B.stick_pad[ax].n = 0; return true; }
        parse_list(val, &pad, &kl);
        int n = 0;
        SrcList out;
        for (int i = 0; i < pad.n; i++) {
            if (pad.s[i].kind != SRC_AXIS) continue;
            out.s[n] = pad.s[i];
            int m = pad.s[i].sign ? pad.s[i].sign : 1;
            out.s[n].sign = (int8_t)(ax ? -m : m);        /* SDL y is down, the N64's is up */
            n++;
        }
        if (!n) return false;
        out.n = n;
        B.stick_pad[ax] = out;
        return true;
    }
    if (is_key) {
        int ax = -1, dir = 0;
        if (!strcmp(name, "stick_left")) { ax = 0; dir = 0; }
        else if (!strcmp(name, "stick_right")) { ax = 0; dir = 1; }
        else if (!strcmp(name, "stick_down")) { ax = 1; dir = 0; }
        else if (!strcmp(name, "stick_up")) { ax = 1; dir = 1; }
        if (ax < 0) return false;
        if (!*val) { B.stick_key[ax][dir].n = 0; return true; }
        parse_list(val, &pad, &kl);
        if (!kl.n) return false;
        B.stick_key[ax][dir] = kl;
        return true;
    }
    return false;
}

/* feed the lines of one [section] of an ini text. Returns the number of ignored lines. */
static int parse_ini(const char *text, const char *section) {
    int bad = 0;
    bool in = false;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        p = nl ? nl + 1 : p + strlen(p);
        char *l = trim(line);
        if (!*l || *l == '#' || *l == ';') continue;
        if (*l == '[') {
            char *close = strchr(l, ']');
            in = close && (*close = 0, !strcasecmp(trim(l + 1), section));
            continue;
        }
        /* inline comment: whitespace then # */
        for (char *c = l; *c; c++) if (*c == '#' && c > l && isspace((unsigned char)c[-1])) { *c = 0; break; }
        l = trim(l);
        char *eq = strchr(l, '=');
        if (!in) continue;
        if (!eq) { bad++; continue; }
        *eq = 0;
        char *k = trim(l), *v = trim(eq + 1);
        if (!*k || !apply_line(k, v)) bad++;
    }
    return bad;
}

/* ------------------------------------------------------------------------------------------------ state */

typedef struct {
    bool btn[SDL_CONTROLLER_BUTTON_MAX];
    float ax[SDL_CONTROLLER_AXIS_MAX];
} Snap;

static struct {
    bool inited, atexit_set, we_started_gc;
    char game_id[48];
    SDL_mutex *mx;
    SDL_GameController *slot[PDB_MAX_PLAYERS];
    SDL_JoystickID slot_id[PDB_MAX_PLAYERS];
    SDL_JoystickID rejected[16];
    int n_rejected;
    Uint32 next_scan;
    bool rescan;
    bool keys[SDL_NUM_SCANCODES];
    bool rpad_on[PDB_MAX_PLAYERS];
    Snap rpad[PDB_MAX_PLAYERS];
    uint16_t latch[PDB_MAX_PLAYERS], evprev[PDB_MAX_PLAYERS], prev_out[PDB_MAX_PLAYERS], redo[PDB_MAX_PLAYERS];
    bool free_rs, no_kbd;
    /* remote */
    int rfd;
    char dir[200], info_path[256], frame_path[256], tmp_path[256];
    char rbuf[1024];
    size_t rbuf_n;
    SDL_atomic_t frame_req;        /* width asked for, 0 = none */
    int frame_w;                   /* width of the picture to write */
    bool quit_remote;
    /* home combo */
    unsigned combo;                /* bit 0 guide, 1 start+back, 2 l+r+start */
    Uint32 hold_ms, combo_since;
    bool quit_combo;
    uint8_t *frame_buf;
    size_t frame_cap;
} G = { .rfd = -1 };

static void lock_all(void) { if (SDL_WasInit(SDL_INIT_JOYSTICK)) SDL_LockJoysticks(); SDL_LockMutex(G.mx); }
static void unlock_all(void) { SDL_UnlockMutex(G.mx); if (SDL_WasInit(SDL_INIT_JOYSTICK)) SDL_UnlockJoysticks(); }

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ------------------------------------------------------------------------------------------------ stick maths */

void pdb_stick_shape(float x, float y, float dz, int8_t *ox, int8_t *oy) {
    float m = sqrtf(x * x + y * y);
    int rx = 0, ry = 0;
    dz = clampf(dz, 0.0f, 0.95f);
    if (m > dz && m > 0.0f) {
        float m2 = (m - dz) / (1.0f - dz);
        if (m2 > 1.0f) m2 = 1.0f;
        float ux = x / m, uy = y / m, c = fabsf(ux), s = fabsf(uy);
        float k1 = (float)PDB_STICK_MAX / (c > s ? c : s);                 /* flat sides: 80 on the axes */
        float k2 = 2.0f * 70.0f / (c + s);                                 /* clipped corners: 70 + 70 on the diagonal */
        float k = k1 < k2 ? k1 : k2;
        rx = (int)lroundf(ux * m2 * k);
        ry = (int)lroundf(uy * m2 * k);
    }
    if (rx > PDB_STICK_MAX) rx = PDB_STICK_MAX;
    if (rx < -PDB_STICK_MAX) rx = -PDB_STICK_MAX;
    if (ry > PDB_STICK_MAX) ry = PDB_STICK_MAX;
    if (ry < -PDB_STICK_MAX) ry = -PDB_STICK_MAX;
    if (ox) *ox = (int8_t)rx;
    if (oy) *oy = (int8_t)ry;
}

/* ------------------------------------------------------------------------------------------------ evaluation */

static bool src_on(const Src *s, const Snap *p) {
    if (s->kind == SRC_BTN) return p->btn[s->code];
    if (s->kind != SRC_AXIS) return false;
    if (G.free_rs && (s->code == SDL_CONTROLLER_AXIS_RIGHTX || s->code == SDL_CONTROLLER_AXIS_RIGHTY)) return false;
    float v = p->ax[s->code];
    bool trig = s->code == SDL_CONTROLLER_AXIS_TRIGGERLEFT || s->code == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
    float thr = trig ? TRIGGER_ON : AXIS_BTN_ON;
    if (s->sign > 0) return v > thr;
    if (s->sign < 0) return v < -thr;
    return trig ? v > thr : fabsf(v) > thr;
}

static uint16_t buttons_pad(const Snap *p) {
    uint16_t m = 0;
    for (int a = 0; a < NBTN; a++)
        for (int i = 0; i < B.pad[a].n; i++) if (src_on(&B.pad[a].s[i], p)) { m |= k_btn[a].bit; break; }
    return m;
}

static uint16_t buttons_keys(void) {
    uint16_t m = 0;
    for (int a = 0; a < NBTN; a++)
        for (int i = 0; i < B.key[a].n; i++) if (G.keys[B.key[a].s[i].code]) { m |= k_btn[a].bit; break; }
    return m;
}

static void merge_vec(float *x, float *y, float vx, float vy) {
    if (vx * vx + vy * vy > *x * *x + *y * *y) { *x = vx; *y = vy; }
}

static void stick_pad(const Snap *p, float *x, float *y) {
    float v[2] = { 0, 0 };
    for (int ax = 0; ax < 2; ax++)
        for (int i = 0; i < B.stick_pad[ax].n; i++) {
            const Src *s = &B.stick_pad[ax].s[i];
            float a = p->ax[s->code] * (float)s->sign;
            if (fabsf(a) > fabsf(v[ax])) v[ax] = a;
        }
    *x = v[0]; *y = v[1];
}

static void stick_keys(float *x, float *y) {
    float v[2] = { 0, 0 };
    for (int ax = 0; ax < 2; ax++) {
        bool neg = false, pos = false;
        for (int i = 0; i < B.stick_key[ax][0].n; i++) if (G.keys[B.stick_key[ax][0].s[i].code]) neg = true;
        for (int i = 0; i < B.stick_key[ax][1].n; i++) if (G.keys[B.stick_key[ax][1].s[i].code]) pos = true;
        v[ax] = (pos ? 1.0f : 0.0f) - (neg ? 1.0f : 0.0f);
    }
    *x = v[0]; *y = v[1];
}

static bool snap_slot(int p, Snap *s) {
    SDL_GameController *g = G.slot[p];
    if (!g) return false;
    for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; i++) s->btn[i] = SDL_GameControllerGetButton(g, (SDL_GameControllerButton)i) != 0;
    for (int i = 0; i < SDL_CONTROLLER_AXIS_MAX; i++) {
        float v = SDL_GameControllerGetAxis(g, (SDL_GameControllerAxis)i) / 32767.0f;
        s->ax[i] = clampf(v, -1.0f, 1.0f);
    }
    return true;
}

/* Everything feeding one player: buttons (all sources), stick and right stick vectors (largest wins). */
static bool eval_player(int p, uint16_t *buttons, float *sx, float *sy, float *rx, float *ry) {
    Snap s;
    uint16_t m = 0;
    float x = 0, y = 0, qx = 0, qy = 0;
    bool conn = false;
    if (snap_slot(p, &s)) {
        float vx, vy;
        conn = true;
        m |= buttons_pad(&s);
        stick_pad(&s, &vx, &vy); merge_vec(&x, &y, vx, vy);
        merge_vec(&qx, &qy, s.ax[SDL_CONTROLLER_AXIS_RIGHTX], -s.ax[SDL_CONTROLLER_AXIS_RIGHTY]);
    }
    if (G.rpad_on[p]) {
        float vx, vy;
        conn = true;
        m |= buttons_pad(&G.rpad[p]);
        stick_pad(&G.rpad[p], &vx, &vy); merge_vec(&x, &y, vx, vy);
        merge_vec(&qx, &qy, G.rpad[p].ax[SDL_CONTROLLER_AXIS_RIGHTX], -G.rpad[p].ax[SDL_CONTROLLER_AXIS_RIGHTY]);
    }
    if (p == 0 && !G.no_kbd) {
        float vx, vy;
        conn = true;
        m |= buttons_keys();
        stick_keys(&vx, &vy); merge_vec(&x, &y, vx, vy);
    }
    *buttons = m; *sx = x; *sy = y; *rx = qx; *ry = qy;
    return conn;
}

/* a state change was seen (event, remote line): remember presses that may be gone by the next read */
static void latch_update(int p) {
    uint16_t m;
    float a, b, c, d;
    eval_player(p, &m, &a, &b, &c, &d);
    G.latch[p] |= (uint16_t)(m & ~G.evprev[p]);
    G.evprev[p] = m;
}

/* ------------------------------------------------------------------------------------------------ controllers */

static bool has_ci(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++) if (!strncasecmp(h, n, l)) return true;
    return false;
}

/* a joystick SDL has no mapping for: the common Linux layouts, by button count */
static bool generic_map(int idx, const char *name) {
    SDL_Joystick *js = SDL_JoystickOpen(idx);
    if (!js) return false;
    int ax = SDL_JoystickNumAxes(js), bt = SDL_JoystickNumButtons(js), ht = SDL_JoystickNumHats(js);
    Uint16 vendor = SDL_JoystickGetVendor(js);
    SDL_JoystickClose(js);
    if (ax < 2 || bt < 4) return false;
    char guid[33], nm[48], map[640];
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(idx), guid, sizeof guid);
    size_t k = 0;
    for (const char *p = name; *p && k + 1 < sizeof nm; p++) nm[k++] = (*p == ',' || (unsigned char)*p < 32) ? ' ' : *p;
    nm[k] = 0;
    int n = snprintf(map, sizeof map, "%s,%s,platform:Linux", guid, nm);
#define ADD(s) do { n += snprintf(map + n, sizeof map - (size_t)n, "%s", s); } while (0)
    if (bt >= 15) {
        ADD(",a:b0,b:b1,x:b3,y:b4,leftshoulder:b6,rightshoulder:b7,back:b10,start:b11,guide:b12,leftstick:b13,rightstick:b14");
        if (ax >= 6 && vendor == 0x054c) ADD(",leftx:a0,lefty:a1,rightx:a2,righty:a5,lefttrigger:a3,righttrigger:a4");
        else if (ax >= 6) ADD(",leftx:a0,lefty:a1,rightx:a3,righty:a4,lefttrigger:a2,righttrigger:a5");
        else { ADD(",leftx:a0,lefty:a1,lefttrigger:b8,righttrigger:b9"); if (ax >= 4) ADD(",rightx:a2,righty:a3"); }
    } else {
        ADD(",a:b0,b:b1,x:b2,y:b3");
        if (bt >= 6) ADD(",leftshoulder:b4,rightshoulder:b5");
        if (bt >= 8) ADD(",back:b6,start:b7");
        if (bt >= 9) ADD(",guide:b8");
        if (bt >= 11) ADD(",leftstick:b9,rightstick:b10");
        ADD(",leftx:a0,lefty:a1");
        if (ax >= 6) ADD(",lefttrigger:a2,rightx:a3,righty:a4,righttrigger:a5");
        else if (ax >= 4) ADD(",rightx:a2,righty:a3");
    }
    if (ht >= 1) ADD(",dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2");
    ADD(",");
#undef ADD
    if (SDL_GameControllerAddMapping(map) < 0) return false;
    fprintf(stderr, "piden: '%s' is not in SDL's controller database: generic mapping (%d axes, %d buttons, %d hats)\n", name, ax, bt, ht);
    return SDL_IsGameController(idx) == SDL_TRUE;
}

static void pads_scan(void) {
    for (int i = 0; i < PDB_MAX_PLAYERS; i++)
        if (G.slot[i] && !SDL_GameControllerGetAttached(G.slot[i])) {
            fprintf(stderr, "piden: controller %d disconnected\n", i);
            SDL_GameControllerClose(G.slot[i]);
            G.slot[i] = NULL; G.evprev[i] = 0; G.latch[i] = 0;
        }
    int n = SDL_NumJoysticks();
    for (int idx = 0; idx < n; idx++) {
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(idx);
        bool known = id < 0;
        for (int i = 0; i < PDB_MAX_PLAYERS && !known; i++) if (G.slot[i] && G.slot_id[i] == id) known = true;
        for (int i = 0; i < G.n_rejected && !known; i++) if (G.rejected[i] == id) known = true;
        if (known) continue;
        const char *nm = SDL_JoystickNameForIndex(idx);
        char name[64];
        snprintf(name, sizeof name, "%s", nm && nm[0] ? nm : "Controller");
        bool bad = has_ci(name, "touch") || has_ci(name, "motion sensor") || has_ci(name, "accelerometer") ||
                   has_ci(name, "gyro") || has_ci(name, "digitizer");
        int slot = -1;
        for (int i = 0; i < PDB_MAX_PLAYERS; i++) if (!G.slot[i]) { slot = i; break; }
        if (!bad && slot < 0) break;                                   /* four pads already: look again later */
        if (bad || (!SDL_IsGameController(idx) && !generic_map(idx, name)) || !(G.slot[slot] = SDL_GameControllerOpen(idx))) {
            if (G.n_rejected < 16) G.rejected[G.n_rejected++] = id;
            else { memmove(G.rejected, G.rejected + 1, 15 * sizeof G.rejected[0]); G.rejected[15] = id; }
            continue;
        }
        G.slot_id[slot] = id;
        G.evprev[slot] = 0; G.latch[slot] = 0;
        fprintf(stderr, "piden: controller %d connected: '%s'\n", slot, name);
    }
}

/* ------------------------------------------------------------------------------------------------ remote */

static void cleanup_files(void) {
    if (G.info_path[0]) unlink(G.info_path);
    if (G.frame_path[0]) unlink(G.frame_path);
    if (G.tmp_path[0]) unlink(G.tmp_path);
}

static void on_signal(int sig) {
    cleanup_files();                  /* unlink is async-signal-safe */
    signal(sig, SIG_DFL);
    raise(sig);
}

static void remote_start(const char *game_id) {
    const char *run = getenv("PIDEN_RUN");
    const char *pg = getenv("PG_REMOTE");
    struct stat st;
    char path[256];
    if (run && *run) snprintf(G.dir, sizeof G.dir, "%s", run);
    else if (pg && pg[0] == '1') snprintf(G.dir, sizeof G.dir, "/dev/shm/pg-remote-%u", (unsigned)getuid());
    else return;
    if (mkdir(G.dir, 0700) != 0 && errno != EEXIST) return;
    if (stat(G.dir, &st) != 0 || st.st_uid != getuid() || !S_ISDIR(st.st_mode)) return;
    snprintf(path, sizeof path, "%s/in", G.dir);
    if (mkfifo(path, 0600) != 0 && errno != EEXIST) return;
    G.rfd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (G.rfd < 0) return;
    if (fstat(G.rfd, &st) != 0 || !S_ISFIFO(st.st_mode)) { close(G.rfd); G.rfd = -1; return; }
    char junk[256];
    while (read(G.rfd, junk, sizeof junk) > 0) { }                      /* stale input */
    snprintf(G.info_path, sizeof G.info_path, "%s/info", G.dir);
    snprintf(G.frame_path, sizeof G.frame_path, "%s/frame.bmp", G.dir);
    snprintf(G.tmp_path, sizeof G.tmp_path, "%s/frame.tmp", G.dir);
    FILE *f = fopen(G.info_path, "w");
    if (f) { fprintf(f, "%s\n", game_id); fclose(f); }
    G.frame_w = 320;
    static const int sigs[3] = { SIGTERM, SIGINT, SIGHUP };
    for (int i = 0; i < 3; i++) {                                       /* never take over a handler the host set */
        struct sigaction old, sa;
        if (sigaction(sigs[i], NULL, &old) == 0 && old.sa_handler == SIG_DFL) {
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = on_signal;
            sigemptyset(&sa.sa_mask);
            sigaction(sigs[i], &sa, NULL);
        }
    }
    fprintf(stderr, "piden: remote channel on (%s)\n", G.dir);
}

static const struct { unsigned bit; int btn; } k_held[] = {
    { 1, SDL_CONTROLLER_BUTTON_A }, { 2, SDL_CONTROLLER_BUTTON_B }, { 4, SDL_CONTROLLER_BUTTON_X }, { 8, SDL_CONTROLLER_BUTTON_Y },
    { 16, SDL_CONTROLLER_BUTTON_LEFTSHOULDER }, { 32, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
    { 64, SDL_CONTROLLER_BUTTON_BACK }, { 128, SDL_CONTROLLER_BUTTON_START },
    { 256, SDL_CONTROLLER_BUTTON_DPAD_UP }, { 512, SDL_CONTROLLER_BUTTON_DPAD_DOWN },
    { 1024, SDL_CONTROLLER_BUTTON_DPAD_LEFT }, { 2048, SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
    { 4096, SDL_CONTROLLER_BUTTON_LEFTSTICK }, { 8192, SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    { 16384, SDL_CONTROLLER_BUTTON_GUIDE },
};

/* the physical state of one player's pad (real and virtual): HELD bits and the triggers, 0..255 */
static void raw_player(int p, uint16_t *held, uint8_t *lt, uint8_t *rt) {
    Snap s;
    const Snap *src[2] = { NULL, NULL };
    uint16_t h = 0;
    float l = 0, r = 0;
    if (snap_slot(p, &s)) src[0] = &s;
    if (G.rpad_on[p]) src[1] = &G.rpad[p];
    for (int k = 0; k < 2; k++) {
        if (!src[k]) continue;
        for (size_t i = 0; i < sizeof k_held / sizeof k_held[0]; i++) if (src[k]->btn[k_held[i].btn]) h |= (uint16_t)k_held[i].bit;
        if (src[k]->ax[SDL_CONTROLLER_AXIS_TRIGGERLEFT] > l) l = src[k]->ax[SDL_CONTROLLER_AXIS_TRIGGERLEFT];
        if (src[k]->ax[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] > r) r = src[k]->ax[SDL_CONTROLLER_AXIS_TRIGGERRIGHT];
    }
    *held = h;
    *lt = (uint8_t)lroundf(clampf(l, 0, 1) * 255.0f);
    *rt = (uint8_t)lroundf(clampf(r, 0, 1) * 255.0f);
}

static void remote_line(char *ln) {
    int n = 0;
    if (ln[0] == 'p') {
        float v[6];
        unsigned held = 0;
        if (sscanf(ln + 1, "%d %f %f %f %f %f %f %u", &n, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &held) == 8 &&
            n >= 0 && n < PDB_MAX_PLAYERS) {
            Snap *s = &G.rpad[n];
            memset(s, 0, sizeof *s);
            for (size_t i = 0; i < sizeof k_held / sizeof k_held[0]; i++) if (held & k_held[i].bit) s->btn[k_held[i].btn] = true;
            s->ax[SDL_CONTROLLER_AXIS_LEFTX] = clampf(v[0], -1, 1);
            s->ax[SDL_CONTROLLER_AXIS_LEFTY] = clampf(v[1], -1, 1);
            s->ax[SDL_CONTROLLER_AXIS_RIGHTX] = clampf(v[2], -1, 1);
            s->ax[SDL_CONTROLLER_AXIS_RIGHTY] = clampf(v[3], -1, 1);
            s->ax[SDL_CONTROLLER_AXIS_TRIGGERLEFT] = clampf(v[4], 0, 1);
            s->ax[SDL_CONTROLLER_AXIS_TRIGGERRIGHT] = clampf(v[5], 0, 1);
            G.rpad_on[n] = true;
            latch_update(n);
        }
    } else if (ln[0] == 'P') {
        if (sscanf(ln + 1, "%d", &n) == 1) {
            if (n >= 0 && n < PDB_MAX_PLAYERS) { G.rpad_on[n] = false; memset(&G.rpad[n], 0, sizeof G.rpad[n]); latch_update(n); }
        } else for (int i = 0; i < PDB_MAX_PLAYERS; i++) { G.rpad_on[i] = false; memset(&G.rpad[i], 0, sizeof G.rpad[i]); latch_update(i); }
    } else if (ln[0] == 'q') {
        G.quit_remote = true;
    } else if (ln[0] == 's') {
        int w = 320;
        if (sscanf(ln + 1, "%d", &w) != 1) w = 320;
        SDL_AtomicSet(&G.frame_req, w >= 960 ? 960 : w >= 640 ? 640 : w >= 480 ? 480 : 320);
    }                                                                   /* d / m / u (touch), launch, goto ...: not for games */
}

static void remote_poll(void) {
    if (G.rfd < 0) return;
    for (int guard = 0; guard < 64; guard++) {
        size_t n = G.rbuf_n < sizeof G.rbuf ? G.rbuf_n : 0;             /* anything else is an overlong junk line */
        char *nl;
        while (n > 0 && (nl = memchr(G.rbuf, '\n', n))) {
            size_t used = (size_t)(nl - G.rbuf) + 1;
            *nl = 0;
            remote_line(G.rbuf);
            n -= used;
            memmove(G.rbuf, G.rbuf + used, n);
        }
        if (n >= sizeof G.rbuf) n = 0;
        ssize_t r = read(G.rfd, G.rbuf + n, sizeof G.rbuf - n);
        G.rbuf_n = n;
        if (r <= 0) break;
        G.rbuf_n = n + (size_t)r;
    }
}

bool pdb_remote_active(void) { return G.rfd >= 0; }

int pdb_frame_wanted(void) {
    if (G.rfd < 0) return 0;
    int w = SDL_AtomicSet(&G.frame_req, 0);
    if (w) G.frame_w = w;
    return w;
}

/* ------------------------------------------------------------------------------------------------ render size, fit, preview */

static int env_int_pair(const char *s, int *a, int *b) {
    char *e1;
    long x = strtol(s, &e1, 10);
    if (e1 == s) return 0;
    if (*e1 == 'x' || *e1 == 'X') {
        char *e2;
        long y = strtol(e1 + 1, &e2, 10);
        if (e2 == e1 + 1 || *e2) return 0;
        *a = (int)x; *b = (int)y;
        return 2;
    }
    if (*e1) return 0;
    *a = (int)x;
    return 1;
}

bool pdb_render_size(int sw, int sh, int *w, int *h, bool *nearest) {
    const char *f = getenv("PIDEN_FILTER");
    if (!f || !*f) f = getenv("PG_RENDER_FILTER");
    if (nearest) *nearest = f && (f[0] == 'n' || f[0] == 'N');
    const char *e = getenv("PIDEN_RES");
    if (!e || !*e) e = getenv("PG_RENDER_RES");
    if (!e || !*e || sw < 16 || sh < 16) return false;
    int a = 0, b = 0, rw, rh;
    int k = env_int_pair(e, &a, &b);
    if (k == 2) { rw = a; rh = b; }
    else if (k == 1) { rh = a; rw = (int)(((long)sw * rh / sh + 1) & ~1L); }
    else return false;
    if (rh < 64 || rh > 4096 || rw < 64 || rw > 4096) return false;
    if (rw >= sw && rh >= sh) return false;                             /* not smaller: native */
    if (w) *w = rw;
    if (h) *h = rh;
    return true;
}

void pdb_fit_rect(int w, int h, int sw, int sh, int *x, int *y, int *fw, int *fh) {
    int ow, oh;
    long diff = (long)w * sh - (long)h * sw;
    if (diff < 0) diff = -diff;
    if (w < 1 || h < 1 || diff * 100 <= (long)h * sw) { ow = sw; oh = sh; }      /* same shape within 1%: fill */
    else if ((long)w * sh >= (long)h * sw) { ow = sw; oh = (int)((long)sw * h / w); }
    else { oh = sh; ow = (int)((long)sh * w / h); }
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;
    if (x) *x = (sw - ow) / 2;
    if (y) *y = (sh - oh) / 2;
    if (fw) *fw = ow;
    if (fh) *fh = oh;
}

void pdb_frame_put_rgba(const uint8_t *px, int w, int h, bool bottom_up) {
    if (G.rfd < 0 || !px || w < 16 || h < 16 || w > 8192 || h > 8192) return;
    int ow = G.frame_w ? G.frame_w : 320, oh = ow * 9 / 16, fx, fy, fw, fh;
    size_t stride = ((size_t)ow * 3 + 3) & ~(size_t)3, size = stride * (size_t)oh;
    pdb_fit_rect(w, h, ow, oh, &fx, &fy, &fw, &fh);
    if (G.frame_cap < size) {
        free(G.frame_buf);
        G.frame_buf = (uint8_t *)malloc(size);
        G.frame_cap = G.frame_buf ? size : 0;
        if (!G.frame_buf) return;
    }
    uint8_t *out = G.frame_buf;
    memset(out, 0, size);                                               /* black bars */
    int *x0 = (int *)malloc(sizeof(int) * 2 * (size_t)fw);
    if (!x0) return;
    for (int x = 0; x < fw; x++) {
        int a = (int)((long)x * w / fw), b = (int)((long)(x + 1) * w / fw);
        x0[2 * x] = a; x0[2 * x + 1] = b > a ? b : a + 1;
    }
    for (int y = 0; y < fh; y++) {
        int ya = (int)((long)y * h / fh), yb = (int)((long)(y + 1) * h / fh);
        if (yb <= ya) yb = ya + 1;
        int ys = (yb - ya + 3) / 4;                                     /* at most 4 rows sampled: cheap */
        uint8_t *o = out + (size_t)(oh - 1 - (y + fy)) * stride + (size_t)fx * 3;   /* BMP rows run bottom-up */
        for (int x = 0; x < fw; x++) {
            int xa = x0[2 * x], xb = x0[2 * x + 1], xs = (xb - xa + 3) / 4;
            unsigned r = 0, g = 0, b = 0, cnt = 0;
            for (int sy = ya; sy < yb; sy += ys) {
                int mem = bottom_up ? h - 1 - sy : sy;
                const uint8_t *row = px + (size_t)mem * (size_t)w * 4;
                for (int sx = xa; sx < xb; sx += xs) { const uint8_t *s = row + (size_t)sx * 4; r += s[0]; g += s[1]; b += s[2]; cnt++; }
            }
            o[0] = (uint8_t)(b / cnt); o[1] = (uint8_t)(g / cnt); o[2] = (uint8_t)(r / cnt);
            o += 3;
        }
    }
    free(x0);
    uint8_t hd[54];
    uint32_t total = 54u + (uint32_t)size;
    memset(hd, 0, sizeof hd);
    hd[0] = 'B'; hd[1] = 'M';
    for (int i = 0; i < 4; i++) hd[2 + i] = (uint8_t)(total >> (8 * i));
    hd[10] = 54; hd[14] = 40;
    for (int i = 0; i < 4; i++) { hd[18 + i] = (uint8_t)((uint32_t)ow >> (8 * i)); hd[22 + i] = (uint8_t)((uint32_t)oh >> (8 * i)); hd[34 + i] = (uint8_t)((uint32_t)size >> (8 * i)); }
    hd[26] = 1; hd[28] = 24;
    FILE *f = fopen(G.tmp_path, "wb");
    if (!f) return;
    bool ok = fwrite(hd, 1, 54, f) == 54 && fwrite(out, 1, size, f) == size;
    if (fclose(f) != 0) ok = false;
    if (ok) rename(G.tmp_path, G.frame_path); else unlink(G.tmp_path);
}

/* ------------------------------------------------------------------------------------------------ events, poll, read */

static int find_player(SDL_JoystickID id) {
    for (int i = 0; i < PDB_MAX_PLAYERS; i++) if (G.slot[i] && G.slot_id[i] == id) return i;
    return -1;
}

void pdb_handle_event(const SDL_Event *e) {
    if (!G.inited || !e) return;
    switch (e->type) {
    case SDL_KEYDOWN:
    case SDL_KEYUP:
        if (e->key.repeat || (int)e->key.keysym.scancode >= SDL_NUM_SCANCODES || e->key.keysym.scancode == SDL_SCANCODE_UNKNOWN) break;
        lock_all();
        G.keys[e->key.keysym.scancode] = e->type == SDL_KEYDOWN;
        latch_update(0);
        unlock_all();
        break;
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP:
    case SDL_CONTROLLERAXISMOTION: {
        lock_all();
        int p = find_player(e->type == SDL_CONTROLLERAXISMOTION ? e->caxis.which : e->cbutton.which);
        if (p >= 0) latch_update(p);
        unlock_all();
        break;
    }
    case SDL_JOYDEVICEADDED:
    case SDL_JOYDEVICEREMOVED:
    case SDL_CONTROLLERDEVICEADDED:
    case SDL_CONTROLLERDEVICEREMOVED:
        G.rescan = true;
        break;
    default:
        break;
    }
}

static int event_watch(void *user, SDL_Event *e) { (void)user; pdb_handle_event(e); return 1; }

static bool combo_on(const Snap *s) {
    return ((G.combo & 1) && s->btn[SDL_CONTROLLER_BUTTON_GUIDE]) ||
           ((G.combo & 2) && s->btn[SDL_CONTROLLER_BUTTON_START] && s->btn[SDL_CONTROLLER_BUTTON_BACK]) ||
           ((G.combo & 4) && s->btn[SDL_CONTROLLER_BUTTON_START] && s->btn[SDL_CONTROLLER_BUTTON_LEFTSHOULDER] &&
            s->btn[SDL_CONTROLLER_BUTTON_RIGHTSHOULDER]);
}

void pdb_poll(void) {
    if (!G.inited) return;
    if (SDL_WasInit(SDL_INIT_GAMECONTROLLER)) SDL_GameControllerUpdate();
    Uint32 now = SDL_GetTicks();
    lock_all();
    if (G.rescan || (Sint32)(now - G.next_scan) >= 0) {
        G.rescan = false;
        G.next_scan = now + SCAN_MS;
        pads_scan();
    }
    remote_poll();
    bool held = false;
    Snap s;
    for (int i = 0; i < PDB_MAX_PLAYERS && !held; i++) {
        if (snap_slot(i, &s) && combo_on(&s)) held = true;
        if (G.rpad_on[i] && combo_on(&G.rpad[i])) held = true;
    }
    if (held) {
        if (!G.combo_since) G.combo_since = now ? now : 1;
        if (now - G.combo_since >= G.hold_ms && !G.quit_combo) {
            G.quit_combo = true;
            fprintf(stderr, "piden: leaving (home combo)\n");
        }
    } else G.combo_since = 0;
    unlock_all();
}

void pdb_read(int player, pdb_pad *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!G.inited || player < 0 || player >= PDB_MAX_PLAYERS) return;
    uint16_t held;
    float sx, sy, rx, ry;
    lock_all();
    out->connected = eval_player(player, &held, &sx, &sy, &rx, &ry);
    /* A press that began and ended between two reads is shown for one read; a release and a new press
     * inside one frame show as a release for one read and then the press (so timed moves still work). */
    uint16_t again = (uint16_t)(G.latch[player] & G.prev_out[player] & ~G.redo[player]);
    uint16_t shown = (uint16_t)((held | G.latch[player] | G.redo[player]) & ~again);
    G.redo[player] = again;
    G.latch[player] = 0;
    G.prev_out[player] = shown;
    G.evprev[player] = held;
    float dz = (float)B.deadzone / 100.0f;
    int8_t a, b, c, d;
    pdb_stick_shape(sx, sy, dz, &a, &b);
    pdb_stick_shape(rx, ry, dz, &c, &d);
    raw_player(player, &out->held, &out->lt, &out->rt);
    unlock_all();
    out->buttons = shown;
    out->stick_x = a; out->stick_y = b;
    out->ext_x = c; out->ext_y = d;
}

int pdb_num_players(void) {
    int n = 1;
    if (!G.inited) return n;
    lock_all();
    for (int i = 0; i < PDB_MAX_PLAYERS; i++) if (G.slot[i] || G.rpad_on[i]) n = i + 1;
    unlock_all();
    return n;
}

void pdb_free_right_stick(bool on) { G.free_rs = on; }
void pdb_use_keyboard(bool on) { G.no_kbd = !on; }

void pdb_rumble(int player, float strength, int ms) {
    if (!G.inited || player < 0 || player >= PDB_MAX_PLAYERS) return;
    Uint16 s = (Uint16)(clampf(strength, 0.0f, 1.0f) * 65535.0f);
    lock_all();
    if (G.slot[player]) SDL_GameControllerRumble(G.slot[player], s, s, ms < 0 ? 0 : (Uint32)ms);
    unlock_all();
}

bool pdb_should_quit(void) { return G.quit_remote || G.quit_combo; }

/* ------------------------------------------------------------------------------------------------ init / shutdown */

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(262145);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, 262144, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}

static int load_bindings(void) {
    int bad = 0;
    memset(&B, 0, sizeof B);
    B.deadzone = 12;
    parse_ini(k_defaults, "default");
    const char *gpath = getenv("PIDEN_GAME_BINDINGS");
    if (gpath && *gpath) {
        char *gtext = read_file(gpath);
        if (gtext) { bad += parse_ini(gtext, "default"); free(gtext); }
    }
    const char *path = getenv("PIDEN_BINDINGS");
    if (path && *path) {
        char *text = read_file(path);
        if (text) {
            bad += parse_ini(text, "default");
            if (G.game_id[0]) bad += parse_ini(text, G.game_id);
            free(text);
        }
    }
    return bad;
}

const char *pdb_default_bindings(void) { return k_defaults; }

int pdb_reload_bindings(void) {
    if (!G.mx) return 0;
    lock_all();
    int bad = load_bindings();
    unlock_all();
    if (bad) fprintf(stderr, "piden: %d line(s) of the bindings file were ignored\n", bad);
    return bad;
}

static unsigned parse_combo(const char *s) {
    unsigned m = 0;
    char buf[128], *tok, *save = NULL;
    snprintf(buf, sizeof buf, "%s", s);
    for (tok = strtok_r(buf, ", \t", &save); tok; tok = strtok_r(NULL, ", \t", &save)) {
        if (!strcasecmp(tok, "guide")) m |= 1;
        else if (!strcasecmp(tok, "start+back")) m |= 2;
        else if (!strcasecmp(tok, "l+r+start")) m |= 4;
    }
    return m;
}

int pdb_init(const char *game_id) {
    if (G.inited) return 0;
    G.mx = SDL_CreateMutex();
    snprintf(G.game_id, sizeof G.game_id, "%s", game_id && *game_id ? game_id : "game");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    int rc = 0;
    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER)) {
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
            fprintf(stderr, "piden: SDL controller init failed: %s\n", SDL_GetError());
            rc = -1;
        } else G.we_started_gc = true;
    }
    const char *mp = getenv("SDL_GAMECONTROLLERCONFIG_FILE");
    if (rc == 0 && mp && *mp) SDL_GameControllerAddMappingsFromFile(mp);
    int bad = load_bindings();
    if (bad) fprintf(stderr, "piden: %d line(s) of the bindings file were ignored\n", bad);
    G.hold_ms = HOME_HOLD_DEF;
    const char *hv = getenv("PIDEN_HOME_HOLD_MS");
    if (hv && *hv) { long v = strtol(hv, NULL, 10); if (v >= 200 && v <= 10000) G.hold_ms = (Uint32)v; }
    const char *hc = getenv("PIDEN_HOME_COMBO");
    G.combo = hc && *hc ? parse_combo(hc) : 0;
    if (!G.combo) G.combo = 3;                                          /* guide, start+back */
    G.inited = true;
    if (rc == 0) {
        SDL_AddEventWatch(event_watch, NULL);
        lock_all();
        pads_scan();
        G.next_scan = SDL_GetTicks() + SCAN_MS;
        unlock_all();
    }
    remote_start(G.game_id);
    if (!G.atexit_set) { G.atexit_set = true; atexit(pdb_shutdown); }
    return rc;
}

void pdb_shutdown(void) {
    if (!G.inited) return;
    G.inited = false;
    SDL_DelEventWatch(event_watch, NULL);
    cleanup_files();
    G.info_path[0] = G.frame_path[0] = G.tmp_path[0] = 0;
    if (G.rfd >= 0) { close(G.rfd); G.rfd = -1; }
    if (SDL_WasInit(SDL_INIT_JOYSTICK))
        for (int i = 0; i < PDB_MAX_PLAYERS; i++) if (G.slot[i]) SDL_GameControllerClose(G.slot[i]);
    memset(G.slot, 0, sizeof G.slot);
    if (G.we_started_gc && SDL_WasInit(SDL_INIT_GAMECONTROLLER)) SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    G.we_started_gc = false;
    free(G.frame_buf); G.frame_buf = NULL; G.frame_cap = 0;
    if (G.mx) { SDL_DestroyMutex(G.mx); G.mx = NULL; }
    G.quit_remote = G.quit_combo = false;
    memset(G.keys, 0, sizeof G.keys);
    memset(G.rpad_on, 0, sizeof G.rpad_on);
    memset(G.latch, 0, sizeof G.latch);
    memset(G.prev_out, 0, sizeof G.prev_out);
    memset(G.redo, 0, sizeof G.redo);
    memset(G.evprev, 0, sizeof G.evprev);
    G.n_rejected = 0;
    G.combo_since = 0;
    G.rbuf_n = 0;
}

size_t pdb_pad_size(void) { return sizeof(pdb_pad); }
