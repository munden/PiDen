/* pidenglue.c - see pidenglue.h. Compiled with the bridge (port/piden/piden.cmake), outside GoldenPi's shim include path. */
#include "piden_bridge.h"
#include "pidenglue.h"

void pidenInit(const char *game_id) { pdb_init(game_id); pdb_use_keyboard(false); }
void pidenShutdown(void) { pdb_shutdown(); }
void pidenPoll(void) { pdb_poll(); }
int  pidenShouldQuit(void) { return pdb_should_quit() ? 1 : 0; }
int  pidenRemoteActive(void) { return pdb_remote_active() ? 1 : 0; }
int  pidenFrameWanted(void) { return pdb_frame_wanted(); }
void pidenFramePut(const unsigned char *rgba, int w, int h, int bottom_up) { pdb_frame_put_rgba(rgba, w, h, bottom_up != 0); }
void pidenFreeRightStick(int on) { pdb_free_right_stick(on != 0); }

void pidenPadRead(int player, PidenPad *out) {
    pdb_pad p;
    pdb_read(player, &p);
    out->connected = p.connected ? 1 : 0;
    out->buttons = p.buttons;
    out->stick_x = p.stick_x; out->stick_y = p.stick_y;
    out->ext_x = p.ext_x; out->ext_y = p.ext_y;
    out->held = p.held;
    out->lt = p.lt; out->rt = p.rt;
}
