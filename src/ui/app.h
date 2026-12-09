/* PiDen UI: shared declarations. */
#ifndef APP_H
#define APP_H

#include <SDL.h>
#include <SDL_ttf.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define UI_W 1280
#define TOPBAR_H 84
#define HINT_H 72
extern int UI_H; /* 720 on 16:9; taller on 16:10 / 4:3 (width stays 1280) */

typedef struct { Uint8 r, g, b, a; } Col;
#define RGBA(r, g, b, a) ((Col){(r), (g), (b), (a)})
#define C_BG0 RGBA(12, 15, 22, 255)
#define C_BG1 RGBA(22, 29, 43, 255)
#define C_PANEL RGBA(31, 38, 54, 255)
#define C_PANEL2 RGBA(45, 55, 76, 255)
#define C_LINE RGBA(62, 73, 96, 255)
#define C_TEXT RGBA(238, 242, 249, 255)
#define C_DIM RGBA(148, 158, 178, 255)
#define C_FAINT RGBA(94, 104, 124, 255)
#define C_ACCENT RGBA(255, 179, 71, 255)
#define C_ACCENT_D RGBA(92, 62, 22, 255)
#define C_WARN RGBA(255, 190, 70, 255)
#define C_DANGER RGBA(255, 98, 98, 255)
#define C_BLACK RGBA(0, 0, 0, 255)

/* ---------------------------------------------------------------- util */
int64_t now_ms(void);
void scpy(char *d, size_t n, const char *s);
void scat(char *d, size_t n, const char *s);
#define SCPY(d, s) scpy((d), sizeof(d), (s))
#define SCAT(d, s) scat((d), sizeof(d), (s))
int path_join(char *d, size_t n, const char *a, const char *b);
char *str_trim(char *s);
void str_tail_lines(const char *text, int n, char *out, size_t outsz);

extern char g_home[512], g_data[512], g_config[512], g_run[512], g_ctl[512];
extern int g_fake;
void env_init(void);

/* ----------------------------------------------------------------- gfx */
enum { F_TINY, F_SMALL, F_BODY, F_BODYB, F_MED, F_MEDB, F_LARGE, F_HUGE, F_GIANT, F_COUNT };
enum { AL_LEFT, AL_CENTER, AL_RIGHT };
int gfx_init(int win_w, int win_h); /* win_w == 0: fullscreen desktop */
void gfx_shutdown(void);
SDL_Renderer *gfx_ren(void);
SDL_Window *gfx_win(void);
void gfx_set_alpha(int a); /* global multiplier 0..255 */
void gfx_set_offset(int dx, int dy);
void gfx_fill(int x, int y, int w, int h, Col c);
void gfx_rrect(int x, int y, int w, int h, int r, Col c);
void gfx_circle(int cx, int cy, int r, Col c);
void gfx_gradient(int x, int y, int w, int h, Col top, Col bot);
void gfx_line(int x1, int y1, int x2, int y2, Col c);
void gfx_clip(int x, int y, int w, int h);
void gfx_clip_off(void);
int gfx_text(int font, const char *s, int x, int y, Col c, int align, int maxw);
int gfx_text_w(int font, const char *s);
int gfx_text_h(int font);
int gfx_wrap(int font, const char *s, int x, int y, int w, Col c);
int gfx_wrap_h(int font, const char *s, int w);
SDL_Texture *gfx_load_tex(const char *path, int *w, int *h);
void gfx_tex(SDL_Texture *t, int x, int y, int w, int h, int alpha);
int gfx_icon(const char *name, int x, int y, int size, Col c);
void gfx_icon_free(void);
void gfx_spinner(int cx, int cy, int r, Col c);
int gfx_save_bmp(const char *path, int out_w); /* current render target contents */
void gfx_text_cache_stats(int *used, int *cap);

