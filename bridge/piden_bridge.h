/* piden_bridge.h - what a native N64 game port links to behave like a PiDen game.
 *
 * One C99 file (piden_bridge.c), SDL2 only, Linux. No GL calls: it works with any renderer.
 * The optional GLES 2.0 render-scaling helper lives in piden_scale_gles2.c/.h.
 * Contract: docs/ARCHITECTURE.md ("Bindings", "Remote channel", "Render sizes", "Environment").
 *
 * Typical use in a port:
 *     pdb_init("mygame");                      once, after SDL_Init (or before: it starts what it needs)
 *     every frame:  pdb_poll();  if (pdb_should_quit()) save_and_exit();
 *                   pdb_read(0, &pad);         for each player you support
 *     at the end:   pdb_shutdown();            (also runs at exit)
 *
 * Threads: pdb_poll, pdb_read, pdb_handle_event and the SDL event watch the bridge installs may run on
 * different threads; the state they share is behind one mutex. pdb_frame_* belong to the render thread.
 */
#ifndef PIDEN_BRIDGE_H
#define PIDEN_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__has_include)
#  if __has_include(<SDL2/SDL.h>)
#    include <SDL2/SDL.h>
#  else
#    include <SDL.h>
#  endif
#else
#  include <SDL.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Standard N64 controller bit layout. */
enum {
    PDB_A       = 0x8000, PDB_B       = 0x4000, PDB_Z      = 0x2000, PDB_START   = 0x1000,
    PDB_DUP     = 0x0800, PDB_DDOWN   = 0x0400, PDB_DLEFT  = 0x0200, PDB_DRIGHT  = 0x0100,
    PDB_L       = 0x0020, PDB_R       = 0x0010,
    PDB_CUP     = 0x0008, PDB_CDOWN   = 0x0004, PDB_CLEFT  = 0x0002, PDB_CRIGHT  = 0x0001
};

#define PDB_MAX_PLAYERS 4
#define PDB_STICK_MAX   80      /* the stick runs -80..80 on its axes, about +-70 on each diagonal */

typedef struct pdb_pad {
    uint16_t buttons;           /* PDB_* bits (presses shorter than one frame are kept until the next read) */
    int8_t   stick_x, stick_y;  /* -80..80, +y = up, radial dead zone applied, octagonal gate */
    bool     connected;         /* a pad, the keyboard (player 0) or the web remote is feeding this player */
    /* Extension: the physical right stick, -80..80 (+y up), dead zone applied, regardless of bindings.
     * For ports that want an analog camera. See pdb_free_right_stick(). */
    int8_t   ext_x, ext_y;
    /* Extension (appended; older callers ignore it): the physical pad, regardless of bindings. `held` uses the
     * remote channel's HELD bits (A=1 B=2 X=4 Y=8 LB=16 RB=32 BACK=64 START=128 UP=256 DOWN=512 LEFT=1024
     * RIGHT=2048 LSTICK=4096 RSTICK=8192 GUIDE=16384) for the real pad and the web remote's virtual pad of this
     * player (not the keyboard); `lt`/`rt` are the analog triggers 0..255 (the larger of the sources). For ports
     * with actions an N64 pad does not have (weapon cycling, an options overlay). Not latched: a press shorter
     * than a frame can be missed here. */
    uint16_t held;
    uint8_t  lt, rt;
} pdb_pad;

/* sizeof(pdb_pad), for callers in other languages that mirror the struct: check it at start-up. */
size_t pdb_pad_size(void);

/* ---- life cycle ---------------------------------------------------------------------------------------- */

/* game_id selects the [game_id] section of $PIDEN_BINDINGS and is written to <run dir>/info.
 * Returns 0 when controllers work, -1 when SDL could not start the controller subsystem.
 * A remote channel that cannot be opened is not an error (the game just has no web remote). */
int  pdb_init(const char *game_id);
void pdb_shutdown(void);                    /* removes info and frame.bmp; also registered with atexit */

/* Once per frame: remote pipe, hot-plug, home-combo timing. */
void pdb_poll(void);

