/* piden_scale_gles2.h - optional OpenGL ES 2.0 helper: draw the game into a smaller off-screen target and
 * scale it up to the screen, letter-boxed, with the filter the player chose ($PIDEN_RES, $PIDEN_FILTER; see
 * pdb_render_size in piden_bridge.h). It also answers the web remote's preview requests.
 *
 * GLES 2.0 only, GLSL ES 1.00. Needs piden_bridge.c (for pdb_render_size, pdb_fit_rect, pdb_frame_*).
 * The GL context must be current when these are called.
 *
 *     size:   ask pdb_scale_size() for the size the game should believe the screen has
 *     frame:  pdb_scale_begin();  ...draw the frame...;  pdb_scale_end(screen_w, screen_h);  swap buffers
 *
 * pdb_scale_end leaves the DEFAULT framebuffer bound (ready for the swap). Everything else it touches is
 * saved and restored: program, array buffer, active texture and its 2D binding, viewport, vertex attribute
 * arrays, scissor / depth / blend / cull / stencil enables, colour mask, clear colour, pack alignment.
 * With the native size (no render size set, or not smaller than the screen) there is no target: begin does
 * nothing and end only serves a pending preview from the back buffer.
 */
#ifndef PIDEN_SCALE_GLES2_H
#define PIDEN_SCALE_GLES2_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Create the target for a screen of that size. Optional: begin / size call it by themselves with the
 * current window's drawable size. Returns true when an off-screen target is in use. */
bool pdb_scale_init(int screen_w, int screen_h);

/* true when a target is in use */
bool pdb_scale_active(void);

/* The size to draw at: the render size when a target is in use, else the current window's drawable size. */
void pdb_scale_size(int *w, int *h);

/* Start of a frame: bind the target and set the viewport to it. */
void pdb_scale_begin(void);

/* End of a frame, before the swap. screen_w x screen_h: the window's drawable size. */
void pdb_scale_end(int screen_w, int screen_h);

/* Free the GL objects (context must be current). */
void pdb_scale_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
