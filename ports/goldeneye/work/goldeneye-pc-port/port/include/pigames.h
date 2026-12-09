#ifndef PORT_PIGAMES_H
#define PORT_PIGAMES_H

/*
 * pi-games menu integration (port-only; see PI-BUILD.md "pi-games").
 *
 *  - Leaving the game so the menu gets exit code 0:
 *      * both top corners of the touch screen held for 2 s (real time),
 *      * Start + Back held for 2 s on any controller,
 *      * the `q` command from the web remote.
 *    pigamesPoll() reports it; port/src/video.c then takes its normal
 *    clean-quit path (portQuit(0), which _exit()s).
 *  - Web remote (only when PG_REMOTE=1): private pipe /dev/shm/pg-remote-<uid>/in
 *    (virtual controllers, finger positions, `s W` picture requests, `q`),
 *    an `info` file ("goldeneye\n"), and `frame.bmp`. Both files are removed
 *    at exit (atexit + SIGTERM/SIGINT/SIGHUP).
 *
 * Threads: pigamesInit / pigamesPoll run on the host thread (the SDL event
 * pump in video.c). pigamesRemotePad / pigamesNotePadLeaveHeld are called from
 * the game thread (input.c) and are safe against that. pgRemoteTakeFrameRequest
 * and pgRemoteWriteFrameBMP are meant for the render thread.
 *
 * Linux-only pieces (pipe, /dev/input fallback, signals) compile to stubs
 * elsewhere; the touch corner hold and the pad hold work everywhere.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Pad state in the pi-games wire format. */
#define PG_BTN_A      1
#define PG_BTN_B      2
#define PG_BTN_X      4
#define PG_BTN_Y      8
#define PG_BTN_LB     16
#define PG_BTN_RB     32
#define PG_BTN_BACK   64
#define PG_BTN_START  128
#define PG_BTN_UP     256
#define PG_BTN_DOWN   512
#define PG_BTN_LEFT   1024
#define PG_BTN_RIGHT  2048

typedef struct PgRemotePad {
    unsigned held;      /* PG_BTN_* bits */
    float ax[6];        /* lx ly rx ry (-1..1, +y down), lt rt (0..1) */
} PgRemotePad;

/* Once, early in main (before videoInit/inputInit). Sets SDL joystick hints,
 * starts the web remote if PG_REMOTE=1, registers cleanup at exit. */
void pigamesInit(void);

/* Remove the remote's info/frame files and close descriptors. Idempotent;
 * runs at exit automatically. */
void pigamesShutdown(void);

/* Host thread, every event-pump iteration (non-blocking). Reads the remote
 * pipe and the touch screen, runs the 2 s hold timers. Returns nonzero when
 * the game should leave now. */
int pigamesPoll(void);

/* Game thread: report whether Start+Back is currently held on some controller
 * (real or remote). The 2 s timer runs in pigamesPoll. */
void pigamesNotePadLeaveHeld(int held);

/* Game thread: copy the web remote's virtual controller `slot` (0..3).
 * Returns 1 if that controller is currently active, else 0. */
int pigamesRemotePad(int slot, PgRemotePad *out);

/* Bit N set when remote virtual controller N is active. */
int pigamesRemoteMask(void);

/* ---- web-remote picture (called by the renderer, not by input) ---------- */

/* 1 when PG_REMOTE=1 and the channel came up. */
int pgRemoteActive(void);

/* Record a picture request (`s W`). W is clamped to 320, 480, 640 or 960.
 * Called from the pipe reader; may be called by anyone. */
void pgRemoteRequestFrame(int width);

/* Render thread: returns the requested width (320/480/640/960) and clears
 * the request, or 0 when nothing is pending / remote inactive. */
int pgRemoteTakeFrameRequest(void);

/* Scale a w x h picture into out_w x (out_w*9/16) and write it as a 24-bit
 * BMP to <remote dir>/frame.tmp, then rename to frame.bmp.
 *   px                  RGB or RGBA bytes (R first)
 *   bytes_per_pixel     3 or 4
 *   flip_y              nonzero: first row in memory is the BOTTOM row
 *                       (glReadPixels order); zero: first row is the top
 *   out_w               target width in pixels
 * Nearest-neighbour scaling. A picture that is not 16:9 keeps its shape,
 * centred with black bars. Returns 0 on success, -1 on failure (including
 * the remote being inactive). */
int pgRemoteWriteFrameBMP(const unsigned char *px, int w, int h,
                          int bytes_per_pixel, int flip_y, int out_w);

/* Same scaler/encoder writing to an explicit path (used by the unit test). */
int pgWriteBMPFile(const char *path, const unsigned char *px, int w, int h,
                   int bytes_per_pixel, int flip_y, int out_w);

#ifdef __cplusplus
}
#endif

#endif /* PORT_PIGAMES_H */
