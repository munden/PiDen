/*
 * Online match runtime: host-authoritative state mirroring over the pi-lobby relay. See docs/online.md.
 *
 * Every machine runs the engine's multiplayer stage with ALL players (the engine ticks every player inside
 * lvlRender, so that is the natural seat model) and draws only its own player's view. What differs:
 *
 *  - pads: each machine feeds its local controller to its own player's pad. Remote players' pads are fed from the
 *    network (the host receives them from the clients, the clients receive all of them in the host's snapshot), so
 *    a remote player walks, turns its weapon, shoots and opens doors through the engine's normal input path.
 *  - positions: a client's own player is client-authoritative (it moves locally, zero input lag) and reports its
 *    pose; the host and the other clients blend the remote player toward the reported pose (snap if far).
 *  - damage, death, score, match end: only the host applies damage (record_damage_kills is a no-op on a client);
 *    health, armour, the dead flag and the kill table travel in the snapshot; the clients apply them.
 *  - pickups, doors, projectiles, effects: simulated on every machine from the same inputs (not mirrored).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "PR/os.h"
#include "bondtypes.h"
#include "player.h"
#include "bondview.h"
#include "stan.h"
#include "mpmenu.h"
#include "lv.h"
#include "gun.h"
#include "chrai.h"
#include "system.h"

#include "net.h"
#include "netmatch.h"

/* ---- engine symbols not declared in a header the port can include ---- */
extern s32 gamemode;
extern s32 selected_num_players;
extern s32 selected_stage;
extern s32 MP_stage_selected;
extern s32 game_length;
extern s32 scenario;
extern s32 briefingpage;
extern s32 player_char[];
extern s32 player_handicap[];
extern s32 controlstyle_player[];
extern s32 g_pausedFlag;
extern s32 g_CurrentStageToLoad;
extern s32 g_MpTime;
extern s32 g_MpPoint;
extern int current_menu;
extern void frontChangeMenu(int menu, s32 reload);
extern void init_mp_options_for_scenario(s32 numplayers);
extern void setMPWeaponSet(s32 n);
extern void bossSetLoadedStage(s32 stage);
extern void bondviewKillCurrentPlayer(void);
extern void lvlSetControlsLockedFlag(s32 v);
extern s32  getMissiontimer(void);

struct NetStageSetup { uint16_t a, b; int32_t photo, stage_id, unlock_after, min_player, max_player; };
extern struct NetStageSetup multi_stage_setups[];

#define MENU_MODE_SELECT_ID 6
#define MENU_MP_OPTIONS_ID  14
#define MENU_RUN_STAGE_ID   11

#define PKT_INPUT 1
#define PKT_SNAP  2
#define PKT_END   3

#define SEND_INTERVAL_US   40000   /* client input/pose: 25 Hz */
#define SNAP_INTERVAL_US   50000   /* host snapshot: 20 Hz */
#define PAD_STALE_US       600000  /* a remote pad older than this is released (a stall must not run players into walls) */
#define SNAP_DIST          160.0f  /* beyond this a puppet is teleported instead of blended */
#define BLEND_ALPHA        0.35f

/* ---- settings helpers (also used by the lobby screen) ---- */
static const char *kStageNames[] = { "", "TEMPLE", "COMPLEX", "CAVES", "LIBRARY", "BASEMENT", "STACK", "FACILITY",
                                     "BUNKER", "ARCHIVES", "CAVERNS", "EGYPT" };
static const char *kLengthNames[] = { "UNLIMITED", "5 MINUTES", "10 MINUTES", "20 MINUTES", "FIRST TO 5", "FIRST TO 10", "FIRST TO 20" };
static const char *kWeaponNames[] = { "SLAPPERS ONLY", "PISTOLS", "THROWING KNIVES", "AUTOMATICS", "POWER WEAPONS", "SNIPER RIFLES",
                                      "GRENADES", "REMOTE MINES", "GRENADE LAUNCHERS", "TIMED MINES", "PROXIMITY MINES", "ROCKETS",
                                      "LASERS", "GOLDEN GUN" };
static const char *kHealthNames[] = { "-10 (HERO)", "-4", "-3", "-2", "-1", "NORMAL", "+1", "+2", "+3", "+4", "+10 (ROOKIE)" };

