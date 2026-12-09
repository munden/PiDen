/* PiDen UI: --script FILE test driver. One command per line, `#` comments, $VAR expanded in arguments.
 *
 *   wait MS                     key NAME (up down left right enter esc backspace tab space or an SDL key name)
 *   pad NAME (a b x y lb rb start back up down left right guide)      text STRING
 *   shot FILE                   save the next frame as BMP            fifo LINE   write a line to PIDEN_RUN/in
 *   waitfile FILE SUBSTR [MS]   block until FILE contains SUBSTR      sh COMMAND  run a shell command
 *   expect TITLE-SUBSTRING      fail unless the top screen's title contains it
 *   vjoy attach|button N 0|1|axis N VALUE|hat N     virtual joystick (SDL_JoystickAttachVirtual)
 *   quit [CODE]
 */
#include "app.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MAXLINES 2000
static char *lines[MAXLINES];
static int nlines, cur;
static int64_t wait_until;
static int blocked_shot;
static struct { char file[600], sub[200]; int64_t deadline; int on; } wf;
static int vjoy_idx = -1;

static void expand(const char *in, char *out, size_t n) {
    size_t o = 0;
    for (const char *p = in; *p && o + 1 < n;) {
        if (*p == '$') {
            const char *s = p + 1;
            int brace = *s == '{';
            if (brace) s++;
            char name[64];
            size_t k = 0;
            while ((isalnum((unsigned char)*s) || *s == '_') && k < sizeof name - 1) name[k++] = *s++;
            name[k] = 0;
            if (brace && *s == '}') s++;
            const char *v = k ? getenv(name) : NULL;
            if (v) { while (*v && o + 1 < n) out[o++] = *v++; p = s; continue; }
        }
        out[o++] = *p++;
    }
    out[o] = 0;
}

int script_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "piden-ui: cannot open script %s\n", path); return -1; }
    char buf[1024];
    while (nlines < MAXLINES && fgets(buf, sizeof buf, f)) {
        char *t = str_trim(buf);
        if (!*t || *t == '#') continue;
        lines[nlines++] = strdup(t);
    }
    fclose(f);
    return 0;
}

static void fail(const char *msg, const char *line) {
    fprintf(stderr, "piden-ui script: %s: %s\n", msg, line);
    app_set_exit_code(3);
    app_request_quit();
}

static SDL_Keycode key_from(const char *n) {
    if (!strcasecmp(n, "enter")) return SDLK_RETURN;
    if (!strcasecmp(n, "esc")) return SDLK_ESCAPE;
    SDL_Keycode k = SDL_GetKeyFromName(n);
    return k;
}

static void push_key(SDL_Keycode k) {
    for (int down = 1; down >= 0; down--) {
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
        e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
        e.key.keysym.sym = k;
        SDL_PushEvent(&e);
    }
}