/* The bridge installs an SDL event watch itself, so a host's event loop needs no changes. A host that
 * prefers can also feed it every SDL_Event here (feeding the same event twice is harmless). */
void pdb_handle_event(const SDL_Event *e);

/* ---- input --------------------------------------------------------------------------------------------- */

/* player 0..3. Player N is the Nth connected pad (slots stay put when another pad leaves). The keyboard and
 * the remote's virtual controller 0 are merged into player 0, virtual controllers 1..3 into players 1..3. */
void pdb_read(int player, pdb_pad *out);

/* The dead zone and the octagonal gate the bridge applies to a stick: x and y in -1..1 (+y up), deadzone as a
 * fraction 0..1. A circular dead zone, then the radius is stretched so the axes reach 80 and the diagonals
 * about 70 on each axis, like a real N64 stick. */
void pdb_stick_shape(float x, float y, float deadzone, int8_t *out_x, int8_t *out_y);

/* Number of players a game should offer right now: highest connected player + 1 (at least 1). */
int  pdb_num_players(void);

/* While on, bindings that read the right stick as buttons (pad:+righty, pad:-rightx ...) are ignored, so
 * a port with an analog camera on ext_x/ext_y does not also press the C buttons. Default off. */
void pdb_free_right_stick(bool on);

/* The keyboard (merged into player 0 through the `key.*` bindings) is on by default. A port with its own
 * keyboard and mouse scheme (GoldenEye) turns it off and uses the bridge for pads and the web remote only. */
void pdb_use_keyboard(bool on);

/* Read the bindings file again ($PIDEN_BINDINGS). Returns the number of lines that were ignored. */
int  pdb_reload_bindings(void);

/* Bindings a game wants as ITS defaults: if $PIDEN_GAME_BINDINGS names a file, its [default] section (same
 * syntax as bindings.ini) is applied on top of the built-in defaults and below $PIDEN_BINDINGS, so the owner's
 * `[default]` and `[<game id>]` overrides still win. games/<id>/run.sh sets it. Unset: no change. */

/* The built-in default bindings as ini text ([default] section, one `action = sources` per line, in the order of
 * DEFAULTS in piden/bindings.py). $PIDEN_BINDINGS only holds overrides of these. */
const char *pdb_default_bindings(void);

/* Rumble on the pad of that player, strength 0..1. */
void pdb_rumble(int player, float strength, int ms);

/* True after the remote's `q`, or after the home combo ($PIDEN_HOME_COMBO, $PIDEN_HOME_HOLD_MS; default
 * guide or start+back for 1500 ms) held on any pad or the remote. Sticky. The port should save and leave. */
bool pdb_should_quit(void);

/* ---- render size --------------------------------------------------------------------------------------- */

/* Reads $PIDEN_RES (then $PG_RENDER_RES): "WxH", or a bare number of lines (that many lines at the screen's
 * aspect, width even). Reads $PIDEN_FILTER (then $PG_RENDER_FILTER): "nearest" gives hard pixels.
 * Returns false when the game should draw at the screen's own size (unset, 0, or not smaller). */
bool pdb_render_size(int screen_w, int screen_h, int *w, int *h, bool *nearest);

/* Where a w x h picture sits inside the screen when it keeps its shape (centred, black bars). A shape within
 * 1% of the screen's fills it. */
void pdb_fit_rect(int w, int h, int screen_w, int screen_h, int *x, int *y, int *fw, int *fh);

/* ---- web remote preview -------------------------------------------------------------------------------- */

/* The width the remote asked for (320, 480, 640 or 960) and clears the request, or 0 when none is pending
 * or there is no remote channel. */
int  pdb_frame_wanted(void);

/* Scale the picture (RGBA, 4 bytes a pixel, bottom_up = first row in memory is the bottom row, as glReadPixels
 * gives it) with a cheap box filter into a 16:9 picture of the requested width (the picture keeps its shape
 * inside it) and write <run dir>/frame.bmp atomically. */
void pdb_frame_put_rgba(const uint8_t *px, int w, int h, bool bottom_up);

/* True when the remote channel is up. */
bool pdb_remote_active(void);

#ifdef __cplusplus
}
#endif

#endif /* PIDEN_BRIDGE_H */