void netSettingsDefault(NetSettings *s)
{
    memset(s, 0, sizeof *s);
    s->ver = NET_VERSION;
    s->stage = 1;
    s->length = 5;
    s->weapons = 3;
    s->health = 5;
}
int netSettingsStageMaxPlayers(int stage)
{
    if (stage < NETSET_STAGE_MIN || stage > NETSET_STAGE_MAX) return 0;
    return multi_stage_setups[stage].max_player;
}
int netSettingsValid(const NetSettings *s, int players)
{
    if (s->ver != NET_VERSION) return 0;
    if (s->stage < NETSET_STAGE_MIN || s->stage > NETSET_STAGE_MAX) return 0;
    if (s->length > NETSET_LEN_MAX || s->weapons >= NETSET_WEAPONS_N || s->health >= NETSET_HEALTH_N) return 0;
    if (s->scenario != 0) return 0;
    if (players > netSettingsStageMaxPlayers(s->stage)) return 0;
    return 1;
}
const char *netSettingsStageName(int s) { return s >= 1 && s <= NETSET_STAGE_MAX ? kStageNames[s] : "?"; }
const char *netSettingsLengthName(int l) { return l >= 0 && l <= NETSET_LEN_MAX ? kLengthNames[l] : "?"; }
const char *netSettingsWeaponName(int w) { return w >= 0 && w < NETSET_WEAPONS_N ? kWeaponNames[w] : "?"; }
const char *netSettingsHealthName(int h) { return h >= 0 && h < NETSET_HEALTH_N ? kHealthNames[h] : "?"; }

/* ---- match state ---- */
typedef struct RPad { uint16_t btn; int8_t sx, sy; uint64_t at; } RPad;
typedef struct RPose { float x, y, z, theta, verta; uint8_t flags; int valid; uint64_t at; } RPose;

static struct {
    int      phase;                 /* 0 none, 1 loading, 2 playing, 3 over */
    int      me, host, n, isHost;
    uint32_t seed;
    NetSettings set;
    int      begun;                 /* engine globals set and frontChangeMenu(RUN_STAGE) issued */
    int      wasLive;
    RPad     pad[NET_MAX_PLAYERS];  /* pads of the other players */
    RPose    pose[NET_MAX_PLAYERS]; /* latest reported/snapshot pose per player */
    uint8_t  prevDead[NET_MAX_PLAYERS];
    uint8_t  health[NET_MAX_PLAYERS], armour[NET_MAX_PLAYERS], lastHealth[NET_MAX_PLAYERS], lastArmour[NET_MAX_PLAYERS];
    uint8_t  dead[NET_MAX_PLAYERS];
    uint8_t  present[NET_MAX_PLAYERS];
    uint8_t  kills[NET_MAX_PLAYERS][NET_MAX_PLAYERS];
    int      haveSnap;
    uint16_t snapSeq, inSeq, ackSnap;
    uint64_t lastSend, lastSnap, lastSnapRx;
    uint32_t hostMs;
    int      gameOver, endSent, endRx;
    int      localPadValid;
    uint16_t localBtn; int8_t localSx, localSy;
    int      finished;              /* stage left: lobby reopens */
    char     endReason[96];
    /* statistics for the log / the measurements */
    uint64_t statAt; uint32_t statSnapRx, statSnapTx, statInRx, statInTx; float statErrMax, statErrSum; int statErrN;
    uint32_t statBytesTx0, statBytesRx0;
    uint64_t statTickUs, statTickN;
    int      logOn;
    int      dbgOn;
} M;

static int s_matchFlag;             /* mirrors "active": phase 1..3 */

int netMatchActive(void) { return s_matchFlag; }
int netMatchLocalPlayer(void) { return M.phase ? M.me : -1; }
int netMatchPhase(void) { return M.phase; }
const char *netMatchEndReason(void) { return M.endReason; }
int netMatchTakeFinished(void) { int f = M.finished; M.finished = 0; return f; }
int netMatchApplyDamage(void) { return !M.phase || M.isHost; }
int netMatchSkipView(int player) { return M.phase && player != M.me; }

/* ---- little-endian helpers ---- */
static void p16(uint8_t **p, uint32_t v) { (*p)[0] = v & 255; (*p)[1] = (v >> 8) & 255; *p += 2; }
static void p32(uint8_t **p, uint32_t v) { p16(p, v & 0xffff); p16(p, v >> 16); }
static void pf(uint8_t **p, float f) { uint32_t v; memcpy(&v, &f, 4); p32(p, v); }
static uint32_t g16(const uint8_t **p) { uint32_t v = (*p)[0] | ((*p)[1] << 8); *p += 2; return v; }
static uint32_t g32(const uint8_t **p) { uint32_t lo = g16(p); return lo | (g16(p) << 16); }
static float gf(const uint8_t **p) { uint32_t v = g32(p); float f; memcpy(&f, &v, 4); return f; }

