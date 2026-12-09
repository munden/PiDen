/* PiDen UI: drawing layer on SDL_Renderer (GLES2 on the Pi). Text is cached as white textures and tinted. */
#include "app.h"

#include <SDL_image.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int UI_H = 720;

static SDL_Window *win;
static SDL_Renderer *ren;
static TTF_Font *fonts[F_COUNT];
static SDL_Texture *rr_tex;
static int g_alpha = 255, g_dx, g_dy;
static int ttf_up, img_up;

static const struct { int size, bold; } fdef[F_COUNT] = {
    {16, 0}, {20, 0}, {24, 0}, {24, 1}, {28, 0}, {28, 1}, {38, 1}, {56, 1}, {92, 1},
};

SDL_Renderer *gfx_ren(void) { return ren; }
SDL_Window *gfx_win(void) { return win; }
void gfx_set_alpha(int a) { g_alpha = a < 0 ? 0 : a > 255 ? 255 : a; }
void gfx_set_offset(int dx, int dy) { g_dx = dx; g_dy = dy; }

/* ---------------------------------------------------------------- text cache */
#define TC_N 640
typedef struct {
    uint64_t h;
    int font, mode, w, hh;
    char *s;
    SDL_Texture *t;
    uint32_t used;
} TEnt;
static TEnt tc[TC_N];
static uint32_t tc_tick;

static uint64_t fnv(const char *s, uint64_t h) {
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ULL; }
    return h;
}

static TTF_Font *font_get(int id) {
    if (id < 0 || id >= F_COUNT) id = F_BODY;
    return fonts[id];
}

static void tc_free_ent(TEnt *e) {
    if (e->t) SDL_DestroyTexture(e->t);
    free(e->s);
    memset(e, 0, sizeof *e);
}

static void tc_clear(void) {
    for (int i = 0; i < TC_N; i++) tc_free_ent(&tc[i]);
}

/* largest prefix (at a UTF-8 boundary) of s that fits maxw together with "..." */
static SDL_Surface *render_ellipsized(TTF_Font *f, const char *s, int maxw) {
    SDL_Color white = {255, 255, 255, 255};
    size_t len = strlen(s);
    int tw = 0;
    if (TTF_SizeUTF8(f, s, &tw, NULL) == 0 && tw <= maxw) return TTF_RenderUTF8_Blended(f, s, white);
    char *tmp = malloc(len + 4);
    size_t *bd = malloc((len + 1) * sizeof *bd);
    if (!tmp || !bd) { free(tmp); free(bd); return NULL; }
    size_t nb = 0;
    for (size_t i = 0; i <= len; i++)
        if (i == len || ((unsigned char)s[i] & 0xC0) != 0x80) bd[nb++] = i;
    size_t lo = 0, hi = nb - 1; /* indices into bd; bd[lo] prefix is known to fit */
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        memcpy(tmp, s, bd[mid]);
        memcpy(tmp + bd[mid], "...", 4);
        if (TTF_SizeUTF8(f, tmp, &tw, NULL) == 0 && tw <= maxw) lo = mid; else hi = mid - 1;
    }
    memcpy(tmp, s, bd[lo]);
    memcpy(tmp + bd[lo], "...", 4);
    SDL_Surface *sf = TTF_RenderUTF8_Blended(f, tmp, white);
    free(tmp);
    free(bd);
    return sf;
}

static TEnt *tc_get(int font, int mode, const char *s) {
    uint64_t h = fnv(s, 1469598103934665603ULL ^ ((uint64_t)font << 40) ^ (uint64_t)(uint32_t)mode);
    int freeslot = -1, lru = 0;
    uint32_t best = 0xFFFFFFFFu;
    tc_tick++;
    for (int i = 0; i < TC_N; i++) {
        TEnt *e = &tc[i];
        if (!e->s) { if (freeslot < 0) freeslot = i; continue; }
        if (e->h == h && e->font == font && e->mode == mode && strcmp(e->s, s) == 0) {
            e->used = tc_tick;
            return e;
        }
        if (e->used < best) { best = e->used; lru = i; }
    }
    int slot = freeslot >= 0 ? freeslot : lru;
    TEnt *e = &tc[slot];
    tc_free_ent(e);
    e->s = strdup(s);
    if (!e->s) return e;
    e->h = h; e->font = font; e->mode = mode; e->used = tc_tick;
    TTF_Font *f = font_get(font);
    SDL_Surface *sf = NULL;
    SDL_Color white = {255, 255, 255, 255};
    if (f) {
        if (mode > 0) sf = TTF_RenderUTF8_Blended_Wrapped(f, s, white, (Uint32)mode);
        else if (mode < 0) sf = render_ellipsized(f, s, -mode);
        else sf = TTF_RenderUTF8_Blended(f, s, white);
    }
    if (sf) {
        e->w = sf->w; e->hh = sf->h;
        e->t = SDL_CreateTextureFromSurface(ren, sf);
        if (e->t) SDL_SetTextureBlendMode(e->t, SDL_BLENDMODE_BLEND);
        SDL_FreeSurface(sf);
    }
    return e;
}