/* ----------------------------------------------------------------- ctl */
typedef struct { char *f[10]; int n; } Row;
typedef struct { char *buf; Row *r; int n; } Tsv;
void tsv_parse(Tsv *t, const char *text);
void tsv_free(Tsv *t);
const char *rf(const Row *r, int i); /* field or "" */

typedef struct Job Job;
Job *job_start(const char *stdin_data, const char *const *args); /* args: after pidenctl, NULL-terminated */
Job *job_startl(const char *stdin_data, ...);                    /* NULL-terminated varargs */
void job_pump(Job *j);
int job_done(const Job *j);
int job_status(const Job *j); /* exit code, 128+sig, or -1 */
const char *job_out(const Job *j);
const char *job_err(const Job *j);
void job_free(Job *j); /* kills when still running */
int ctl(Tsv *out, char *err, size_t errsz, ...); /* synchronous; 0 ok; NULL-terminated args */
int ctl_text(char *out, size_t outsz, char *err, size_t errsz, ...); /* first line of stdout */
void last_line(const char *text, char *out, size_t n);
int ctl_available(void);

/* ------------------------------------------------------------- widgets */
enum { B_NONE, B_UP, B_DOWN, B_LEFT, B_RIGHT, B_A, B_B, B_X, B_Y, B_LB, B_RB, B_START, B_BACK, B_GUIDE, B_COUNT };
enum { LK_ACTION, LK_TOGGLE, LK_RADIO, LK_VALUE, LK_HEADER, LK_INFO, LK_NET };
typedef struct {
    char label[96], value[112], desc[256];
    int kind, enabled, on, id, num, flags;
} LItem;
typedef struct {
    LItem *it;
    int n, cap, sel, placed, hide_sel;
    float scroll;
    int rowh;
} List;
LItem *list_add(List *l, int kind, const char *label, const char *value);
void list_clear(List *l);
void list_free(List *l);
int list_press(List *l, int btn);
void list_draw(List *l, int x, int y, int w, int h);
void list_select(List *l, int idx);
int list_first_selectable(const List *l);
void list_select_on(List *l);

typedef struct Screen Screen;
struct Screen {
    char title[96];
    char hints[160]; /* "A Select,B Back" */
    List list;
    int has_list, no_title;
    int lx, ly, lw, lh;
    void (*on_select)(Screen *, int idx);
    int (*on_press)(Screen *, int btn, int sym); /* return 1 when consumed */
    void (*on_update)(Screen *);
    void (*on_draw)(Screen *);
    void (*on_resume)(Screen *);
    void (*on_destroy)(Screen *);
    void (*on_reload)(Screen *); /* the game list or settings changed behind our back: re-read, keep selection */
    void *priv;
};
Screen *screen_new(const char *title, const char *hints, int has_list);
void screen_push(Screen *s);
void screen_pop(void);
void screen_pop_to_root(void);
Screen *screen_top(void);
int screen_depth(void);
Screen *screen_at(int i);
int gfx_rich(int font, int x, int y, int w, const char *const *txt, const Col *col, int n, int draw);
void screen_press(int btn, int sym);
void screen_update(void);
void screen_draw(void);
void screen_set_root(Screen *s);
void screen_title_draw(Screen *s);

void toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void toast_update_draw(int draw);

/* dialogs (one at a time) */
int dlg_active(void);
void dlg_close_all(void);
void dlg_choice(const char *title, const char *msg, const char *const *opts, int n, int def,
                void (*cb)(void *, int), void *ctx);
void dlg_confirm(const char *title, const char *msg, const char *yes, int danger, void (*cb)(void *, int), void *ctx);
void dlg_message(const char *title, const char *msg);
void dlg_big(const char *title, const char *big, const char *msg);
enum { KB_PASSWORD = 1, KB_NUMERIC = 2 };
void dlg_keyboard(const char *title, const char *initial, int maxlen, int flags, void (*cb)(void *, const char *), void *ctx);
void dlg_busy(const char *title, const char *const *args, const char *stdin_data, int cancelable, void (*cb)(void *, int, const char *, const char *), void *ctx);
void dlg_press(int btn, int sym);
void dlg_text_input(const char *utf8);
void dlg_update(void);
void dlg_draw(void);