static float wrap180(float a) { while (a > 180.0f) a -= 360.0f; while (a < -180.0f) a += 360.0f; return a; }

/* ---- engine access ---- */
static struct player *PL(int k) { return (k >= 0 && k < 4) ? g_playerPointers[k] : NULL; }

static int stageLive(void)
{
    int k;
    if (g_CurrentStageToLoad == LEVELID_TITLE) return 0;
    if (getPlayerCount() != M.n) return 0;
    for (k = 0; k < M.n; k++) if (!PL(k) || !PL(k)->prop || !PL(k)->field_488.current_tile_ptr) return 0;
    return 1;
}

static void killPlayer(int k)
{
    s32 prev = get_cur_playernum();
    set_cur_player(k);
    bondviewKillCurrentPlayer();
    set_cur_player(prev);
}

static void respawnPlayer(int k)
{
    extern void mp_respawn_handler(void);
    s32 prev = get_cur_playernum();
    set_cur_player(k);
    mp_respawn_handler();
    set_cur_player(prev);
}

/* Move player k toward (x,z); y is derived by the engine from the tile. Snaps (also y) when far or `snap`. */
static float placePlayer(int k, float x, float y, float z, int snap)
{
    struct player *p = PL(k);
    float cx, cz, dx, dz, d;
    StandTile *tile;
    if (!p || !p->prop) return 0;
    cx = p->field_488.collision_position.f[0];
    cz = p->field_488.collision_position.f[2];
    dx = x - cx; dz = z - cz;
    d = sqrtf(dx * dx + dz * dz);
    tile = p->field_488.current_tile_ptr;
    if (snap || d > SNAP_DIST) {
        coord3d pos; f32 ty = 0;
        pos.f[0] = x; pos.f[1] = y; pos.f[2] = z;
        tile = stanFindTileBelowPos(&pos, NULL, &ty);
        if (!tile) return d;
        p->field_488.collision_position.f[0] = x;
        p->field_488.collision_position.f[1] = y;
        p->field_488.collision_position.f[2] = z;
        p->field_488.pos.f[0] = x; p->field_488.pos.f[1] = y; p->field_488.pos.f[2] = z;
        p->field_488.pos3.f[0] = x; p->field_488.pos3.f[1] = y; p->field_488.pos3.f[2] = z;
        p->field_488.current_tile_ptr = tile;
        p->field_488.current_tile_ptr_for_portals = tile;
        p->prop->pos.f[0] = x; p->prop->pos.f[1] = y; p->prop->pos.f[2] = z;
        p->prop->stan = tile;
        p->field_70 = ty;
        p->stanHeight = ty;
        return d;
    }
    if (d > 0.5f) {
        float nx = cx + dx * BLEND_ALPHA, nz = cz + dz * BLEND_ALPHA;
        StandTile *t2 = tile;
        if (walkTilesBetweenPoints_NoCallback(&t2, cx, cz, nx, nz)) {
            p->field_488.collision_position.f[0] = nx;
            p->field_488.collision_position.f[2] = nz;
            p->field_488.pos.f[0] = nx;
            p->field_488.pos.f[2] = nz;
            p->field_488.current_tile_ptr = t2;
            p->field_488.current_tile_ptr_for_portals = t2;
            p->prop->pos.f[0] = nx; p->prop->pos.f[2] = nz;
            p->prop->stan = t2;
        }
    }
    return d;
}

static void aimPlayer(int k, float theta, float verta)
{
    struct player *p = PL(k);
    float dt, dv;
    if (!p) return;
    dt = wrap180(theta - p->vv_theta);
    dv = verta - p->vv_verta;
    if (__builtin_fabsf(dt) > 90.0f || __builtin_fabsf(dv) > 60.0f) { p->vv_theta = theta; p->vv_verta = verta; return; }
    p->vv_theta += dt * 0.6f;
    p->vv_verta += dv * 0.6f;
    if (p->vv_theta < 0.0f) p->vv_theta += 360.0f;
    if (p->vv_theta >= 360.0f) p->vv_theta -= 360.0f;
}

static void readPose(int k, RPose *o)
{
    struct player *p = PL(k);
    if (!p) { memset(o, 0, sizeof *o); return; }
    o->x = p->field_488.collision_position.f[0];
    o->y = p->field_488.collision_position.f[1];
    o->z = p->field_488.collision_position.f[2];
    o->theta = p->vv_theta;
    o->verta = p->vv_verta;
    o->flags = p->bonddead ? 1 : 0;
    o->valid = 1;
}

