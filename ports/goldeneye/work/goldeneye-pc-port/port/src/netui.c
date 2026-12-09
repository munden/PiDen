/*
 * Online lobby screen. Port-layer only: an overlay drawn with the game's own text and rectangle helpers (same
 * technique as optionsoverlay.c), controller driven. Entered from the main folder menu (MENU_MODE_SELECT) with the
 * Y button when GE_NET_HOST is set; the screen then owns the controller until it is left with B.
 *
 * States: CONNECTING, ERROR, LIST (open games), CREATE (new game form), LOBBY (players, settings, ready), STARTING.
 * See docs/online.md.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include <PR/ultratypes.h>
#ifndef _SHIFTL
#define _SHIFTL(v, s, w) ((u32)(((u32)(v) & ((0x01 << (w)) - 1)) << (s)))
#define _SHIFTR(v, s, w) ((u32)(((u32)(v) >> (s)) & ((0x01 << (w)) - 1)))
#endif
#include <PR/gbi.h>

#include "system.h"
#include "input.h"
#include "net.h"
#include "netmatch.h"

struct font;
struct fontchar;
extern struct font     *ptrFontBankGothic;
extern struct fontchar *ptrFontBankGothicChars;
extern Gfx  *microcode_constructor(Gfx *gdl);
extern Gfx  *textRender(Gfx *gdl, s32 *x, s32 *y, char *text, struct fontchar *chars,
                        struct font *font, u32 colour, s32 width, s32 height,
                        u32 yOffset, s32 lineheight);
extern void  textMeasure(s32 *textheight, s32 *textwidth, char *text,
                         struct fontchar *chars, struct font *font, s32 lineheight);
extern s16   viGetX(void);
extern s16   viGetY(void);
extern int   current_menu;
extern s32   gamemode;
extern void  frontChangeMenu(int menu, s32 reload);

#define MENU_MODE_SELECT_ID 6
#define MENU_MP_OPTIONS_ID  14

enum { UI_OFF = 0, UI_CONNECTING, UI_ERROR, UI_LIST, UI_CREATE, UI_LOBBY, UI_STARTING };

#define BTN_A 1
#define BTN_B 2
#define BTN_X 4
#define BTN_Y 8
#define BTN_START 128
#define BTN_UP 256
#define BTN_DOWN 512
#define BTN_LEFT 1024
#define BTN_RIGHT 2048

static struct {
    int      state;
    int      sel, scroll;
    char     name[NET_NAME_LEN];
    char     host[128];
    int      port;
    char     msg[160];              /* toast */
    uint64_t msgUntil;
    int      msgBad;
    NetSettings set;                /* settings being edited (create) or shown (lobby) */
    int      createMax;
    int      lobbyRow;
    int      prevHost;
    uint64_t lastList, openedAt, lastSettingsTx;
    uint32_t seenLobbySerial, seenListSerial;
    int      wasOnline;
    int      ready;
    int      autoMode;              /* 0, 1 host, 2 join (GE_NET_AUTO) */
    int      autoN;
    int      autoDone;
    int      autoOpen;
    int      matchStartedAt;
    uint32_t prevBtn;
    uint64_t holdAt[16];
    int      errKind;
    char     errText[160];
    int      lobbyHostGone;
    int      inited;
    int      fullErr;               /* ERROR text is a full screen state */
} U;

#define UI_BUF_CMDS 6144
static Gfx s_buf[2][UI_BUF_CMDS];
static int s_cur;
static Gfx *s_ready;               /* last completed display list, NULL = nothing to draw */

int netUiEnabled(void)
{
    static int en = -1;
    if (en < 0) { const char *h = getenv("GE_NET_HOST"); en = (h && *h) ? 1 : 0; }
    return en;
}
int netUiIsOpen(void) { return U.state != UI_OFF && !(U.state == UI_STARTING && netMatchPhase() >= 2); }

static void toast(int bad, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(U.msg, sizeof U.msg, fmt, ap);
    va_end(ap);
    U.msgBad = bad;
    U.msgUntil = netNowUs() + 6000000;
}