void draw_background(void);
void draw_topbar(void);
void draw_hints(const char *hints);

/* ----------------------------------------------------------------- app */
extern int64_t g_now;
extern int g_dt;
void ui_dirty(void);
void ui_anim(void);
void wake_in(int ms);
float ease_to(float cur, float target, float rate); /* sets ui_anim when not settled */
void launch_request(const char *id);
void goto_home(void);
void goto_settings(void);
void reload_all(void);
void combo_reload(void);
void app_request_quit(void);
void app_set_exit_code(int c);
int app_sdl_up(void);
void app_sdl_down(void);
int shot_pending(void);
int shot_done_take(void);
int remote_prepare(void);
void remote_cleanup(void);
void write_ui_pid(void);
void launch_start(const char *id);
int script_load(const char *path);
void script_tick(void);
void take_shot_request(const char *path, int w);

/* status polled for the top bar */
typedef struct {
    char wifi_state[24], ssid[64], ip[48];
    int signal, bt_powered, valid;
} NetState;
extern NetState g_net;
void status_poll_now(void);
void status_update(void);

/* input */
typedef int (*RawHook)(const SDL_Event *e, void *ctx);
void input_set_raw_hook(RawHook h, void *ctx);
void pads_init(void);
void pads_shutdown(void);
int pads_count(void);
void pads_rescan(void);
SDL_Joystick *pad_joystick_n(int n);
SDL_GameController *pad_controller_n(int n);
void input_event(const SDL_Event *e);
void input_tick(void);
void input_release_all(void);
void vpad_update(int n, const float ax[6], int held);
void vpad_gone(int n);
int btn_from_name(const char *name);

/* ------------------------------------------------------------- screens */
typedef enum { ST_READY, ST_NEED_ROM, ST_NEED_BUILD, ST_UNSUPPORTED } GStatus;
typedef struct {
    char id[48], name[96], detail[256];
    int status, order;
    SDL_Texture *cover;
    int cover_tried;
} Game;
extern Game *g_games;
extern int g_ngames;
extern char g_games_err[512];
int games_reload(void);
const char *web_url(void);
void games_free_textures(void);
const char *status_label(int st);

Screen *home_new(void);
void home_reload(Screen *home);
Screen *settings_new(void);
Screen *wifi_screen_new(void);
Screen *bt_screen_new(void);
Screen *bt_known_screen_new(void);
Screen *bt_types_screen_new(void);
Screen *bt_guide_screen_new(int g);
Screen *bt_scan_screen_new(int g);
Screen *controllers_screen_new(void);
Screen *tester_screen_new(void);
Screen *mapper_screen_new(void);
Screen *combo_screen_new(void);
Screen *bindings_screen_new(const char *scope, const char *title);
Screen *remote_screen_new(void);
Screen *update_screen_new(void);
Screen *perf_screen_new(void);
Screen *system_screen_new(void);
void gamepage_open(int game_index);
int draw_badge(int x, int y, int status, int font, int align);
Screen *res_screen_new(const char *id, const char *name);
Screen *mods_screen_new(const char *id, const char *name);
Screen *about_screen_new(const char *id);
int gamepage_is_top(const char *id);

/* launching */
int launch_game(const char *id); /* returns 0 on normal return; blocks while the game runs */
void launch_after_return(void);
extern char g_launch_log_tail[2048];
void write_state(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* remote channel */
int remote_start(void);
void remote_stop(void);
void remote_info(const char *s);
void remote_handle_line(const char *line);
extern Uint32 g_ev_remote, g_ev_signal;
extern volatile sig_atomic_t g_sig_usr1, g_sig_term;
void signals_install(void);
int signal_pipe_fd(void);

#endif