static uint8_t q200(float v) { int i = (int)(v * 200.0f + 0.5f); return (uint8_t)(i < 0 ? 0 : i > 255 ? 255 : i); }

/* ---- controller filter (called from the SI snapshot in libultra.c) ---- */
void netMatchFilterPads(void *vpads, void *vstatus, uint8_t *connected, int nPads)
{
    OSContPad *pads = (OSContPad *)vpads;
    OSContStatus *st = (OSContStatus *)vstatus;
    OSContPad local;
    uint64_t now;
    int k;
    if (!M.phase || nPads < M.n) return;
    now = netNowUs();
    local = pads[0];
    M.localBtn = local.button; M.localSx = local.stick_x; M.localSy = local.stick_y; M.localPadValid = 1;
    for (k = 0; k < M.n; k++) {
        OSContPad np;
        memset(&np, 0, sizeof np);
        if (k == M.me) np = local;
        else if (M.pad[k].at && now - M.pad[k].at < PAD_STALE_US) {
            np.button = M.pad[k].btn; np.stick_x = M.pad[k].sx; np.stick_y = M.pad[k].sy;
        }
        pads[k] = np;
        pads[k].errno = 0;
        st[k].type = CONT_TYPE_NORMAL;
        st[k].status = 0;
        st[k].errno = 0;
        *connected |= (uint8_t)(1u << k);
    }
}

/* ---- sending ---- */
static void sendInput(uint64_t now)
{
    uint8_t b[64], *p = b;
    RPose me;
    readPose(M.me, &me);
    *p++ = PKT_INPUT;
    p16(&p, ++M.inSeq); p16(&p, M.ackSnap);
    p16(&p, M.localBtn); *p++ = (uint8_t)M.localSx; *p++ = (uint8_t)M.localSy;
    pf(&p, me.x); pf(&p, me.y); pf(&p, me.z); pf(&p, me.theta); pf(&p, me.verta);
    *p++ = me.flags;
    netSendToHost(b, (int)(p - b));
    M.statInTx++;
    (void)now;
}

static void sendSnap(uint64_t now)
{
    uint8_t b[NET_MAX_RELAY], *p = b;
    int k, j;
    *p++ = PKT_SNAP;
    p16(&p, ++M.snapSeq);
    p32(&p, (uint32_t)(now / 1000u));
    *p++ = (uint8_t)M.n;
    *p++ = (uint8_t)(g_gameOverFlag ? 1 : 0);
    for (k = 0; k < M.n; k++) {
        struct player *pl = PL(k);
        RPose ps;
        RPad pd;
        if (k == M.me) { pd.btn = M.localBtn; pd.sx = M.localSx; pd.sy = M.localSy; }
        else pd = M.pad[k];
        readPose(k, &ps);
        p16(&p, pd.btn); *p++ = (uint8_t)pd.sx; *p++ = (uint8_t)pd.sy;
        pf(&p, ps.x); pf(&p, ps.y); pf(&p, ps.z); pf(&p, ps.theta); pf(&p, ps.verta);
        *p++ = pl ? q200(pl->bondhealth) : 0;
        *p++ = pl ? q200(pl->bondarmour) : 0;
        *p++ = (uint8_t)(ps.flags | (M.present[k] ? 2 : 0));
        *p++ = 0;
    }
    for (k = 0; k < M.n; k++)
        for (j = 0; j < M.n; j++) {
            int c = g_playerPlayerData[k].kill_counts[j];
            *p++ = (uint8_t)(c < 0 ? 0 : c > 255 ? 255 : c);
        }
    netSendBcast(b, (int)(p - b));
    M.statSnapTx++;
}