static int envInt(const char *s)
{
    int v = 0, neg = 0;
    if (!s) return 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

static void initOnce(void)
{
    const char *e;
    if (U.inited) return;
    U.inited = 1;
    e = getenv("PIDEN_PLAYER_NAME");
    snprintf(U.name, sizeof U.name, "%s", (e && *e) ? e : "PLAYER");
    U.name[15] = 0;
    e = getenv("GE_NET_HOST");
    snprintf(U.host, sizeof U.host, "%s", (e && *e) ? e : "pi.munden.org");
    e = getenv("GE_NET_PORT");
    U.port = (e && envInt(e) > 0) ? envInt(e) : 27007;
    e = getenv("GE_NET_AUTO");
    if (e && !strcmp(e, "host")) U.autoMode = 1;
    if (e && !strcmp(e, "join")) U.autoMode = 2;
    e = getenv("GE_NET_AUTO_N");
    U.autoN = (e && envInt(e) >= 2) ? envInt(e) : 2;
    U.autoOpen = getenv("GE_NET_AUTOOPEN") != NULL || U.autoMode;
    netSettingsDefault(&U.set);
    e = getenv("GE_NET_AUTO_STAGE");
    if (e && envInt(e) >= NETSET_STAGE_MIN && envInt(e) <= NETSET_STAGE_MAX) U.set.stage = (uint8_t)envInt(e);
    e = getenv("GE_NET_AUTO_LENGTH");
    if (e && envInt(e) >= 0 && envInt(e) <= NETSET_LEN_MAX) U.set.length = (uint8_t)envInt(e);
    U.createMax = 2;
}

void netUiOpen(void)
{
    initOnce();
    if (U.state != UI_OFF) return;
    U.sel = 0; U.scroll = 0; U.msg[0] = 0; U.ready = 0;
    U.state = UI_CONNECTING;
    U.openedAt = netNowUs();
    netStart(U.host, U.port, U.name);
}

static void toMenu(void)
{
    /* after a match the engine drops us into its multiplayer options; our entry is the folder menu */
    if (current_menu == MENU_MP_OPTIONS_ID) { gamemode = 0; frontChangeMenu(MENU_MODE_SELECT_ID, 1); }
}

void netUiClose(void)
{
    if (U.state == UI_OFF) return;
    if (netLobby()->valid) netSendLeave();
    netStop();
    U.state = UI_OFF;
    s_ready = NULL;
}

/* ---- input ---- */
static uint32_t readButtons(void)
{
    uint32_t b = 0;
    const Uint8 *ks = SDL_GetKeyboardState(NULL);
    int i;
    static const struct { SDL_GameControllerButton g; uint32_t bit; } map[] = {
        { SDL_CONTROLLER_BUTTON_A, BTN_A }, { SDL_CONTROLLER_BUTTON_B, BTN_B }, { SDL_CONTROLLER_BUTTON_X, BTN_X },
        { SDL_CONTROLLER_BUTTON_Y, BTN_Y }, { SDL_CONTROLLER_BUTTON_START, BTN_START },
        { SDL_CONTROLLER_BUTTON_DPAD_UP, BTN_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, BTN_DOWN },
        { SDL_CONTROLLER_BUTTON_DPAD_LEFT, BTN_LEFT }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, BTN_RIGHT },
    };
    for (i = 0; i < 4; i++) {
        size_t k;
        for (k = 0; k < sizeof map / sizeof map[0]; k++) if (inputPadButton(i, map[k].g)) b |= map[k].bit;
        if (inputPadAxis(i, SDL_CONTROLLER_AXIS_LEFTY) < -16000) b |= BTN_UP;
        if (inputPadAxis(i, SDL_CONTROLLER_AXIS_LEFTY) > 16000) b |= BTN_DOWN;
        if (inputPadAxis(i, SDL_CONTROLLER_AXIS_LEFTX) < -16000) b |= BTN_LEFT;
        if (inputPadAxis(i, SDL_CONTROLLER_AXIS_LEFTX) > 16000) b |= BTN_RIGHT;
    }
    if (ks[SDL_SCANCODE_UP]) b |= BTN_UP;
    if (ks[SDL_SCANCODE_DOWN]) b |= BTN_DOWN;
    if (ks[SDL_SCANCODE_LEFT]) b |= BTN_LEFT;
    if (ks[SDL_SCANCODE_RIGHT]) b |= BTN_RIGHT;
    if (ks[SDL_SCANCODE_RETURN]) b |= BTN_A;
    if (ks[SDL_SCANCODE_ESCAPE] || ks[SDL_SCANCODE_BACKSPACE]) b |= BTN_B;
    if (ks[SDL_SCANCODE_N]) b |= BTN_X;
    if (ks[SDL_SCANCODE_R]) b |= BTN_Y;
    if (ks[SDL_SCANCODE_TAB]) b |= BTN_START;
    return b;
}

