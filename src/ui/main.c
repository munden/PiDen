/* PiDen UI: entry point, event loop, SDL life cycle. */
#include "app.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int64_t g_now;
int g_dt = 16;
Uint32 g_ev_remote, g_ev_signal;

static int g_dirty = 1, g_anim;
static int64_t g_wake = INT64_MAX;
static int quit_flag, exit_code;
static char launch_pending[64];
static char shot_path[600];
static int shot_w, shot_ready;
static int opt_win_w, opt_win_h;
static Screen *home_screen;

void ui_dirty(void) { g_dirty = 1; }
void ui_anim(void) { g_anim = 1; }
void wake_in(int ms) {
    int64_t t = now_ms() + (ms < 1 ? 1 : ms);
    if (t < g_wake) g_wake = t;
}
float ease_to(float cur, float target, float rate) {
    float d = target - cur;
    if (fabsf(d) < 0.4f) return target;
    ui_anim();
    return cur + d * (1.0f - expf(-rate * (float)g_dt / 1000.0f));
}
void app_request_quit(void) { quit_flag = 1; }
void app_set_exit_code(int c) { exit_code = c; }
void take_shot_request(const char *path, int w) {
    scpy(shot_path, sizeof shot_path, path);
    shot_w = w;
    shot_ready = 0;
    ui_dirty();
}
int shot_pending(void) { return shot_path[0] != 0; }

void launch_request(const char *id) {
    scpy(launch_pending, sizeof launch_pending, id);
    ui_dirty();
}

void goto_home(void) {
    dlg_close_all();
    screen_pop_to_root();
    ui_dirty();
}

void goto_settings(void) {
    goto_home();
    screen_push(settings_new());
}

void reload_all(void) {
    games_reload();
    if (home_screen) home_reload(home_screen);
    /* open screens (game page, mods, picture size, ...) re-read their data and keep their selection */
    for (int i = 0; i < screen_depth(); i++) {
        Screen *s = screen_at(i);
        if (s && s->on_reload) s->on_reload(s);
    }
    status_poll_now();
    ui_dirty();
}

/* ------------------------------------------------------------ SDL life cycle */
int app_sdl_up(void) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "piden-ui: SDL_Init: %s\n", SDL_GetError());
        return -1;
    }
    g_ev_remote = SDL_RegisterEvents(2);
    g_ev_signal = g_ev_remote + 1;
    if (gfx_init(opt_win_w, opt_win_h) != 0) { gfx_shutdown(); SDL_Quit(); return -1; }
    pads_init();
    g_dirty = 1;
    return 0;
}

void app_sdl_down(void) {
    games_free_textures();
    pads_shutdown();
    gfx_shutdown();
    SDL_Quit();
}

/* ------------------------------------------------------------------ frame */
static void draw_frame(void) {
    SDL_Renderer *r = gfx_ren();
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    draw_background();
    draw_topbar();
    screen_draw();
    toast_update_draw(1);
    dlg_draw();
    if (shot_path[0]) {
        char p[600];
        scpy(p, sizeof p, shot_path);
        if (gfx_save_bmp(p, shot_w) != 0) fprintf(stderr, "piden-ui: cannot write %s\n", p);
        shot_path[0] = 0;
        shot_ready = 1;
    }
    SDL_RenderPresent(r);
}

int shot_done_take(void) {
    int r = shot_ready;
    shot_ready = 0;
    return r;
}

static void handle_event(const SDL_Event *e) {
    if (e->type == SDL_QUIT) { quit_flag = 1; return; }
    if (e->type == g_ev_remote && e->user.code == 1) {
        char *line = e->user.data1;
        if (line) { remote_handle_line(line); free(line); }
        return;
    }
    if (e->type == g_ev_signal) {
        if (g_sig_term) quit_flag = 1;
        if (g_sig_usr1) { g_sig_usr1 = 0; goto_home(); }
        return;
    }
    if (e->type == SDL_WINDOWEVENT) { ui_dirty(); return; }
    if (e->type == SDL_JOYAXISMOTION || e->type == SDL_JOYBUTTONDOWN || e->type == SDL_JOYBUTTONUP ||
        e->type == SDL_JOYHATMOTION || e->type == SDL_CONTROLLERAXISMOTION) ui_dirty();
    input_event(e);
}

static int usage(const char *a0) {
    printf("usage: %s [--windowed WxH] [--script FILE]\n", a0);
    return 0;
}

int main(int argc, char **argv) {
    const char *script = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--windowed") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &opt_win_w, &opt_win_h) != 2 || opt_win_w < 320 || opt_win_h < 240) {
                fprintf(stderr, "bad --windowed size\n");
                return 2;
            }
        } else if (!strcmp(argv[i], "--script") && i + 1 < argc) script = argv[++i];
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) return usage(argv[0]);
        else { fprintf(stderr, "unknown argument: %s\n", argv[i]); return 2; }
    }
    env_init();
    signals_install();
    g_now = now_ms();
    if (remote_prepare() != 0) fprintf(stderr, "piden-ui: cannot prepare %s\n", g_run);
    if (app_sdl_up() != 0) return 1;
    write_ui_pid();
    write_state("menu\n");
    combo_reload();
    games_reload();
    home_screen = home_new();
    screen_set_root(home_screen);
    remote_start();
    status_poll_now();
    if (script && script_load(script) != 0) { quit_flag = 1; exit_code = 2; }

    int prev_anim = 0;
    int last_min = -1;
    int64_t last = now_ms();
    while (!quit_flag) {
        if (launch_pending[0]) {
            char id[64];
            scpy(id, sizeof id, launch_pending);
            launch_pending[0] = 0;
            launch_start(id);
            last = now_ms();
            continue;
        }
        SDL_Event e;
        int have;
        int64_t now = now_ms();
        if (g_dirty || g_anim) have = SDL_PollEvent(&e);
        else {
            int64_t to = g_wake == INT64_MAX ? 30000 : g_wake - now;
            if (to < 1) to = 1;
            if (to > 30000) to = 30000;
            have = SDL_WaitEventTimeout(&e, (int)to);
        }
        g_now = now_ms();
        g_dt = (int)(g_now - last);
        if (g_dt > 100) g_dt = 100;
        if (g_dt < 1) g_dt = 1;
        last = g_now;
        while (have) {
            handle_event(&e);
            have = SDL_PollEvent(&e);
        }
        prev_anim = g_anim;
        g_anim = 0;
        g_wake = INT64_MAX;

        input_tick();
        dlg_update();
        screen_update();
        status_update();
        toast_update_draw(0);
        script_tick();
        if (quit_flag) break;
        {
            time_t tt = time(NULL);
            struct tm tmv;
            localtime_r(&tt, &tmv);
            if (tmv.tm_min != last_min) { last_min = tmv.tm_min; ui_dirty(); }
            wake_in((60 - tmv.tm_sec) * 1000 + 50);
        }
        if (launch_pending[0]) continue;
        if (g_dirty || prev_anim || shot_pending()) {
            g_dirty = 0;
            draw_frame();
        }
    }
    remote_stop();
    remote_cleanup();
    dlg_close_all();
    screen_set_root(NULL);
    games_free_textures();
    pads_shutdown();
    gfx_shutdown();
    SDL_Quit();
    return exit_code;
}
