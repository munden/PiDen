#ifndef PORT_PIGAMES_H
#define PORT_PIGAMES_H

/*
 * PiDen glue (port/src/pigames.c): the port's connection to bridge/piden_bridge.c.
 *
 *  - Leaving the game so the menu gets exit code 0: the remote's `q`, the Guide button or Start+Back held for
 *    $PIDEN_HOME_HOLD_MS (the bridge times it), SIGTERM / SIGINT / SIGHUP. pigamesPoll() reports it and
 *    port/src/video.c takes its clean-quit path (portQuit(0): save, then _exit()).
 *  - The web remote (virtual controllers, `s W` pictures, `q`) and the pad bindings live in the bridge; the port
 *    reads pads through pdb_read() (see input.c) and answers picture requests from the renderer through the
 *    two functions at the end of this header.
 *
 * Threads: pigamesInit / pigamesPoll run on the host thread (the SDL event pump in video.c);
 * pgRemoteTakeFrameRequest / pgRemoteWriteFrameBMP on the render thread; pdb_read on the game thread.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Once, early in main (before videoInit/inputInit). Starts the bridge, installs the signal handlers. */
void pigamesInit(void);

/* Idempotent; runs at exit automatically. */
void pigamesShutdown(void);

/* Host thread, every event-pump iteration (non-blocking). Returns nonzero when the game should leave now. */
int pigamesPoll(void);

/* 1 when the remote channel ($PIDEN_RUN) is up. */
int pgRemoteActive(void);

/* Render thread: the width the web page asked a preview for (320/480/640/960) and clears the request, 0 if none. */
int pgRemoteTakeFrameRequest(void);

/* Render thread: hand the bridge a w x h RGBA picture (bpp must be 4; flip_y: first row is the bottom row). */
int pgRemoteWriteFrameBMP(const unsigned char *px, int w, int h, int bytes_per_pixel, int flip_y, int out_w);

#ifdef __cplusplus
}
#endif

#endif /* PORT_PIGAMES_H */