/* edge + auto-repeat for the d-pad */
static uint32_t pressedEdges(uint32_t now)
{
    uint64_t t = netNowUs();
    uint32_t e = now & ~U.prevBtn;
    int i;
    for (i = 8; i < 12; i++) {
        uint32_t bit = 1u << i;
        if (!(now & bit)) { U.holdAt[i] = 0; continue; }
        if (e & bit) { U.holdAt[i] = t + 400000; continue; }
        if (U.holdAt[i] && t >= U.holdAt[i]) { e |= bit; U.holdAt[i] = t + 110000; }
    }
    U.prevBtn = now;
    return e;
}

/* ---- settings editing ---- */
static int stageOk(int stage, int players) { return netSettingsStageMaxPlayers(stage) >= players; }

static void stepStage(NetSettings *s, int dir, int players)
{
    int i, v = s->stage;
    for (i = 0; i < NETSET_STAGE_MAX; i++) {
        v += dir;
        if (v > NETSET_STAGE_MAX) v = NETSET_STAGE_MIN;
        if (v < NETSET_STAGE_MIN) v = NETSET_STAGE_MAX;
        if (stageOk(v, players)) { s->stage = (uint8_t)v; return; }
    }
}

static void stepSetting(NetSettings *s, int row, int dir, int players)
{
    switch (row) {
    case 0: stepStage(s, dir, players); break;
    case 1: s->length = (uint8_t)((s->length + NETSET_LEN_MAX + 1 + dir) % (NETSET_LEN_MAX + 1)); break;
    case 2: s->weapons = (uint8_t)((s->weapons + NETSET_WEAPONS_N + dir) % NETSET_WEAPONS_N); break;
    case 3: s->health = (uint8_t)((s->health + NETSET_HEALTH_N + dir) % NETSET_HEALTH_N); break;
    default: break;
    }
}

static void sendSettings(void)
{
    netSendSettings((const uint8_t *)&U.set, sizeof U.set);
}

static void goError(const char *text, int kind)
{
    snprintf(U.errText, sizeof U.errText, "%s", text);
    U.errKind = kind;
    U.state = UI_ERROR;
}

/* ---- state machine ---- */
static void tickLogic(uint32_t edges)
{
    int ns = netPump();
    uint64_t now = netNowUs();
    int srvCode = 0; char srvText[96];

    if (U.state == UI_STARTING) {
        /* the match runs; netmatch hands control back when the stage is left */
        if (netMatchTakeFinished()) {
            const char *why = netMatchEndReason();
            toMenu();
            if (netState() != NETC_ONLINE) { goError(netErrorText()[0] ? netErrorText() : "The connection to the server was lost.", NETE_UNREACHABLE); return; }
            if (netLobby()->hostSlot == netLobby()->yourSlot && netLobby()->state == 1) netSendEnd();
            U.state = netLobby()->valid ? UI_LOBBY : UI_LIST;
            U.ready = 0;
            if (why && why[0]) toast(1, "%s", why);
            else toast(0, "The match is over.");
            netSendList();
        }
        return;
    }

    if (ns == NETC_ERROR && U.state != UI_ERROR) {
        const char *t = netErrorText();
        int k = netErrorKind();
        if (U.state == UI_LOBBY || U.state == UI_LIST || U.state == UI_CREATE)
            snprintf(U.errText, sizeof U.errText, "%s", t[0] ? t : "The connection to the server was lost.");
        else snprintf(U.errText, sizeof U.errText, "%s", t[0] ? t : "Cannot reach the server.");
        U.errKind = k;
        U.state = UI_ERROR;
        U.ready = 0;
    }
    if (U.state == UI_ERROR) {
        if (edges & BTN_B) { netUiClose(); return; }
        if (edges & (BTN_A | BTN_Y)) { U.state = UI_CONNECTING; U.openedAt = now; U.msg[0] = 0; netStart(U.host, U.port, U.name); }
        return;
    }
    if (U.state == UI_CONNECTING) {
        if (ns == NETC_ONLINE) {
            U.state = UI_LIST; U.sel = 0; U.scroll = 0; netSendList(); U.lastList = now;
            if (U.autoMode == 1) { U.createMax = U.autoN; U.set.stage = U.set.stage; netSendCreate(U.autoN, "AUTO GAME"); }
        }
        if (edges & BTN_B) netUiClose();
        return;
    }

    while (netTakeServerError(&srvCode, srvText, sizeof srvText)) {
        const char *m = srvText;
        switch (srvCode) {
        case 4: m = "That game no longer exists."; break;
        case 5: m = "That game is full."; break;
        case 6: m = "That match has already started."; break;
        case 7: m = "Not allowed."; break;
        case 8: m = "The server has too many games. Try again later."; break;
        case 9: m = "Slow down: too many requests."; break;
        default: break;
        }
        toast(1, "%s", m);
        netSendList();
    }
}

