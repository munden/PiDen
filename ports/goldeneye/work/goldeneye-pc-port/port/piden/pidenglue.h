/* pidenglue.h - plain-C view of bridge/piden_bridge.h for the port's own translation units.
 * The bridge header pulls in <stdbool.h>, which clashes with the game's bondtypes.h (`bool`), so port code
 * includes this header instead and port/piden/pidenglue.c (compiled with the bridge) does the talking. */
#ifndef PIDEN_GLUE_H
#define PIDEN_GLUE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PidenPad {
    int connected;                  /* a pad or the web remote's virtual pad feeds this player (never the keyboard) */
    unsigned buttons;               /* N64 buttons after bindings.ini (0x8000 A ... 0x0001 C-right) */
    int stick_x, stick_y;           /* N64 stick after bindings.ini, -80..80, +y up */
    int ext_x, ext_y;               /* physical right stick, -80..80, +y up */
    unsigned held;                  /* physical buttons, HELD bits of the remote channel */
    int lt, rt;                     /* analog triggers 0..255 */
} PidenPad;

void pidenInit(const char *game_id);          /* pdb_init, keyboard off */
void pidenShutdown(void);
void pidenPoll(void);
int  pidenShouldQuit(void);
int  pidenRemoteActive(void);
int  pidenFrameWanted(void);
void pidenFramePut(const unsigned char *rgba, int w, int h, int bottom_up);
void pidenPadRead(int player, PidenPad *out);
void pidenFreeRightStick(int on);

#ifdef __cplusplus
}
#endif
#endif