void gfx_text_cache_stats(int *used, int *cap) {
    int n = 0;
    for (int i = 0; i < TC_N; i++) if (tc[i].s) n++;
    if (used) *used = n;
    if (cap) *cap = TC_N;
}

static void tint(SDL_Texture *t, Col c) {
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, (Uint8)(c.a * g_alpha / 255));
}

int gfx_text_w(int font, const char *s) {
    int w = 0;
    TTF_Font *f = font_get(font);
    if (f && s && *s) TTF_SizeUTF8(f, s, &w, NULL);
    return w;
}

int gfx_text_h(int font) {
    TTF_Font *f = font_get(font);
    return f ? TTF_FontLineSkip(f) : 20;
}

int gfx_text(int font, const char *s, int x, int y, Col c, int align, int maxw) {
    if (!s || !*s) return 0;
    TEnt *e = tc_get(font, maxw > 0 ? -maxw : 0, s);
    if (!e->t) return 0;
    int dx = align == AL_CENTER ? x - e->w / 2 : align == AL_RIGHT ? x - e->w : x;
    SDL_Rect d = {dx + g_dx, y + g_dy, e->w, e->hh};
    tint(e->t, c);
    SDL_RenderCopy(ren, e->t, NULL, &d);
    return e->w;
}

int gfx_wrap(int font, const char *s, int x, int y, int w, Col c) {
    if (!s || !*s || w < 8) return 0;
    TEnt *e = tc_get(font, w, s);
    if (!e->t) return 0;
    SDL_Rect d = {x + g_dx, y + g_dy, e->w, e->hh};
    tint(e->t, c);
    SDL_RenderCopy(ren, e->t, NULL, &d);
    return e->hh;
}

int gfx_wrap_h(int font, const char *s, int w) {
    if (!s || !*s || w < 8) return 0;
    TEnt *e = tc_get(font, w, s);
    return e->t ? e->hh : 0;
}

/* ---------------------------------------------------------------- primitives */
static void setcol(Col c) {
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, (Uint8)(c.a * g_alpha / 255));
}

void gfx_fill(int x, int y, int w, int h, Col c) {
    if (w <= 0 || h <= 0) return;
    SDL_Rect r = {x + g_dx, y + g_dy, w, h};
    setcol(c);
    SDL_RenderFillRect(ren, &r);
}

void gfx_line(int x1, int y1, int x2, int y2, Col c) {
    setcol(c);
    SDL_RenderDrawLine(ren, x1 + g_dx, y1 + g_dy, x2 + g_dx, y2 + g_dy);
}

void gfx_rrect(int x, int y, int w, int h, int r, Col c) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0 || !rr_tex) { gfx_fill(x, y, w, h, c); return; }
    tint(rr_tex, c);
    x += g_dx; y += g_dy;
    int xm = x + w - r, ym = y + h - r;
#define P(sx, sy, sw, sh, dx, dy, dw, dh) do { SDL_Rect s_ = {sx, sy, sw, sh}, d_ = {dx, dy, dw, dh}; \
        if (d_.w > 0 && d_.h > 0) SDL_RenderCopy(ren, rr_tex, &s_, &d_); } while (0)
    P(0, 0, 32, 32, x, y, r, r);
    P(32, 0, 1, 32, x + r, y, w - 2 * r, r);
    P(32, 0, 32, 32, xm, y, r, r);
    P(0, 32, 32, 1, x, y + r, r, h - 2 * r);
    P(32, 32, 1, 1, x + r, y + r, w - 2 * r, h - 2 * r);
    P(32, 32, 32, 1, xm, y + r, r, h - 2 * r);
    P(0, 32, 32, 32, x, ym, r, r);
    P(32, 32, 1, 32, x + r, ym, w - 2 * r, r);
    P(32, 32, 32, 32, xm, ym, r, r);
#undef P
}

void gfx_circle(int cx, int cy, int r, Col c) { gfx_rrect(cx - r, cy - r, 2 * r, 2 * r, r, c); }