static NetStart s_start;
static int s_haveStart;

static void tickStart(void)
{
    if (!s_haveStart && netTakeStart(&s_start)) s_haveStart = 1;
    if (s_haveStart) {
        NetSettings ns;
        s_haveStart = 0;
        memset(&ns, 0, sizeof ns);
        if (s_start.settingsLen >= sizeof ns) memcpy(&ns, s_start.settings, sizeof ns);
        if (!netSettingsValid(&ns, s_start.players)) {
            toast(1, "The host's settings do not match this version of the game.");
            netSendLeave();
            U.state = UI_LIST; netSendList();
            return;
        }
        netMatchBegin(&s_start);
        U.state = UI_STARTING;
    }
}

static void tickScreens(uint32_t edges)
{
    int n, i;
    const NetLobby *lob;
    uint64_t now = netNowUs();
    const NetLobbyInfo *li;

    if (U.state == UI_LIST || U.state == UI_CREATE || U.state == UI_LOBBY) {
        lob = netLobby();
        if (lob->valid && U.state != UI_LOBBY) {
            /* we created or joined a game */
            U.state = UI_LOBBY; U.lobbyRow = 0; U.ready = 0;
            if (lob->hostSlot == lob->yourSlot) {
                U.set.length = U.set.length; sendSettings();
            }
        }
        if (lob->valid && U.state == UI_LOBBY) {
            if (U.prevHost >= 0 && U.prevHost != lob->hostSlot && lob->hostSlot == lob->yourSlot) {
                toast(0, "The host left. You are the host now.");
                sendSettings();
            }
            U.prevHost = lob->hostSlot;
        } else U.prevHost = -1;
        if (!lob->valid && U.state == UI_LOBBY) {
            U.state = UI_LIST; U.ready = 0; netSendList(); U.lastList = now;
            toast(1, "The game was closed.");
        }
    }

    switch (U.state) {
    case UI_LIST:
        li = netLobbies(&n);
        if (getenv("GE_NET_TEST_FLOOD")) {   /* test hook: hammer the server so it kicks us (flood-limit screen) */
            static int flooded;
            if (!flooded) { int k; flooded = 1; for (k = 0; k < 400; k++) netSendList(); }
        }
        if (now - U.lastList > 3000000) { netSendList(); U.lastList = now; }
        if (n > 0) {
            if (edges & BTN_DOWN) U.sel = (U.sel + 1) % n;
            if (edges & BTN_UP) U.sel = (U.sel + n - 1) % n;
        } else U.sel = 0;
        if (U.sel >= n) U.sel = n ? n - 1 : 0;
        if (edges & BTN_Y) { netSendList(); U.lastList = now; toast(0, "Refreshed."); }
        if ((edges & BTN_A) && n > 0) {
            if (li[U.sel].state != 0) toast(1, "That match has already started.");
            else if (li[U.sel].players >= li[U.sel].max) toast(1, "That game is full.");
            else netSendJoin(li[U.sel].id);
        }
        if (U.autoMode == 2 && n > 0 && li[0].state == 0) netSendJoin(li[0].id);
        if (edges & BTN_X) { U.state = UI_CREATE; U.sel = 0; U.createMax = 2; if (!stageOk(U.set.stage, 2)) U.set.stage = 1; }
        if (edges & BTN_B) { netUiClose(); }
        break;
    case UI_CREATE:
        if (edges & BTN_DOWN) U.sel = (U.sel + 1) % 5;
        if (edges & BTN_UP) U.sel = (U.sel + 4) % 5;
        if (edges & (BTN_LEFT | BTN_RIGHT)) {
            int dir = (edges & BTN_RIGHT) ? 1 : -1;
            if (U.sel == 0) {
                U.createMax += dir;
                if (U.createMax < 2) U.createMax = 4;
                if (U.createMax > 4) U.createMax = 2;
                if (!stageOk(U.set.stage, U.createMax)) stepStage(&U.set, 1, U.createMax);
            } else stepSetting(&U.set, U.sel - 1, dir, U.createMax);
        }
        if (edges & BTN_A) {
            char title[NET_TITLE_LEN + 1];
            snprintf(title, sizeof title, "%s's game", U.name);
            netSendCreate(U.createMax, title);
        }
        if (edges & BTN_B) { U.state = UI_LIST; U.sel = 0; netSendList(); }
        break;
    case UI_LOBBY: {
        int amHost;
        lob = netLobby();
        amHost = lob->valid && lob->hostSlot == lob->yourSlot;
        /* show what the host chose */
        if (!amHost && lob->settingsLen >= sizeof U.set) memcpy(&U.set, lob->settings, sizeof U.set);
        if (amHost) {
            if (edges & BTN_DOWN) U.lobbyRow = (U.lobbyRow + 1) % 4;
            if (edges & BTN_UP) U.lobbyRow = (U.lobbyRow + 3) % 4;
            if (edges & (BTN_LEFT | BTN_RIGHT)) {
                stepSetting(&U.set, U.lobbyRow, (edges & BTN_RIGHT) ? 1 : -1, lob->max);
                sendSettings();
            }
        } else if (edges & (BTN_A)) {
            U.ready = !U.ready;
            netSendReady(U.ready);
        }
        if (amHost && (edges & (BTN_START | BTN_Y | BTN_A))) {
            int readyCount = 0, others = 0;
            for (i = 0; i < lob->n; i++) if (lob->m[i].slot != lob->yourSlot) { others++; if (lob->m[i].ready) readyCount++; }
            if (others == 0) toast(1, "Nobody has joined yet.");
            else if (readyCount != others) toast(1, "Everyone must be ready first.");
            else netSendStart();
        }
        if (U.autoMode == 1 && amHost) {
            int readyCount = 0, others = 0;
            for (i = 0; i < lob->n; i++) if (lob->m[i].slot != lob->yourSlot) { others++; if (lob->m[i].ready) readyCount++; }
            if (others >= U.autoN - 1 && readyCount == others && !U.autoDone) { U.autoDone = 1; netSendStart(); }
        }
        if (U.autoMode == 2 && !U.ready && !amHost) { U.ready = 1; netSendReady(1); }
        if (edges & BTN_B) { netSendLeave(); U.state = UI_LIST; U.ready = 0; netSendList(); U.lastList = now; }
        break; }
    default: break;
    }
}