/* ---- receiving ---- */
static void onRelay(int from, int kind, int seq, const uint8_t *d, int len)
{
    const uint8_t *p = d;
    uint64_t now = netNowUs();
    (void)seq;
    if (!M.phase || len < 1) return;
    if (d[0] == PKT_INPUT && kind == 2 && M.isHost && from >= 0 && from < M.n && from != M.me && len >= 30) {
        RPad *pd = &M.pad[from];
        RPose *ps = &M.pose[from];
        p++;
        g16(&p);                 /* seq */
        g16(&p);                 /* ack */
        pd->btn = (uint16_t)g16(&p); pd->sx = (int8_t)*p++; pd->sy = (int8_t)*p++;
        pd->at = now;
        ps->x = gf(&p); ps->y = gf(&p); ps->z = gf(&p); ps->theta = gf(&p); ps->verta = gf(&p);
        ps->flags = *p++;
        ps->valid = 1; ps->at = now;
        M.present[from] = 1;
        M.statInRx++;
    } else if (d[0] == PKT_SNAP && !M.isHost && from == M.host && len >= 9) {
        int n, k, j;
        p++;
        M.snapSeq = (uint16_t)g16(&p); M.ackSnap = M.snapSeq;
        M.hostMs = g32(&p);
        n = *p++;
        M.gameOver = *p++;
        if (n != M.n || len < 9 + n * 28 + n * n) return;
        for (k = 0; k < n; k++) {
            RPad *pd = &M.pad[k];
            RPose *ps = &M.pose[k];
            pd->btn = (uint16_t)g16(&p); pd->sx = (int8_t)*p++; pd->sy = (int8_t)*p++; pd->at = now;
            ps->x = gf(&p); ps->y = gf(&p); ps->z = gf(&p); ps->theta = gf(&p); ps->verta = gf(&p);
            M.health[k] = *p++; M.armour[k] = *p++;
            ps->flags = *p++; p++;
            ps->valid = 1; ps->at = now;
            M.dead[k] = ps->flags & 1;
            M.present[k] = (ps->flags & 2) != 0;
        }
        for (k = 0; k < n; k++) for (j = 0; j < n; j++) M.kills[k][j] = *p++;
        M.haveSnap = 1; M.lastSnapRx = now;
        M.statSnapRx++;
    } else if (d[0] == PKT_END && !M.isHost) {
        M.endRx = 1;
    }
}

static void onDrop(int player)
{
    sysLogPrintf(LOG_NOTE, "netmatch: player %d dropped", player);
    if (player >= 0 && player < NET_MAX_PLAYERS && M.phase) {
        M.present[player] = 0;
        memset(&M.pad[player], 0, sizeof M.pad[player]);
        M.pose[player].valid = 0;
        if (!M.isHost && player == M.host) netMatchAbort("The host left the game.");
    }
}

/* ---- starting and leaving ---- */
void netMatchBegin(const NetStart *st)
{
    (void)netTakeEnded();   /* forget an ENDED from an earlier match */
    NetSettings *s = &M.set;
    memset(&M, 0, sizeof M);
    M.logOn = getenv("GE_NET_LOG") != NULL;
    M.dbgOn = getenv("GE_NET_DEBUG") != NULL;
    M.n = st->players; M.me = st->yourPlayer; M.host = st->hostPlayer; M.isHost = (M.me == M.host); M.seed = st->seed;
    if (st->settingsLen >= sizeof *s) memcpy(s, st->settings, sizeof *s); else netSettingsDefault(s);
    if (!netSettingsValid(s, M.n)) { netSettingsDefault(s); }
    M.phase = 1; s_matchFlag = 1;
    {
        NetMatchSink sink = { onRelay, onDrop };
        netSetMatchSink(&sink);
    }
    sysLogPrintf(LOG_NOTE, "netmatch: START players=%d me=%d host=%d stage=%d length=%d weapons=%d health=%d seed=%u",
                 M.n, M.me, M.host, s->stage, s->length, s->weapons, s->health, st->seed);
    M.statAt = netNowUs();
}

static void beginEngine(void)
{
    int k;
    NetSettings *s = &M.set;
    gamemode = 1;                       /* GAMEMODE_MULTI */
    scenario = 0;
    MP_stage_selected = s->stage;
    game_length = s->length;
    setMPWeaponSet(s->weapons);
    for (k = 0; k < 4; k++) { player_char[k] = k; player_handicap[k] = s->health; controlstyle_player[k] = 1; }
    init_mp_options_for_scenario(M.n);
    selected_num_players = M.n;
    selected_stage = multi_stage_setups[s->stage].stage_id;
    briefingpage = -1;
    frontChangeMenu(MENU_RUN_STAGE_ID, 1);
    M.begun = 1;
    sysLogPrintf(LOG_NOTE, "netmatch: loading stage %d for %d players", (int)selected_stage, M.n);
}

void netMatchAbort(const char *why)
{
    if (!M.phase) return;
    snprintf(M.endReason, sizeof M.endReason, "%s", why ? why : "");
    sysLogPrintf(LOG_NOTE, "netmatch: abort: %s", M.endReason);
    if (g_CurrentStageToLoad != LEVELID_TITLE) bossSetLoadedStage(LEVELID_TITLE);
    else { M.phase = 0; s_matchFlag = 0; M.finished = 1; }
    M.gameOver = 1;
    M.endRx = 1;   /* nothing more to wait for */
}