void gfx_gradient(int x, int y, int w, int h, Col top, Col bot) {
    SDL_Color t = {top.r, top.g, top.b, (Uint8)(top.a * g_alpha / 255)};
    SDL_Color b = {bot.r, bot.g, bot.b, (Uint8)(bot.a * g_alpha / 255)};
    float fx = (float)(x + g_dx), fy = (float)(y + g_dy);
    SDL_Vertex v[4] = {
        {{fx, fy}, t, {0, 0}}, {{fx + w, fy}, t, {0, 0}}, {{fx + w, fy + h}, b, {0, 0}}, {{fx, fy + h}, b, {0, 0}},
    };
    static const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    if (SDL_RenderGeometry(ren, NULL, v, 4, idx, 6) != 0) gfx_fill(x, y, w, h, top);
}

void gfx_clip(int x, int y, int w, int h) {
    SDL_Rect r = {x + g_dx, y + g_dy, w, h};
    SDL_RenderSetClipRect(ren, &r);
}
void gfx_clip_off(void) { SDL_RenderSetClipRect(ren, NULL); }

void gfx_spinner(int cx, int cy, int r, Col c) {
    const int n = 10;
    float head = fmodf((float)SDL_GetTicks() / 1000.0f * 1.3f, 1.0f) * n;
    for (int i = 0; i < n; i++) {
        float ang = (float)i * 6.2831853f / n - 1.5707963f;
        float dist = fmodf(head - (float)i + n, (float)n);
        Col k = c;
        k.a = (Uint8)(c.a * (1.0f - dist / n) * 0.9f + 20);
        gfx_circle(cx + (int)lroundf(cosf(ang) * r), cy + (int)lroundf(sinf(ang) * r), r / 5 + 1, k);
    }
    ui_anim();
}

SDL_Texture *gfx_load_tex(const char *path, int *w, int *h) {
    SDL_Texture *t = IMG_LoadTexture(ren, path);
    if (!t) return NULL;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (w || h) SDL_QueryTexture(t, NULL, NULL, w, h);
    return t;
}

void gfx_tex(SDL_Texture *t, int x, int y, int w, int h, int alpha) {
    if (!t) return;
    SDL_SetTextureColorMod(t, 255, 255, 255);
    SDL_SetTextureAlphaMod(t, (Uint8)(alpha * g_alpha / 255));
    SDL_Rect d = {x + g_dx, y + g_dy, w, h};
    SDL_RenderCopy(ren, t, NULL, &d);
}

/* Writes the render target (call after drawing, before present) as a 24-bit BMP, scaled to out_w wide. */
int gfx_save_bmp(const char *path, int out_w) {
    int ow = 0, oh = 0;
    if (SDL_GetRendererOutputSize(ren, &ow, &oh) != 0 || ow <= 0 || oh <= 0) return -1;
    SDL_Surface *full = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 24, SDL_PIXELFORMAT_BGR24);
    if (!full) return -1;
    int rc = -1;
    if (SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_BGR24, full->pixels, full->pitch) == 0) {
        SDL_Surface *out = full;
        if (out_w > 0 && out_w != ow) {
            int oh2 = (int)((int64_t)oh * out_w / ow);
            if (oh2 < 1) oh2 = 1;
            out = SDL_CreateRGBSurfaceWithFormat(0, out_w, oh2, 24, SDL_PIXELFORMAT_BGR24);
            if (out && SDL_BlitScaled(full, NULL, out, NULL) != 0) { SDL_FreeSurface(out); out = NULL; }
        }
        if (out) {
            char tmp[600];
            snprintf(tmp, sizeof tmp, "%s.tmp", path);
            if (SDL_SaveBMP(out, tmp) == 0 && rename(tmp, path) == 0) rc = 0;
            else remove(tmp);
            if (out != full) SDL_FreeSurface(out);
        }
    }
    SDL_FreeSurface(full);
    return rc;
}

/* ---------------------------------------------------------------- init */
static void make_rr_tex(void) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    Uint32 *px = s->pixels;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            float dx = (float)x + 0.5f - 32.0f, dy = (float)y + 0.5f - 32.0f;
            float d = sqrtf(dx * dx + dy * dy);
            float a = 32.0f + 0.5f - d;
            a = a < 0 ? 0 : a > 1 ? 1 : a;
            px[y * (s->pitch / 4) + x] = ((Uint32)(a * 255.0f) << 24) | 0x00FFFFFFu;
        }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    rr_tex = SDL_CreateTextureFromSurface(ren, s);
    if (rr_tex) SDL_SetTextureBlendMode(rr_tex, SDL_BLENDMODE_BLEND);
    SDL_FreeSurface(s);
}