/* ---- drawing ---- */
static Gfx *fillRect(Gfx *gdl, s32 x0, s32 y0, s32 x1, s32 y1, u8 r, u8 g, u8 b, u8 a)
{
    gDPSetRenderMode(gdl++, G_RM_XLU_SURF, G_RM_XLU_SURF2);
    gDPSetCombineMode(gdl++, G_CC_PRIMITIVE, G_CC_PRIMITIVE);
    gDPSetPrimColor(gdl++, 0, 0, r, g, b, a);
    gDPFillRectangle(gdl++, x0, y0, x1, y1);
    return gdl;
}
static Gfx *drawText(Gfx *gdl, s32 x, s32 y, const char *str, u32 colour)
{
    s32 px = x, py = y;
    return textRender(gdl, &px, &py, (char *)str, ptrFontBankGothicChars, ptrFontBankGothic, colour, viGetX(), viGetY(), 0, 0);
}
static s32 measure(const char *str)
{
    s32 h = 0, w = 0;
    textMeasure(&h, &w, (char *)str, ptrFontBankGothicChars, ptrFontBankGothic, 0);
    return w;
}
static Gfx *drawTextR(Gfx *gdl, s32 xr, s32 y, const char *s, u32 c) { return drawText(gdl, xr - measure(s), y, s, c); }
static Gfx *drawTextC(Gfx *gdl, s32 cx, s32 y, const char *s, u32 c) { return drawText(gdl, cx - measure(s) / 2, y, s, c); }

#define COL_TEXT   0xe8eef2ffu
#define COL_DIM    0x8fa3adffu
#define COL_ACC    0x62f4c7ffu
#define COL_BAD    0xff8f7fffu
#define COL_GOLD   0xe9c46aff
#define COL_GOOD   0x9be08aff

/* rows (rects are drawn first, text after microcode_constructor, like optionsoverlay.c) */
typedef struct { int y; int sel; } RowRect;

static Gfx *drawFrame(Gfx *g, int W, int H, const char *title, const char *right)
{
    g = fillRect(g, 0, 0, W, H, 0, 0, 0, 170);
    g = fillRect(g, 8, 6, W - 8, H - 6, 9, 14, 20, 242);
    g = fillRect(g, 8, 6, W - 8, 26, 15, 25, 34, 250);
    g = fillRect(g, 8, 27, W - 8, 28, 70, 215, 190, 235);
    g = fillRect(g, 8, H - 26, W - 8, H - 6, 12, 20, 28, 250);
    (void)title; (void)right;
    return g;
}