/* ---- debug commands (GE_NET_DEBUG=1): lines in $PIDEN_RUN/netdbg ---- */
static void debugCommands(void)
{
    static uint64_t last;
    uint64_t now = netNowUs();
    const char *run;
    char path[300], line[160];
    FILE *f;
    if (!M.dbgOn || now - last < 200000) return;
    last = now;
    run = getenv("PIDEN_RUN");
    if (!run) return;
    snprintf(path, sizeof path, "%s/netdbg", run);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        float x, y, z;
        int a;
        if (!strncmp(line, "tpto", 4) && sscanf(line + 4, "%d", &a) == 1) {          /* put me next to player a */
            struct player *o = PL(a);
            if (o) placePlayer(M.me, o->field_488.collision_position.f[0] + 45.0f, o->field_488.collision_position.f[1],
                               o->field_488.collision_position.f[2], 1);
        } else if (!strncmp(line, "face", 4) && sscanf(line + 4, "%d", &a) == 1) {    /* aim at player a */
            struct player *o = PL(a), *m = PL(M.me);
            if (o && m) {
                float dx = o->field_488.collision_position.f[0] - m->field_488.collision_position.f[0];
                float dz = o->field_488.collision_position.f[2] - m->field_488.collision_position.f[2];
                float dy = o->field_488.collision_position.f[1] - m->field_488.collision_position.f[1];
                m->vv_theta = 360.0f - (__builtin_atan2f(dx, dz) * 180.0f / 3.14159265f);
                if (m->vv_theta >= 360.0f) m->vv_theta -= 360.0f;
                m->vv_verta = __builtin_atan2f(dy, sqrtf(dx * dx + dz * dz)) * 180.0f / 3.14159265f;
            }
        } else if (!strncmp(line, "tp", 2) && sscanf(line + 2, "%f %f %f", &x, &y, &z) == 3) {
            placePlayer(M.me, x, y, z, 1);
        } else if (!strncmp(line, "setkills", 8)) {
            int kk, vv, nn;
            if (M.isHost && sscanf(line + 8, "%d %d %d", &kk, &vv, &nn) == 3 && kk >= 0 && kk < M.n && vv >= 0 && vv < M.n)
                g_playerPlayerData[kk].kill_counts[vv] = (s32)nn;
        } else if (!strncmp(line, "score", 5)) {
            extern s32 get_points_for_mp_player(s32);
            int k;
            for (k = 0; k < M.n; k++)
                sysLogPrintf(LOG_NOTE, "netdbg: points[%d] = %d  ggowner %d order %d flag %d tok %d", k, (int)get_points_for_mp_player(k),
                             (int)g_playerPlayerData[k].killed_gg_owner_count, (int)g_playerPlayerData[k].order_out_in_yolt,
                             (int)g_playerPlayerData[k].flag_counter, (int)g_playerPlayerData[k].have_token_or_goldengun);
        } else if (!strncmp(line, "items", 5)) {
            PropRecord *pr; int total = 0;
            for (pr = g_ActivePropsHead; pr; pr = pr->next) {
                if (pr->type != PROP_TYPE_WEAPON) continue;
                if (total < 6) sysLogPrintf(LOG_NOTE, "netdbg: weapon prop #%d flags %02x regen %d at %.0f %.0f %.0f", total, pr->flags, (int)pr->timetoregen, pr->pos.f[0], pr->pos.f[1], pr->pos.f[2]);
                total++;
            }
            sysLogPrintf(LOG_NOTE, "netdbg: %d weapon props active", total);
        } else if (!strncmp(line, "tpweapon", 8) && sscanf(line + 8, "%d", &a) == 1) {
            PropRecord *pr; int i = 0;
            for (pr = g_ActivePropsHead; pr; pr = pr->next) {
                if (pr->type != PROP_TYPE_WEAPON) continue;
                if (i++ == a) { placePlayer(M.me, pr->pos.f[0], pr->pos.f[1] + 40.0f, pr->pos.f[2], 1); break; }
            }
        } else if (!strncmp(line, "gun", 3)) {
            extern s32 get_ammo_in_hands_weapon(enum GUNHAND);
            s32 prev = get_cur_playernum();
            int k;
            for (k = 0; k < M.n; k++) {
                set_cur_player(k);
                sysLogPrintf(LOG_NOTE, "netdbg: player %d holds item %d ammo %d", k, (int)getCurrentPlayerWeaponId(GUNRIGHT), (int)get_ammo_in_hands_weapon(GUNRIGHT));
            }
            set_cur_player(prev);
        } else if (!strncmp(line, "pos", 3)) {
            RPose r; int k;
            for (k = 0; k < M.n; k++) { readPose(k, &r); sysLogPrintf(LOG_NOTE, "netdbg: player %d at %.0f %.0f %.0f theta %.0f verta %.0f dead %d health %.2f", k, r.x, r.y, r.z, r.theta, r.verta, r.flags & 1, PL(k) ? PL(k)->bondhealth : -1.0f); }
            { char kb[96]; int a2 = 0, j2; for (k = 0; k < M.n; k++) for (j2 = 0; j2 < M.n; j2++) a2 += snprintf(kb + a2, sizeof kb - (size_t)a2, "%d ", g_playerPlayerData[k].kill_counts[j2]); sysLogPrintf(LOG_NOTE, "netdbg: kills[killer][victim] %s", kb); }
        } else if (!strncmp(line, "hurt", 4) && sscanf(line + 4, "%d", &a) == 1 && PL(a) && M.isHost) {
            s32 prev = get_cur_playernum();
            set_cur_player(a);
            { extern void record_damage_kills(f32, f32, f32, s32, s32); record_damage_kills(0.3f, 0, 1, M.me, 1); }
            set_cur_player(prev);
        }
    }
    fclose(f);
    remove(path);
}

