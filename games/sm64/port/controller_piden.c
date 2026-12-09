/* controller_piden.c - PiDen glue for sm64ex.
 *
 * Added to sm64ex's src/pc/controller/ by games/sm64/port/apply.sh together with the bridge (piden_bridge.c/.h and
 * piden_scale_gles2.c/.h from PiDen's bridge/ directory). Not part of sm64ex. It replaces sm64ex's own SDL pad
 * reader and keyboard with a thin layer over the bridge:
 *   - every controller plays, hot-plugged, bindings from PiDen's bindings.ini (the same for all games);
 *   - the web remote (virtual controller, preview picture, "leave") and the home combo work;
 *   - the right stick drives sm64ex's analog camera when it is switched on (BETTERCAMERA), else it is C buttons.
 * The render-size hooks live in gfx_sdl2.c (hooks.patch); the scaling itself is the bridge's piden_scale_gles2.c.
 */
#ifdef CAPI_SDL2

#include <stdbool.h>
#include <stdint.h>

#include <ultra64.h>

#include "controller_api.h"
#include "../configfile.h"
#include "../pc_main.h"
#include "piden_bridge.h"

#define VK_BASE_PIDEN 0x3000

static bool piden_ok;

static void controller_piden_init(void) {
    piden_ok = pdb_init("sm64") == 0;
}

static void controller_piden_read(OSContPad *pad) {
    if (!piden_ok) return;
    pdb_pad p;
    pdb_poll();
    if (pdb_should_quit()) game_exit();               /* the home combo, or `q` from the web remote */
#ifdef BETTERCAMERA
    /* analog camera on: the right stick moves the camera and must not also press the C buttons */
    pdb_free_right_stick(configEnableCamera && configCameraAnalog);
#endif
    pdb_read(0, &p);
    pad->button |= p.buttons;                          /* the bridge uses the N64 bit layout */
    pad->stick_x = p.stick_x;
    pad->stick_y = p.stick_y;
    pad->ext_stick_x = (s8)(p.ext_x * 127 / PDB_STICK_MAX);   /* same range as the stock SDL reader gives */
    pad->ext_stick_y = (s8)(p.ext_y * 127 / PDB_STICK_MAX);
}

static u32 controller_piden_rawkey(void) { return VK_INVALID; }   /* keys are bound in PiDen, not in the game's menu */

static void controller_piden_rumble_play(f32 strength, f32 length) {
    for (int i = 0; i < PDB_MAX_PLAYERS; i++) pdb_rumble(i, strength, (int)(length * 1000.0f));
}

static void controller_piden_rumble_stop(void) {
    for (int i = 0; i < PDB_MAX_PLAYERS; i++) pdb_rumble(i, 0.0f, 0);
}

static void controller_piden_shutdown(void) {
    pdb_shutdown();
    piden_ok = false;
}

struct ControllerAPI controller_piden = {
    VK_BASE_PIDEN,
    controller_piden_init,
    controller_piden_read,
    controller_piden_rawkey,
    controller_piden_rumble_play,
    controller_piden_rumble_stop,
    NULL,
    controller_piden_shutdown
};

#endif