static const char *stateWord(int s) { return s == 0 ? "OPEN" : "PLAYING"; }

static void build(void)
{
    Gfx *g = s_buf[s_cur];
    const int W = viGetX(), H = viGetY();
    const int LH = 17, X0 = 18, Y0 = 36;
    char line[160];
    int i, n;
    uint64_t now = netNowUs();
    const NetLobby *lob = netLobby();
    const NetLobbyInfo *li;
    const char *foot = "";
    int bodyRows = (H - Y0 - 34) / LH;
    NetStats st;

    gDPPipeSync(g++);
    gDPSetCycleType(g++, G_CYC_1CYCLE);
    gDPSetTexturePersp(g++, G_TP_NONE);
    gDPSetScissor(g++, G_SC_NON_INTERLACE, 0, 0, W, H);

    g = drawFrame(g, W, H, "ONLINE", "");

    /* pass 1: row backgrounds */
    switch (U.state) {
    case UI_LIST:
        li = netLobbies(&n);
        for (i = 0; i < n && i < bodyRows; i++)
            g = fillRect(g, 14, Y0 + i * LH - 2, W - 14, Y0 + i * LH + LH - 4, i == U.sel ? 27 : 15, i == U.sel ? 51 : 27, i == U.sel ? 58 : 35, 235);
        break;
    case UI_CREATE:
        for (i = 0; i < 5; i++)
            g = fillRect(g, 14, Y0 + i * LH - 2, W - 14, Y0 + i * LH + LH - 4, i == U.sel ? 27 : 15, i == U.sel ? 51 : 27, i == U.sel ? 58 : 35, 235);
        break;
    case UI_LOBBY: {
        int amHost = lob->valid && lob->hostSlot == lob->yourSlot;
        for (i = 0; i < 4; i++) {
            int sel = amHost && i == U.lobbyRow;
            g = fillRect(g, 14, Y0 + 5 * LH + i * LH - 2, W - 14, Y0 + 5 * LH + i * LH + LH - 4, sel ? 27 : 15, sel ? 51 : 27, sel ? 58 : 35, 235);
        }
        break; }
    default: break;
    }

    g = microcode_constructor(g);

    netGetStats(&st);
    g = drawText(g, X0, 9, "ONLINE", COL_ACC);
    snprintf(line, sizeof line, "%s:%d", U.host, U.port);
    g = drawTextR(g, W - 16, 9, line, COL_DIM);

    switch (U.state) {
    case UI_CONNECTING: {
        int dots = (int)((now / 400000) % 4);
        snprintf(line, sizeof line, "Connecting to %s%.*s", U.host, dots, "...");
        g = drawTextC(g, W / 2, H / 2 - 14, line, COL_TEXT);
        g = drawTextC(g, W / 2, H / 2 + 6, "Playing as", COL_DIM);
        g = drawTextC(g, W / 2, H / 2 + 22, U.name, COL_ACC);
        foot = "B  CANCEL";
        break; }
    case UI_ERROR: {
        const char *head = U.errKind == NETE_VERSION ? "Version mismatch" : U.errKind == NETE_FLOOD ? "Kicked by the server" :
                           U.errKind == NETE_FULL ? "Server full" :
                           U.errKind == NETE_UNREACHABLE ? "Cannot reach the server" : "Connection lost";
        g = drawTextC(g, W / 2, H / 2 - 40, head, COL_BAD);
        g = drawTextC(g, W / 2, H / 2 - 16, U.errText, COL_TEXT);
        if (U.errKind == NETE_VERSION) g = drawTextC(g, W / 2, H / 2 + 4, "Update both games to the same release.", COL_DIM);
        else if (U.errKind == NETE_FLOOD) g = drawTextC(g, W / 2, H / 2 + 4, "Wait a moment and try again.", COL_DIM);
        else g = drawTextC(g, W / 2, H / 2 + 4, "Check the network and the server address above.", COL_DIM);
        foot = "A  RETRY      B  BACK";
        break; }
    case UI_LIST:
        li = netLobbies(&n);
        snprintf(line, sizeof line, "OPEN GAMES  (%d)", n);
        g = drawText(g, X0, 9 + 0, "", COL_DIM);
        g = drawTextC(g, W / 2, 9, line, COL_TEXT);
        if (n == 0) {
            g = drawTextC(g, W / 2, Y0 + 22, "No open games.", COL_TEXT);
            g = drawTextC(g, W / 2, Y0 + 22 + LH, "Press X to create one.", COL_ACC);
            snprintf(line, sizeof line, "Only players on this version are listed (build %08x).", netBuildId());
            g = drawTextC(g, W / 2, Y0 + 22 + 3 * LH, line, COL_DIM);
        }
        for (i = 0; i < n && i < bodyRows; i++) {
            int y = Y0 + i * LH;
            u32 c = i == U.sel ? 0xffffffffu : COL_TEXT;
            g = drawText(g, X0, y, li[i].title, c);
            g = drawText(g, X0 + (W * 42) / 100, y, li[i].host, COL_DIM);
            snprintf(line, sizeof line, "%d/%d", li[i].players, li[i].max);
            g = drawTextR(g, W - 100, y, line, c);
            g = drawTextR(g, W - 18, y, stateWord(li[i].state), li[i].state ? COL_GOLD : COL_GOOD);
        }
        foot = "A JOIN    X CREATE    Y REFRESH    B BACK";
        break;
    case UI_CREATE: {
        char v[64];
        g = drawTextC(g, W / 2, 9, "CREATE GAME", COL_TEXT);
        for (i = 0; i < 5; i++) {
            int y = Y0 + i * LH;
            u32 c = i == U.sel ? 0xffffffffu : COL_TEXT;
            static const char *lab[5] = { "PLAYERS", "LEVEL", "LENGTH", "WEAPONS", "HEALTH" };
            g = drawText(g, X0, y, lab[i], c);
            switch (i) {
            case 0: snprintf(v, sizeof v, "< %d >", U.createMax); break;
            case 1: snprintf(v, sizeof v, "< %s >", netSettingsStageName(U.set.stage)); break;
            case 2: snprintf(v, sizeof v, "< %s >", netSettingsLengthName(U.set.length)); break;
            case 3: snprintf(v, sizeof v, "< %s >", netSettingsWeaponName(U.set.weapons)); break;
            default: snprintf(v, sizeof v, "< %s >", netSettingsHealthName(U.set.health)); break;
            }
            g = drawTextR(g, W - 20, y, v, c);
        }
        snprintf(line, sizeof line, "Title: %s's game", U.name);
        g = drawText(g, X0, Y0 + 5 * LH + 6, line, COL_DIM);
        g = drawText(g, X0, Y0 + 6 * LH + 6, "Deathmatch. Everyone sees only their own view.", COL_DIM);
        foot = "A CREATE    LEFT/RIGHT CHANGE    B BACK";
        break; }
    case UI_LOBBY: {
        char v[64];
        int amHost = lob->valid && lob->hostSlot == lob->yourSlot;
        int readyCount = 0, others = 0;
        snprintf(line, sizeof line, "GAME  %d/%d players", lob->n, lob->max);
        g = drawTextC(g, W / 2, 9, line, COL_TEXT);
        for (i = 0; i < lob->n; i++) {
            int y = Y0 + i * LH;
            int isHost = lob->m[i].slot == lob->hostSlot;
            int me = lob->m[i].slot == lob->yourSlot;
            g = drawText(g, X0, y, lob->m[i].name, me ? 0xffffffffu : COL_TEXT);
            if (me) g = drawText(g, X0 + (W * 40) / 100, y, "YOU", COL_DIM);
            if (isHost) g = drawTextR(g, W - 90, y, "HOST", COL_GOLD);
            else g = drawTextR(g, W - 20, y, lob->m[i].ready ? "READY" : "waiting", lob->m[i].ready ? COL_GOOD : COL_DIM);
            if (!isHost) { others++; if (lob->m[i].ready) readyCount++; }
        }
        for (; i < lob->max; i++) g = drawText(g, X0, Y0 + i * LH, "(open slot)", 0x5b6870ffu);
        for (i = 0; i < 4; i++) {
            int y = Y0 + 5 * LH + i * LH;
            static const char *lab[4] = { "LEVEL", "LENGTH", "WEAPONS", "HEALTH" };
            u32 c = (amHost && i == U.lobbyRow) ? 0xffffffffu : COL_TEXT;
            g = drawText(g, X0, y, lab[i], c);
            switch (i) {
            case 0: snprintf(v, sizeof v, "%s", netSettingsStageName(U.set.stage)); break;
            case 1: snprintf(v, sizeof v, "%s", netSettingsLengthName(U.set.length)); break;
            case 2: snprintf(v, sizeof v, "%s", netSettingsWeaponName(U.set.weapons)); break;
            default: snprintf(v, sizeof v, "%s", netSettingsHealthName(U.set.health)); break;
            }
            if (amHost && i == U.lobbyRow) { char w2[80]; snprintf(w2, sizeof w2, "< %s >", v); g = drawTextR(g, W - 20, y, w2, c); }
            else g = drawTextR(g, W - 20, y, v, c);
        }
        if (amHost) foot = (others > 0 && readyCount == others) ? "START  BEGIN   DPAD  SETTINGS   B LEAVE"
                                                                : "WAITING FOR READY   DPAD  SETTINGS   B LEAVE";
        else foot = U.ready ? "A  NOT READY      B  LEAVE" : "A  READY      B  LEAVE";
        break; }
    case UI_STARTING:
        g = drawTextC(g, W / 2, H / 2 - 8, "Starting the match...", COL_TEXT);
        break;
    default: break;
    }

    if (U.msg[0] && now < U.msgUntil) {
        g = drawTextC(g, W / 2, H - 52, U.msg, U.msgBad ? COL_BAD : COL_ACC);
    }
    g = drawText(g, X0, H - 22, foot, COL_DIM);
    if (netState() == NETC_ONLINE) {
        snprintf(line, sizeof line, "%u ms", st.rttMs);
        g = drawTextR(g, W - 16, H - 22, line, COL_DIM);
    }
    gDPPipeSync(g++);
    gSPEndDisplayList(g++);
    if ((g - s_buf[s_cur]) > UI_BUF_CMDS) sysLogPrintf(LOG_ERROR, "netui: DL overflow");
    s_ready = s_buf[s_cur];
    s_cur ^= 1;
}