/* ---- the per-tick work ---- */
static void applyClient(uint64_t now)
{
    int k;
    int fresh = M.haveSnap && now - M.lastSnapRx < 500000;
    for (k = 0; k < M.n; k++) {
        struct player *p = PL(k);
        if (!p) continue;
        if (k != M.me) {
            if (!fresh) memset(&M.pad[k], 0, sizeof M.pad[k]);
            if (M.pose[k].valid && fresh && !p->bonddead) {
                float err = placePlayer(k, M.pose[k].x, M.pose[k].y, M.pose[k].z, 0);
                aimPlayer(k, M.pose[k].theta, M.pose[k].verta);
                if (err > M.statErrMax) M.statErrMax = err;
                M.statErrSum += err; M.statErrN++;
            }
        }
        if (!M.haveSnap) continue;
        if (M.health[k] != M.lastHealth[k] || k != M.me) p->bondhealth = M.health[k] / 200.0f;
        if (M.armour[k] != M.lastArmour[k] || k != M.me) p->bondarmour = M.armour[k] / 200.0f;
        M.lastHealth[k] = M.health[k]; M.lastArmour[k] = M.armour[k];
        if (k == M.me) {
            /* own player: edges only, so a local respawn is not undone by a snapshot from before the host saw it */
            if (M.dead[k] && !M.prevDead[k] && !p->bonddead) killPlayer(k);
            else if (!M.dead[k] && M.prevDead[k] && p->bonddead) respawnPlayer(k);
        } else if (M.dead[k] && !p->bonddead) killPlayer(k);
        /* a puppet that is alive on the host but still dead here: the death screen of a puppet never gets its
         * respawn button press in time, so respawn it explicitly (the pose snap puts it in the right place) */
        if (k != M.me && !M.dead[k] && p->bonddead && fresh) { respawnPlayer(k); M.pose[k].at = now; }
        M.prevDead[k] = M.dead[k];
    }
    if (M.haveSnap) {
        int j;
        for (k = 0; k < M.n; k++) for (j = 0; j < M.n; j++) g_playerPlayerData[k].kill_counts[j] = M.kills[k][j];
    }
}

static void applyHost(uint64_t now)
{
    int k;
    for (k = 0; k < M.n; k++) {
        struct player *p = PL(k);
        if (!p || k == M.me) continue;
        if (M.pad[k].at && now - M.pad[k].at >= PAD_STALE_US) memset(&M.pad[k], 0, sizeof M.pad[k]);
        if (M.pose[k].valid && now - M.pose[k].at < 1500000) {
            if (!p->bonddead) {
                float err = placePlayer(k, M.pose[k].x, M.pose[k].y, M.pose[k].z, 0);
                aimPlayer(k, M.pose[k].theta, M.pose[k].verta);
                if (err > M.statErrMax) M.statErrMax = err;
                M.statErrSum += err; M.statErrN++;
            }
            /* a player who has respawned here but is still dead (or dying) on its own machine cannot be hurt again */
            p->cheatBondInvincible = (M.pose[k].flags & 1) ? 1 : 0;
        }
    }
}