static int open_fonts(void) {
    static const char *dirs[] = {"%s/assets/fonts/", "assets/fonts/", "/usr/share/fonts/truetype/dejavu/"};
    char reg[640] = "", bold[640] = "";
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        char d[600];
        snprintf(d, sizeof d, dirs[i], g_home);
        char a[640], b[640];
        snprintf(a, sizeof a, "%sDejaVuSans.ttf", d);
        snprintf(b, sizeof b, "%sDejaVuSans-Bold.ttf", d);
        FILE *f = fopen(a, "rb");
        if (f) { fclose(f); scpy(reg, sizeof reg, a); scpy(bold, sizeof bold, b); break; }
    }
    if (!reg[0]) { fprintf(stderr, "piden-ui: DejaVuSans.ttf not found\n"); return -1; }
    FILE *fb = fopen(bold, "rb");
    if (fb) fclose(fb); else scpy(bold, sizeof bold, reg);
    for (int i = 0; i < F_COUNT; i++) {
        fonts[i] = TTF_OpenFont(fdef[i].bold ? bold : reg, fdef[i].size);
        if (!fonts[i]) { fprintf(stderr, "piden-ui: font: %s\n", TTF_GetError()); return -1; }
        TTF_SetFontHinting(fonts[i], TTF_HINTING_LIGHT);
    }
    return 0;
}

int gfx_init(int win_w, int win_h) {
    if (!ttf_up) { if (TTF_Init() != 0) { fprintf(stderr, "TTF_Init: %s\n", TTF_GetError()); return -1; } ttf_up = 1; }
    if (!img_up) { IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG); img_up = 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
    int w = win_w, h = win_h;
    if (win_w > 0) {
        win = SDL_CreateWindow("PiDen", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h,
                               SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    } else {
        SDL_DisplayMode dm;
        if (SDL_GetDesktopDisplayMode(0, &dm) == 0) { w = dm.w; h = dm.h; }
        win = SDL_CreateWindow("PiDen", 0, 0, 0, 0, SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_SHOWN);
    }
    if (!win) { fprintf(stderr, "piden-ui: window: %s\n", SDL_GetError()); return -1; }
    if (w <= 0 || h <= 0) SDL_GetWindowSize(win, &w, &h);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren) { fprintf(stderr, "piden-ui: renderer: %s\n", SDL_GetError()); return -1; }
    if (w > 0 && h > 0) {
        int uh = (int)((int64_t)UI_W * h / w);
        UI_H = uh < 720 ? 720 : uh > 960 ? 960 : uh;
    }
    SDL_RenderSetLogicalSize(ren, UI_W, UI_H);
    SDL_ShowCursor(SDL_DISABLE);
    make_rr_tex();
    if (open_fonts() != 0) return -1;
    return 0;
}

/* White PNG icons from assets/icons, tinted at draw time. Cached (about 20 small textures). */
#define ICON_N 32
static struct { char name[24]; SDL_Texture *t; int tried; } icons[ICON_N];

void gfx_icon_free(void) {
    for (int i = 0; i < ICON_N; i++) {
        if (icons[i].t) SDL_DestroyTexture(icons[i].t);
        memset(&icons[i], 0, sizeof icons[i]);
    }
}

/* Draws icon NAME into a size x size box at (x, y) tinted c. Returns 0 on success, -1 if missing. */
int gfx_icon(const char *name, int x, int y, int size, Col c) {
    int i;
    for (i = 0; i < ICON_N && icons[i].name[0]; i++) if (!strcmp(icons[i].name, name)) break;
    if (i == ICON_N) return -1;
    if (!icons[i].name[0]) {
        scpy(icons[i].name, sizeof icons[i].name, name);
        static const char *dirs[] = {"%s/assets/icons/%s.png", "assets/icons/%s.png"};
        for (int d = 0; d < 2 && !icons[i].t; d++) {
            char p[700];
            if (d == 0) snprintf(p, sizeof p, dirs[0], g_home, name); else snprintf(p, sizeof p, dirs[1], name);
            icons[i].t = gfx_load_tex(p, NULL, NULL);
        }
    }
    if (!icons[i].t) return -1;
    SDL_SetTextureColorMod(icons[i].t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(icons[i].t, (Uint8)(c.a * g_alpha / 255));
    SDL_Rect d = {x + g_dx, y + g_dy, size, size};
    SDL_RenderCopy(ren, icons[i].t, NULL, &d);
    return 0;
}

void gfx_shutdown(void) {
    gfx_icon_free();
    tc_clear();
    if (rr_tex) { SDL_DestroyTexture(rr_tex); rr_tex = NULL; }
    for (int i = 0; i < F_COUNT; i++) if (fonts[i]) { TTF_CloseFont(fonts[i]); fonts[i] = NULL; }
    if (ren) { SDL_DestroyRenderer(ren); ren = NULL; }
    if (win) { SDL_DestroyWindow(win); win = NULL; }
    if (ttf_up) { TTF_Quit(); ttf_up = 0; }
    if (img_up) { IMG_Quit(); img_up = 0; }
}