void netUiTick(void)
{
    uint32_t btn, edges;
    initOnce();

    /* the entry: Y on the folder menu */
    if (U.state == UI_OFF) {
        if (current_menu == MENU_MODE_SELECT_ID && !netMatchPhase()) {
            uint32_t b = readButtons();
            uint32_t e = b & ~U.prevBtn;
            U.prevBtn = b;
            s_ready = NULL;
            {   /* GE_NET_LOCALTEST=N: start an N player match on this machine alone (debug: engine without network) */
                static int once;
                const char *lt = getenv("GE_NET_LOCALTEST");
                if (lt && envInt(lt) >= 2 && !once) {
                    NetStart st;
                    once = 1;
                    memset(&st, 0, sizeof st);
                    st.players = (uint8_t)envInt(lt); st.yourPlayer = 0; st.hostPlayer = 0; st.seed = 1;
                    netSettingsDefault(&U.set);
                    { const char *e2 = getenv("GE_NET_AUTO_STAGE"); if (e2 && envInt(e2) > 0) U.set.stage = (uint8_t)envInt(e2); }
                    st.settingsLen = sizeof U.set;
                    memcpy(st.settings, &U.set, sizeof U.set);
                    netMatchBegin(&st);
                    U.state = UI_STARTING;
                    return;
                }
            }
            if ((e & BTN_Y) || U.autoOpen) { U.autoOpen = 0; netUiOpen(); U.prevBtn = readButtons(); return; }
            /* a small prompt on the folder menu */
            {
                Gfx *g = s_buf[s_cur];
                const int W = viGetX(), H = viGetY();
                gDPPipeSync(g++);
                gDPSetCycleType(g++, G_CYC_1CYCLE);
                gDPSetTexturePersp(g++, G_TP_NONE);
                gDPSetScissor(g++, G_SC_NON_INTERLACE, 0, 0, W, H);
                g = fillRect(g, W - 118, H - 30, W - 8, H - 10, 9, 14, 20, 215);
                g = microcode_constructor(g);
                g = drawText(g, W - 110, H - 27, "Y  ONLINE", COL_ACC);
                gDPPipeSync(g++);
                gSPEndDisplayList(g++);
                s_ready = s_buf[s_cur];
                s_cur ^= 1;
            }
        } else s_ready = NULL;
        return;
    }

    btn = readButtons();
    edges = pressedEdges(btn);
    if (U.state == UI_STARTING) { tickLogic(0); if (netMatchPhase() >= 2) s_ready = NULL; else build(); return; }
    tickLogic(edges);
    if (U.state == UI_STARTING || U.state == UI_OFF) { if (U.state == UI_OFF) return; build(); return; }
    tickStart();
    if (U.state == UI_STARTING) { build(); return; }
    tickScreens(edges);
    build();
}

void *netUiEmit(void) { return s_ready; }