static void statsTick(uint64_t now)
{
    NetStats ns;
    double dt;
    if (!M.logOn || now - M.statAt < 5000000) return;
    dt = (now - M.statAt) / 1e6;
    netGetStats(&ns);
    sysLogPrintf(LOG_NOTE, "netstat: %s p%d  up %.2f KB/s down %.2f KB/s  snap rx %.1f/s tx %.1f/s  in rx %.1f/s tx %.1f/s  "
                 "puppet err avg %.1f max %.1f  tick %.0f us  rtt %u ms  txq %d",
                 M.isHost ? "host" : "client", M.me,
                 (ns.txBytes - M.statBytesTx0) / 1024.0 / dt, (ns.rxBytes - M.statBytesRx0) / 1024.0 / dt,
                 M.statSnapRx / dt, M.statSnapTx / dt, M.statInRx / dt, M.statInTx / dt,
                 M.statErrN ? M.statErrSum / M.statErrN : 0.0f, M.statErrMax,
                 M.statTickN ? (double)M.statTickUs / M.statTickN : 0.0, ns.rttMs, netTxQueued());
    M.statBytesTx0 = (uint32_t)ns.txBytes; M.statBytesRx0 = (uint32_t)ns.rxBytes;
    M.statSnapRx = M.statSnapTx = M.statInRx = M.statInTx = 0;
    M.statErrMax = 0; M.statErrSum = 0; M.statErrN = 0;
    M.statTickUs = M.statTickN = 0;
    M.statAt = now;
}

static void matchTick(void)
{
    uint64_t t0 = netNowUs(), now = t0;
    int live;

    if (M.phase == 1 && !M.begun) {
        if (current_menu == MENU_RUN_STAGE_ID) { /* a stage is already running (should not happen) */ }
        beginEngine();
        return;
    }
    live = stageLive();
    if (M.phase == 1) {
        if (!live) return;
        /* the stage is up: online rules */
        M.phase = 2; M.wasLive = 1;
        if (!M.isHost) { lvlSetMpTime(0); lvlSetMpPoint(0); }   /* only the host ends the match */
        sysLogPrintf(LOG_NOTE, "netmatch: stage live, %d players, I am player %d%s", M.n, M.me, M.isHost ? " (host)" : "");
        M.lastSend = M.lastSnap = now;
        M.pose[M.me].valid = 0;
    }
    if (!live) {
        /* the stage was left (end of match, quit, error) */
        if (M.wasLive) {
            M.phase = 0; s_matchFlag = 0; M.finished = 1;
            netSetMatchSink(NULL);
            sysLogPrintf(LOG_NOTE, "netmatch: left the stage");
        }
        return;
    }

    /* without the server nobody can reach anybody: leave the stage, the lobby code then shows the connection error */
    if (M.phase == 2 && !g_gameOverFlag && netState() != NETC_ONLINE && !getenv("GE_NET_LOCALTEST")) {
        netMatchAbort("The connection to the server was lost.");
        return;
    }

    /* the server ended the match under us: the host left, or everyone else did */
    if (netTakeEnded() && M.phase == 2 && !g_gameOverFlag) {
        netMatchAbort(M.isHost ? "Everyone else left the game." : "The host left the game.");
        return;
    }

    /* no pause online: the others keep playing */
    if (!g_gameOverFlag) { g_pausedFlag = 0; lvlSetControlsLockedFlag(0); }

    if (M.isHost) {
        applyHost(now);
        if (now - M.lastSnap >= SNAP_INTERVAL_US) { M.lastSnap = now; sendSnap(now); }
        if (g_gameOverFlag && !M.endSent) {
            uint8_t e[2] = { PKT_END, 0 };
            sendSnap(now);
            netSendBcast(e, 2);
            M.endSent = 1; M.phase = 3;
        }
    } else {
        applyClient(now);
        if (now - M.lastSend >= SEND_INTERVAL_US) { M.lastSend = now; sendInput(now); }
        if (M.endRx && !g_gameOverFlag) { mpCalculateAwards(0); M.phase = 3; }
        if (g_gameOverFlag) M.phase = 3;
    }
    if (M.phase == 3) {
        /* leave when the local player has pressed through the score screen */
        struct player *me = PL(M.me);
        if (me && me->mpmenumode == MENU_FINISHED) bossSetLoadedStage(LEVELID_TITLE);
    }
    debugCommands();
    M.statTickUs += netNowUs() - t0; M.statTickN++;
    statsTick(now);
}

/* ---- the tick hook ---- */
void netGameTick(void)
{
    static int inited;
    if (!inited) { inited = 1; }
    if (!netUiEnabled()) return;
    netPump();
    if (M.phase) matchTick();
    netUiTick();
    netFlush();
}
