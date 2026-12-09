#ifndef PORT_NETMATCH_H
#define PORT_NETMATCH_H

/*
 * Online match runtime (port/src/netmatch.c) and the lobby screen (port/src/netui.c).
 * See docs/online.md. Engine hooks (src/game patches in ports/goldeneye/patches/) call:
 *   netGameTick()           every game tick, from lvlManageMpGame
 *   netMatchSkipView()      lvlRender: 1 = do not draw this player's view
 *   netMatchActive()        the viewport helpers: the local player gets the whole screen
 *   netMatchApplyDamage()   record_damage_kills: 0 on a client (the host applies damage)
 */

#include <stdint.h>
#include "net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- settings blob (inside the lobby's 128 byte SETTINGS) ---- */
typedef struct NetSettings {
    uint8_t ver;        /* NET_VERSION */
    uint8_t stage;      /* index into the engine's multi_stage_setups, 1..11 */
    uint8_t length;     /* index into multi_game_lengths: 0 unlimited, 1 5min, 2 10min, 3 20min, 4 5pt, 5 10pt, 6 20pt */
    uint8_t weapons;    /* engine weapon set 0..13 */
    uint8_t health;     /* engine handicap table index 0..10, 5 = normal */
    uint8_t scenario;   /* 0 = normal deathmatch (the only one supported online) */
    uint8_t flags;
    uint8_t reserved;
} NetSettings;

#define NETSET_STAGE_MIN 1
#define NETSET_STAGE_MAX 11
#define NETSET_LEN_MAX   6
#define NETSET_WEAPONS_N 14
#define NETSET_HEALTH_N  11

void netSettingsDefault(NetSettings *s);
int  netSettingsValid(const NetSettings *s, int players);
int  netSettingsStageMaxPlayers(int stage);
const char *netSettingsStageName(int stage);
const char *netSettingsLengthName(int length);
const char *netSettingsWeaponName(int weapons);
const char *netSettingsHealthName(int health);

/* ---- hooks (called by the engine patches and the port) ---- */
void netGameTick(void);
int  netMatchSkipView(int player);
int  netMatchActive(void);
int  netMatchApplyDamage(void);
int  netMatchLocalPlayer(void);

/* port/src/libultra.c: controller snapshot filter. pads/status are the MAXCONTROLLERS arrays. */
struct OSContPad_s;
void netMatchFilterPads(void *pads, void *status, uint8_t *connected, int nPads);

/* Called by netui when START arrives: remember the match and load the stage. */
void netMatchBegin(const NetStart *st);
/* The match is over or abandoned (leave, host gone): return to the menu. */
void netMatchAbort(const char *why);
int  netMatchPhase(void);      /* 0 none, 1 loading, 2 playing, 3 over (waiting for exit) */
const char *netMatchEndReason(void);   /* why the last match ended early, "" if normal; valid until the next START */
int  netMatchTakeFinished(void);       /* 1 once when the stage was left and the lobby should reopen */

/* ---- lobby screen (netui.c) ---- */
int  netUiEnabled(void);               /* GE_NET_HOST is set */
int  netUiIsOpen(void);
void netUiOpen(void);
void netUiClose(void);
void netUiTick(void);                  /* from netGameTick: state machine and input */
void *netUiEmit(void);                 /* Gfx*: the overlay display list for this frame, NULL when closed */

#ifdef __cplusplus
}
#endif

#endif