static int cbutton_from(const char *n) {
    static const struct { const char *n; int b; } t[] = {
        {"a", SDL_CONTROLLER_BUTTON_A}, {"b", SDL_CONTROLLER_BUTTON_B}, {"x", SDL_CONTROLLER_BUTTON_X}, {"y", SDL_CONTROLLER_BUTTON_Y},
        {"lb", SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {"rb", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
        {"start", SDL_CONTROLLER_BUTTON_START}, {"back", SDL_CONTROLLER_BUTTON_BACK}, {"guide", SDL_CONTROLLER_BUTTON_GUIDE},
        {"up", SDL_CONTROLLER_BUTTON_DPAD_UP}, {"down", SDL_CONTROLLER_BUTTON_DPAD_DOWN},
        {"left", SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {"right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcasecmp(n, t[i].n)) return t[i].b;
    return -1;
}

static SDL_Joystick *vjoy(void) {
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_JoystickIsVirtual(i)) return SDL_JoystickFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
    return NULL;
}

static void run_line(const char *raw) {
    char line[1100];
    expand(raw, line, sizeof line);
    char *arg = strchr(line, ' ');
    if (arg) { *arg++ = 0; arg = str_trim(arg); } else arg = line + strlen(line);
    if (!strcmp(line, "wait")) wait_until = g_now + atoi(arg);
    else if (!strcmp(line, "key")) {
        int cnt = 1;
        char *sp = strchr(arg, ' ');
        if (sp) { *sp = 0; cnt = atoi(sp + 1); }
        SDL_Keycode k = key_from(arg);
        if (k == SDLK_UNKNOWN) fail("unknown key", raw); else for (int i = 0; i < cnt; i++) push_key(k);
    } else if (!strcmp(line, "pad")) {
        int cnt = 1;
        char *sp = strchr(arg, ' ');
        if (sp) { *sp = 0; cnt = atoi(sp + 1); }
        int b = cbutton_from(arg);
        if (b < 0) { fail("unknown pad button", raw); return; }
        for (int n = 0; n < cnt * 2; n++) {
            int down = !(n & 1);
            SDL_Event e;
            memset(&e, 0, sizeof e);
            e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
            e.cbutton.which = -1;
            e.cbutton.button = (Uint8)b;
            e.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
            SDL_PushEvent(&e);
        }
    } else if (!strcmp(line, "text")) {
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = SDL_TEXTINPUT;
        scpy(e.text.text, sizeof e.text.text, arg);
        SDL_PushEvent(&e);
    } else if (!strcmp(line, "shot")) {
        take_shot_request(arg, 0);
        blocked_shot = 1;
    } else if (!strcmp(line, "fifo")) {
        char p[700];
        path_join(p, sizeof p, g_run, "in");
        int fd = open(p, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { fail("cannot open fifo", raw); return; }
        char b[600];
        snprintf(b, sizeof b, "%s\n", arg);
        if (write(fd, b, strlen(b)) < 0) { }
        close(fd);
    } else if (!strcmp(line, "waitfile")) {
        char *sub = strchr(arg, ' ');
        if (!sub) { fail("waitfile needs FILE SUBSTR", raw); return; }
        *sub++ = 0;
        char *tm = strrchr(sub, ' ');
        int ms = 15000;
        if (tm && atoi(tm + 1) > 0) { ms = atoi(tm + 1); *tm = 0; }
        scpy(wf.file, sizeof wf.file, arg);
        scpy(wf.sub, sizeof wf.sub, str_trim(sub));
        wf.deadline = g_now + ms;
        wf.on = 1;
    } else if (!strcmp(line, "sh")) {
        if (system(arg) != 0) { /* not fatal: scripts check results with waitfile/expect */ }
    } else if (!strcmp(line, "expect")) {
        Screen *s = screen_top();
        if (!s || !strstr(s->title, arg)) {
            char m[300];
            snprintf(m, sizeof m, "expected a screen titled '%s' but the top screen is '%s'", arg, s ? s->title : "(none)");
            fail(m, raw);
        }
    } else if (!strcmp(line, "vjoy")) {
        if (!strncmp(arg, "attach", 6)) {
            vjoy_idx = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 16, 1);
            if (vjoy_idx < 0) fail("virtual joystick unavailable", raw);
        } else {
            SDL_Joystick *j = vjoy();
            int a = 0, b = 0;
            if (!j) { fail("no virtual joystick", raw); return; }
            if (sscanf(arg, "button %d %d", &a, &b) == 2) SDL_JoystickSetVirtualButton(j, a, (Uint8)b);
            else if (sscanf(arg, "axis %d %d", &a, &b) == 2) SDL_JoystickSetVirtualAxis(j, a, (Sint16)b);
            else if (sscanf(arg, "hat %d", &a) == 1) SDL_JoystickSetVirtualHat(j, 0, (Uint8)a);
            else fail("bad vjoy command", raw);
        }
    } else if (!strcmp(line, "quit")) {
        if (*arg) app_set_exit_code(atoi(arg));
        app_request_quit();
    } else fail("unknown command", raw);
}

void script_tick(void) {
    if (cur > nlines || nlines == 0) return;
    for (;;) {
        if (blocked_shot) {
            if (!shot_done_take()) { ui_dirty(); return; }
            blocked_shot = 0;
        }
        if (wf.on) {
            FILE *f = fopen(wf.file, "r");
            char buf[4096] = "";
            if (f) { size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f); }
            if (strstr(buf, wf.sub)) wf.on = 0;
            else if (g_now > wf.deadline) {
                char m[1500];
                snprintf(m, sizeof m, "timeout waiting for '%s' in %s (has: %.200s)", wf.sub, wf.file, buf);
                wf.on = 0;
                fail(m, "waitfile");
                return;
            } else { wake_in(30); return; }
        }
        if (g_now < wait_until) { wake_in((int)(wait_until - g_now)); return; }
        if (cur >= nlines) { cur = nlines + 1; app_request_quit(); return; }
        const char *l = lines[cur++];
        run_line(l);
        ui_dirty();
        wake_in(1); /* give the loop one turn so injected events are handled before the next line */
        return;
    }
}
