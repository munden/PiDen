// Display-list interpreter of the PiDen build of Conker's Bad Fur Day.
//
// Conker's graphics microcode is F3DEX2 with Rare's changes (the "F3DEX2CBFD" of GLideN64 and RT64): a four
// triangle command (opcodes 0x10-0x1F), light counts in bytes (w1 / 48), up to 12 lights with point lights, a
// separate array of per-vertex normals (G_MV_NORMALES) and a coordinate modifier (G_MW_COORD_MOD). Lighting and
// texture generation are done here, on the CPU, into the vertex colours and coordinates, as RT64's patch for this
// game does (RSP::lightVerticesCBFD and RSP::textureGenVerticesCBFD); the formulas are the ones documented in
// CBFD-Recompiled's recomp/README.md and recomp/rt64.patch. The RDP half keeps a 4 KB TMEM, tile descriptors and
// palettes, decodes the textures a draw uses (hashed, cached) and has gles2_backend.cpp draw.
//
// Game memory is the runtime's RDRAM: big-endian words kept as host 32-bit words, so a byte is at (a ^ 3) and a
// halfword at (a ^ 2).
#include "f3d.h"
#include "gfx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace f3d {
namespace {

// ------------------------------------------------------------------------------------------ memory
uint8_t* g_rd = nullptr;
constexpr uint32_t RD_MASK = 0x7FFFFF;   // 8 MB (the game never uses more)

inline uint32_t R32(uint32_t a) { return *(const uint32_t*)(g_rd + (a & RD_MASK & ~3u)); }
inline uint16_t R16(uint32_t a) { return *(const uint16_t*)(g_rd + ((a & RD_MASK) ^ 2)); }
inline uint8_t R8(uint32_t a) { return g_rd[(a & RD_MASK) ^ 3]; }
inline int8_t S8(uint32_t a) { return (int8_t)R8(a); }
inline int16_t S16(uint32_t a) { return (int16_t)R16(a); }

// ------------------------------------------------------------------------------------------ constants
enum {
    G_ZBUFFER = 0x00000001, G_CULL_FRONT = 0x00000200, G_CULL_BACK = 0x00000400, G_FOG = 0x00010000,
    G_LIGHTING = 0x00020000, G_TEXTURE_GEN = 0x00040000, G_TEXTURE_GEN_LINEAR = 0x00080000,
    G_POINT_LIGHTING = 0x00400000,
};
enum { OM_Z_CMP = 0x10, OM_Z_UPD = 0x20, OM_FORCE_BL = 0x4000, OM_CVG_X_ALPHA = 0x1000, OM_AA = 0x8 };

// ------------------------------------------------------------------------------------------ state
using Mat = float[4][4];

struct SVtx {
    float cx, cy, cz, cw;   // clip space
    float s, t;             // texels
    uint8_t rgba[4];        // lit colour, alpha = fog when G_FOG
    uint8_t clip;           // outside-plane bits against the guard-banded frustum
};

struct Light { float r, g, b; float dir[3]; float pos[3]; float ca; };

struct Tile {
    uint8_t fmt = 0, siz = 0, pal = 0, cms = 0, cmt = 0, masks = 0, maskt = 0, shifts = 0, shiftt = 0;
    uint16_t line = 0, tmem = 0;
    uint16_t uls = 0, ult = 0, lrs = 0, lrt = 0;
    bool sized = false;
};

struct Target {
    uint32_t addr = 0;
    int w = 0, h = 0;          // N64 pixels
    int pw = 0, ph = 0;        // GL pixels
    int rt = -1;
    uint64_t last_use = 0;
    uint32_t depth_epoch = 0;
    bool main = false;
    uint32_t sig = 0;       // sample of the RDRAM behind it when last drawn: the CPU writing there makes it differ
    bool drawn = false;
    bool touched = false;   // drawn into during the current task
};

struct TexEntry { uint32_t id; uint32_t bytes; uint64_t last; };

struct RtSrc { bool valid = false; int target = -1; float x0 = 0, y0 = 0; };

struct State {
    // RSP
    uint32_t segs[16] = {};
    Mat mv[12];
    int mv_top = 0;
    Mat proj;
    Mat mvp;
    bool mvp_dirty = true;
    uint32_t geom = 0;
    SVtx vtx[34];
    int16_t fog_mul = 0, fog_off = 0;
    uint16_t tex_sc = 0xFFFF, tex_tc = 0xFFFF;
    uint8_t tex_tile = 0, tex_level = 0;
    bool tex_on = false;
    float vp_scale[4] = {160, 120, 511, 0}, vp_trans[4] = {160, 120, 511, 0};   // pixels (x,y), z units
    // CBFD lighting
    Light lights[13];
    int light_count = 0;
    float look_x[3] = {0, 0, 0}, look_y[3] = {0, 0, 0};
    float coord_mod[20] = {};
    uint32_t normal_base = 0;
    bool advanced_lighting = false;
    bool cbfd_light = false, cbfd_texgen = false, cbfd_texgen_lin = false;
    // RDP
    uint32_t om_h = 0, om_l = 0;
    uint8_t cc[2][2][4] = {};
    float prim[4] = {1, 1, 1, 1}, env[4] = {1, 1, 1, 1}, fogc[4] = {0, 0, 0, 0}, blendc[4] = {0, 0, 0, 0};
    uint8_t prim_lod_frac = 0;
    uint32_t fill_color = 0;
    uint16_t prim_z = 0;
    Tile tiles[8];
    uint8_t tmem[4096] = {};
    uint16_t pal[512] = {};
    RtSrc rt_src[512];     // by tmem word, set when a load came from a render target
    // images
    uint32_t cimg_addr = 0; int cimg_w = 320, cimg_siz = 2;
    uint32_t zimg_addr = 0;
    uint32_t timg_addr = 0; int timg_fmt = 0, timg_siz = 2, timg_w = 1;
    int sc[4] = {0, 0, 320 * 4, 240 * 4};   // scissor, 10.2
    uint32_t half1 = 0, half2 = 0;
};

State S;
Config g_cfg;
std::vector<Target> g_targets;
int g_cur_target = -1;
uint64_t g_frame = 0;
uint32_t g_depth_epoch = 1;
FrameStats g_stats{};

// batching
std::vector<gfx::Vtx> g_pool;
std::vector<uint16_t> g_idx;
int g_slot_pool[34];
uint32_t g_slot_epoch[34];
uint32_t g_epoch = 1;
gfx::DrawCtx g_ctx, g_batch_ctx;
bool g_have_batch = false;

// textures
std::unordered_map<uint64_t, TexEntry> g_texcache;
size_t g_tex_bytes = 0;
constexpr size_t TEX_BUDGET = 40u << 20;

bool g_trace = false;
bool g_dump = false;
uint32_t g_task_no = 0, g_dump_task = 0xFFFFFFFF;
uint32_t g_unknown_ops[256];

// ------------------------------------------------------------------------------------------ helpers
inline uint32_t seg_addr(uint32_t a) { return (S.segs[(a >> 24) & 0xF] + (a & 0xFFFFFF)) & 0xFFFFFF; }

void mat_ident(Mat m) { std::memset(m, 0, sizeof(Mat)); for (int i = 0; i < 4; i++) m[i][i] = 1.0f; }
void mat_mul(Mat out, const Mat a, const Mat b) {   // out = a * b (row vectors)
    Mat t;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
    std::memcpy(out, t, sizeof(Mat));
}
void mat_load(Mat m, uint32_t addr) {
    for (int i = 0; i < 16; i++) {
        int32_t v = (int32_t)(((uint32_t)R16(addr + i * 2) << 16) | R16(addr + 32 + i * 2));
        m[i >> 2][i & 3] = (float)v / 65536.0f;
    }
}

void flush();

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline uint8_t to8(float v) { return (uint8_t)(clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

// ------------------------------------------------------------------------------------------ targets
uint32_t rdram_sig(const Target& t) {
    uint32_t bytes = (uint32_t)t.w * t.h * 2, h = 2166136261u;
    if (t.addr + bytes > RD_MASK + 1) bytes = RD_MASK + 1 - t.addr;
    uint32_t words = bytes / 4;
    uint32_t step = words / 127 ? words / 127 : 1;
    for (uint32_t i = 0; i < words; i += step) h = (h ^ R32(t.addr + i * 4)) * 16777619u;
    return h;
}

Target* cur_target() { return g_cur_target >= 0 ? &g_targets[g_cur_target] : nullptr; }

int find_target(uint32_t phys, bool contain) {
    for (size_t i = 0; i < g_targets.size(); i++) {
        const Target& t = g_targets[i];
        if (t.rt < 0) continue;
        if (t.addr == phys) return (int)i;
        if (contain && phys > t.addr && phys < t.addr + (uint32_t)t.w * t.h * 2) return (int)i;
    }
    return -1;
}

// The N64 height of a framebuffer is not stated anywhere before drawing: take the scissor's bottom edge.
int guess_height(int w) {
    int h = (S.sc[3] + 3) >> 2;
    if (h < 8) h = (w * 3) / 4;
    return h;
}

void select_target() {
    uint32_t phys = S.cimg_addr & RD_MASK;
    int w = S.cimg_w;
    int idx = find_target(phys, false);
    int h = guess_height(w);
    if (idx >= 0) {
        Target& t = g_targets[idx];
        // a taller scissor than before: the buffer is taller than first thought
        if (h > t.h && t.w == w) {
            t.h = h;
            if (!t.main) { t.ph = h; gfx::rt_resize(t.rt, t.pw, t.ph); }
        } else if (t.w != w) {
            idx = -1;
            gfx::rt_destroy(t.rt);
            t.rt = -1;
        }
    }
    if (idx < 0) {
        Target t;
        t.addr = phys; t.w = w; t.h = h;
        t.main = w >= 200;
        if (t.main) { t.pw = g_cfg.frame_w; t.ph = g_cfg.frame_h; }
        else { t.pw = std::min(w, 1024); t.ph = std::min(h, 1024); }
        t.rt = gfx::rt_create(t.pw, t.ph);
        t.depth_epoch = 0;
        // reuse a dead slot
        for (size_t i = 0; i < g_targets.size(); i++) if (g_targets[i].rt < 0) { g_targets[i] = t; idx = (int)i; break; }
        if (idx < 0) { g_targets.push_back(t); idx = (int)g_targets.size() - 1; }
    }
    g_cur_target = idx;
    Target& t = g_targets[idx];
    t.last_use = g_frame;
    t.drawn = true;
    t.touched = true;
    if (t.depth_epoch != g_depth_epoch) {
        // a depth clear happened since this buffer last drew
        float black[4] = {0, 0, 0, 0};
        int sc[4] = {0, 0, t.pw, t.ph};
        gfx::rt_clear(t.rt, false, true, black, sc);
        t.depth_epoch = g_depth_epoch;
    }
}

// ------------------------------------------------------------------------------------------ textures
uint64_t hash_bytes(const uint8_t* p, size_t n, uint64_t h) {
    const uint64_t K = 0x9E3779B97F4A7C15ull;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v; std::memcpy(&v, p + i, 8);
        h = (h ^ v) * K; h ^= h >> 29;
    }
    for (; i < n; i++) { h = (h ^ p[i]) * K; h ^= h >> 29; }
    return h;
}
inline uint64_t mix(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ (h >> 31); }

inline int pot(int v) { int p = 1; while (p < v) p <<= 1; return p; }

// TMEM byte at logical (big-endian stream) address a
inline uint8_t tm8(uint32_t a) { return S.tmem[(a & 0xFFF) ^ 3]; }
inline uint16_t tm16(uint32_t a) { return *(const uint16_t*)(S.tmem + ((a & 0xFFF) ^ 2)); }   // value as big-endian halfword

struct TexDims { int w, h; };

TexDims tile_dims(const Tile& T) {
    bool clampS = (T.cms & 2) != 0, clampT = (T.cmt & 2) != 0;
    int tw = T.sized ? (((int)T.lrs - (int)T.uls) >> 2) + 1 : 0;
    int th = T.sized ? (((int)T.lrt - (int)T.ult) >> 2) + 1 : 0;
    int w, h;
    if (T.masks && !clampS) w = 1 << T.masks; else w = tw > 0 ? tw : (T.masks ? 1 << T.masks : 32);
    if (T.maskt && !clampT) h = 1 << T.maskt; else h = th > 0 ? th : (T.maskt ? 1 << T.maskt : 32);
    w = std::min(std::max(w, 1), 512);
    h = std::min(std::max(h, 1), 512);
    return {w, h};
}

// Decodes the tile into a power-of-two image. Returns the GL format (0 5551, 1 LA, 2 RGBA8) and the data.
// With the palette lookup on, a 4 or 8 bit texture is colour-indexed whatever its tile says (Rare declares them RGBA).
inline int eff_fmt(const Tile& T, int tlut) { return (T.fmt == 0 && T.siz < 2 && tlut >= 2) ? 2 : T.fmt; }

int decode_tile(const Tile& T, int w, int h, int pw, int ph, int tlut, std::vector<uint8_t>& out) {
    const int fmt = eff_fmt(T, tlut), siz = T.siz;
    const uint32_t base = (uint32_t)T.tmem * 8;
    const uint32_t stride = (uint32_t)(T.line ? T.line : 1) * 8;
    auto row_addr = [&](int y, uint32_t xbytes) { uint32_t a = base + (uint32_t)y * stride + xbytes; return (y & 1) ? (a ^ 4) : a; };
    bool pal_ia = (tlut == 3);
    int glfmt = 0;
    if (fmt == 3 || fmt == 4 || (fmt == 2 && pal_ia)) glfmt = 1;
    if (fmt == 0 && siz == 3) glfmt = 2;
    size_t bpp = glfmt == 2 ? 4 : 2;
    out.resize((size_t)pw * ph * bpp);
    for (int y = 0; y < ph; y++) {
        int ys = std::min(y, h - 1);
        for (int x = 0; x < pw; x++) {
            int xs = std::min(x, w - 1);
            uint8_t* o = &out[((size_t)y * pw + x) * bpp];
            uint16_t v16 = 0; uint8_t l = 0, a = 255;
            switch (fmt) {
            case 0: // RGBA
                if (siz == 3) {
                    uint32_t a0 = row_addr(ys, (uint32_t)xs * 2);
                    // RG in the low bank, BA in the high bank
                    o[0] = tm8(a0); o[1] = tm8(a0 + 1); o[2] = tm8(a0 + 0x800); o[3] = tm8(a0 + 0x801);
                    continue;
                } else {
                    v16 = tm16(row_addr(ys, (uint32_t)xs * 2));
                    std::memcpy(o, &v16, 2);
                    continue;
                }
            case 2: { // CI
                int idx;
                if (siz == 0) { uint8_t b = tm8(row_addr(ys, (uint32_t)xs >> 1)); idx = (xs & 1) ? (b & 15) : (b >> 4); idx += T.pal * 16; }
                else idx = tm8(row_addr(ys, (uint32_t)xs));
                uint16_t pv = S.pal[idx & 255];
                if (pal_ia) { o[0] = pv >> 8; o[1] = pv & 255; }
                else std::memcpy(o, &pv, 2);
                continue;
            }
            case 3: // IA
                if (siz == 0) { uint8_t b = tm8(row_addr(ys, (uint32_t)xs >> 1)); uint8_t n = (xs & 1) ? (b & 15) : (b >> 4); uint8_t i3 = n >> 1; l = (i3 << 5) | (i3 << 2) | (i3 >> 1); a = (n & 1) ? 255 : 0; }
                else if (siz == 1) { uint8_t b = tm8(row_addr(ys, (uint32_t)xs)); l = (b >> 4) * 17; a = (b & 15) * 17; }
                else { uint32_t a0 = row_addr(ys, (uint32_t)xs * 2); l = tm8(a0); a = tm8(a0 + 1); }
                o[0] = l; o[1] = a; continue;
            case 4: // I
                if (siz == 0) { uint8_t b = tm8(row_addr(ys, (uint32_t)xs >> 1)); uint8_t n = (xs & 1) ? (b & 15) : (b >> 4); l = n * 17; }
                else if (siz == 1) l = tm8(row_addr(ys, (uint32_t)xs));
                else l = tm8(row_addr(ys, (uint32_t)xs * 2));
                o[0] = l; o[1] = l; continue;
            default: // YUV and the rest: grey
                o[0] = 128; o[1] = 255; continue;
            }
        }
    }
    return glfmt;
}

struct ResolvedTex { gfx::TexBinding tb; bool ok = false; };

ResolvedTex resolve_tile(int ti) {
    ResolvedTex r;
    const Tile& T = S.tiles[ti & 7];
    TexDims d = tile_dims(T);
    int pw = pot(d.w), ph = pot(d.h);
    gfx::TexBinding& tb = r.tb;
    auto wrap = [](uint8_t cm, uint8_t mask) { if ((cm & 2) || mask == 0) return (uint8_t)2; return (uint8_t)((cm & 1) ? 1 : 0); };
    tb.wrapS = wrap(T.cms, T.masks);
    tb.wrapT = wrap(T.cmt, T.maskt);
    tb.linear = ((S.om_h >> 12) & 3) != 0;
    // texel -> tile coordinates (shift), minus the tile's upper left
    auto shiftmul = [](int sh) { return sh == 0 ? 1.0f : (sh <= 10 ? 1.0f / (float)(1 << sh) : (float)(1 << (16 - sh))); };
    float ms = shiftmul(T.shifts), mt = shiftmul(T.shiftt);
    float uls = T.uls / 4.0f, ult = T.ult / 4.0f;

    // loaded from a render target?
    const RtSrc& rs = S.rt_src[(T.tmem) & 511];
    if (rs.valid && rs.target >= 0 && g_targets[rs.target].rt >= 0) {
        Target& tg = g_targets[rs.target];
        tg.last_use = g_frame;
        tb.id = gfx::rt_texture(tg.rt);
        tb.scale[0] = ms / (float)tg.w;  tb.offset[0] = (rs.x0 - uls * 0 - uls) / (float)tg.w + 0.0f;
        tb.scale[1] = -mt / (float)tg.h; tb.offset[1] = 1.0f - (rs.y0 - ult) / (float)tg.h;
        // the offsets above are in normalised units: (x0 + S') / w with S' = s*ms - uls
        tb.offset[0] = (rs.x0 - uls) / (float)tg.w;
        tb.wrapS = tb.wrapT = 2;
        r.ok = true;
        g_stats.tex_binds++;
        return r;
    }

    int tlut = (S.om_h >> 14) & 3;
    // hash: tmem bytes, palette, parameters
    uint32_t stride = (uint32_t)(T.line ? T.line : 1) * 8;
    uint32_t start = (uint32_t)T.tmem * 8;
    uint32_t total = stride * (uint32_t)d.h;
    bool rgba32 = (T.fmt == 0 && T.siz == 3);
    const int efmt = eff_fmt(T, tlut);
    if (start + total > 4096) total = start < 4096 ? 4096 - start : 0;
    uint64_t h = 0x1234567;
    h = hash_bytes(S.tmem + start, total, h);
    if (rgba32) h = hash_bytes(S.tmem + ((start + 0x800) & 0xFFF), std::min<uint32_t>(total, 2048), h);
    if (efmt == 2) {
        if (T.siz == 0) h = hash_bytes((const uint8_t*)&S.pal[T.pal * 16], 32, h);
        else h = hash_bytes((const uint8_t*)S.pal, 512, h);
    }
    h = mix(h, (uint64_t)efmt | (T.siz << 3) | ((uint64_t)d.w << 8) | ((uint64_t)d.h << 20) | ((uint64_t)tlut << 32) |
                ((uint64_t)T.line << 36) | ((uint64_t)T.pal << 48) | ((uint64_t)start << 52));
    if (g_dump) {
        int nz = 0; for (uint32_t i = 0; i < total && start + i < 4096; i++) nz += S.tmem[start + i] != 0;
        std::fprintf(stderr, "[rtex] tile %d fmt %d siz %d %dx%d tmem 0x%x line %d total %u nonzero %d rtsrc %d tlut %d\n", ti, T.fmt, T.siz, d.w, d.h, T.tmem, T.line, total, nz, rs.valid, tlut);
    }
    auto it = g_texcache.find(h);
    if (it == g_texcache.end()) {
        std::vector<uint8_t> buf;
        int glfmt = decode_tile(T, d.w, d.h, pw, ph, tlut, buf);
        if (g_trace) std::fprintf(stderr, "[tex] new fmt=%d siz=%d %dx%d (pot %dx%d) line=%d tmem=0x%x tlut=%d cms=%d cmt=%d masks=%d maskt=%d sized=%d uls=%d lrs=%d\n",
            T.fmt, T.siz, d.w, d.h, pw, ph, T.line, T.tmem, tlut, T.cms, T.cmt, T.masks, T.maskt, T.sized, T.uls, T.lrs);
        if (const char* dd = std::getenv("CONKER_TEX_DUMP")) {
            static int n = 0;
            if (n < 400) {
                char name[512]; std::snprintf(name, sizeof name, "%s/tex%04d_f%d_s%d_%dx%d_t%d.ppm", dd, n++, T.fmt, T.siz, d.w, d.h, tlut);
                if (FILE* f = std::fopen(name, "wb")) {
                    std::fprintf(f, "P6\n%d %d\n255\n", pw, ph);
                    for (int i = 0; i < pw * ph; i++) {
                        uint8_t r, g, b;
                        if (glfmt == 2) { r = buf[i * 4]; g = buf[i * 4 + 1]; b = buf[i * 4 + 2]; }
                        else if (glfmt == 1) { r = g = b = buf[i * 2]; }
                        else { uint16_t v; std::memcpy(&v, &buf[i * 2], 2); r = (v >> 11) * 255 / 31; g = ((v >> 6) & 31) * 255 / 31; b = ((v >> 1) & 31) * 255 / 31; }
                        std::fputc(r, f); std::fputc(g, f); std::fputc(b, f);
                    }
                    std::fclose(f);
                }
            }
        }
        TexEntry e;
        e.id = gfx::tex_create(pw, ph, glfmt, buf.data());
        e.bytes = (uint32_t)buf.size();
        e.last = g_frame;
        g_tex_bytes += e.bytes;
        it = g_texcache.emplace(h, e).first;
    }
    it->second.last = g_frame;
    tb.id = it->second.id;
    tb.scale[0] = ms / (float)pw;  tb.offset[0] = -uls / (float)pw;
    tb.scale[1] = mt / (float)ph;  tb.offset[1] = -ult / (float)ph;
    r.ok = true;
    g_stats.tex_binds++;
    return r;
}

void texcache_age() {
    if (g_tex_bytes <= TEX_BUDGET) return;
    // evict what was not used for the longest until under 3/4 of the budget
    std::vector<std::pair<uint64_t, uint64_t>> order;
    for (auto& kv : g_texcache) order.emplace_back(kv.second.last, kv.first);
    std::sort(order.begin(), order.end());
    for (auto& o : order) {
        if (g_tex_bytes <= TEX_BUDGET * 3 / 4) break;
        if (o.first + 2 > g_frame) break;   // never what the last frames used
        auto it = g_texcache.find(o.second);
        gfx::tex_delete(it->second.id);
        g_tex_bytes -= it->second.bytes;
        g_texcache.erase(it);
    }
}

// ------------------------------------------------------------------------------------------ draw context
bool uses_texel(const uint8_t cc[2][2][4], int cyc_first, int which) {
    for (int c = cyc_first; c < 2; c++) {
        for (int i = 0; i < 4; i++) {
            int a = cc[c][0][i];
            bool hit = false;
            if (i == 2) hit = (which == 0) ? (a == 1 || a == 8) : (a == 2 || a == 9);
            else hit = (a == which + 1);
            if (hit) return true;
            int b = cc[c][1][i];
            if (b == which + 1) return true;
        }
    }
    return false;
}

void scissor_rect(const Target& t, int out[4]) {
    float sx = (float)t.pw / (float)t.w, sy = (float)t.ph / (float)t.h;
    int x0 = (int)std::floor(S.sc[0] / 4.0f * sx), x1 = (int)std::ceil(S.sc[2] / 4.0f * sx);
    int y0 = (int)std::floor(S.sc[1] / 4.0f * sy), y1 = (int)std::ceil(S.sc[3] / 4.0f * sy);
    x0 = std::max(0, std::min(x0, t.pw)); x1 = std::max(x0, std::min(x1, t.pw));
    y0 = std::max(0, std::min(y0, t.ph)); y1 = std::max(y0, std::min(y1, t.ph));
    out[0] = x0; out[1] = t.ph - y1; out[2] = x1 - x0; out[3] = y1 - y0;
}

// Fills g_ctx from the current state. rect: drawn as a rectangle (no viewport, shade white).
void build_ctx(bool is_rect, bool rect_tex) {
    gfx::DrawCtx& c = g_ctx;
    std::memset(&c, 0, sizeof(c));
    Target* tg = cur_target();
    if (!tg) return;
    c.rt = tg->rt;
    const uint32_t cyc = (S.om_h >> 20) & 3;
    gfx::Pipe& p = c.pipe;
    uint32_t L = S.om_l;

    p.cycles = (uint8_t)(cyc == 0 ? 1 : cyc == 1 ? 2 : cyc == 2 ? 3 : 4);
    if (p.cycles == 1) std::memcpy(p.cc[1], S.cc[1], sizeof(p.cc[1]));
    else if (p.cycles == 2) std::memcpy(p.cc, S.cc, sizeof(p.cc));
    int first = (p.cycles == 2) ? 0 : 1;
    if (p.cycles == 1 || p.cycles == 2) {
        if (uses_texel(S.cc, first, 0)) p.tex |= 1;
        if (uses_texel(S.cc, first, 1)) p.tex |= 2;
    } else if (p.cycles == 3) p.tex = 1;
    if (is_rect && !rect_tex && p.cycles != 4) p.tex = 0;

    // blender
    uint32_t c1 = L >> 16;       // m1a m1b m2a m2b of cycle 1 live at 31:30, 27:26, 23:22, 19:18
    auto field = [&](int cycle, int which) -> int {   // which: 0 m1a 1 m1b 2 m2a 3 m2b
        static const int sh1[4] = {30, 26, 22, 18}, sh2[4] = {28, 24, 20, 16};
        return (int)((L >> (cycle ? sh2[which] : sh1[which])) & 3);
    };
    (void)c1;
    if (p.cycles == 1 || p.cycles == 2) {
        int fc = 0;  // first blender cycle
        int lc = (p.cycles == 2) ? 1 : 0;
        // fog: first-cycle blender mixes the fog colour in
        if (field(fc, 0) == 3 && field(fc, 2) == 0) {
            int b = field(fc, 1);
            p.fog = b == 2 ? 1 : b == 1 ? 2 : b == 0 ? 0 : 0;
            if (b == 0) p.fog = 0;   // A_IN: would need the combiner alpha, ignored
        }
        if ((L & OM_FORCE_BL) && field(lc, 2) == 1 && field(lc, 3) == 0) {
            int b = field(lc, 1);
            p.blend = b == 0 ? 1 : b == 2 ? 2 : b == 1 ? 3 : 0;
        }
        if (p.cycles == 2 && field(1, 0) == 3 && field(1, 2) == 0 && p.fog == 0) {
            int b = field(1, 1);
            p.fog = b == 2 ? 1 : b == 1 ? 2 : 0;
        }
    }
    int acmode = L & 3;
    if (acmode == 1 || acmode == 3) p.atest = 1;
    else if (L & OM_CVG_X_ALPHA) p.atest = 2;
    if (p.cycles == 3 && p.atest == 1) p.atest = 2;
    if (p.cycles == 3 && p.atest == 0) p.atest = 0;

    // textures
    if (p.tex & 1) { ResolvedTex r = resolve_tile(S.tex_tile); c.tex[0] = r.tb; if (!r.ok) p.tex &= ~1; }
    if (p.tex & 2) { ResolvedTex r = resolve_tile(S.tex_tile + 1); c.tex[1] = r.tb; if (!r.ok) p.tex &= ~2; }
    if (!is_rect || rect_tex) {
        // nothing more
    }

    for (int i = 0; i < 4; i++) {
        c.prim[i] = S.prim[i]; c.env[i] = S.env[i]; c.fog[i] = S.fogc[i]; c.blend[i] = S.blendc[i];
    }
    c.misc[0] = S.prim_lod_frac / 255.0f; c.misc[1] = 0.0f; c.misc[2] = 0.0f; c.misc[3] = 0.0f;
    if (cyc == 3) {   // fill colour
        uint32_t fc = S.fill_color;
        if (S.cimg_siz == 2) {
            uint16_t v = (fc >> 16) & 0xFFFF;
            c.fillc[0] = ((v >> 11) & 31) / 31.0f; c.fillc[1] = ((v >> 6) & 31) / 31.0f; c.fillc[2] = ((v >> 1) & 31) / 31.0f; c.fillc[3] = 1;
        } else {
            c.fillc[0] = ((fc >> 24) & 255) / 255.0f; c.fillc[1] = ((fc >> 16) & 255) / 255.0f; c.fillc[2] = ((fc >> 8) & 255) / 255.0f; c.fillc[3] = 1;
        }
    }

    bool zb = (S.geom & G_ZBUFFER) != 0 || is_rect;
    if (is_rect) zb = (L & OM_Z_CMP) && ((L >> 2) & 1);   // rectangles only compare with the primitive depth
    c.depth_test = zb ? ((S.geom & G_ZBUFFER) || is_rect) && (L & OM_Z_CMP) : 0;
    if (!is_rect) { c.depth_test = ((S.geom & G_ZBUFFER) && (L & OM_Z_CMP)) ? 1 : 0; c.depth_write = ((S.geom & G_ZBUFFER) && (L & OM_Z_UPD)) ? 1 : 0; }
    else { c.depth_test = 0; c.depth_write = 0; }
    c.decal = !is_rect && (((L >> 10) & 3) == 2);
    c.cull = is_rect ? 0 : (uint8_t)(((S.geom & G_CULL_FRONT) ? 1 : 0) | ((S.geom & G_CULL_BACK) ? 2 : 0));

    float sx = (float)tg->pw / (float)tg->w, sy = (float)tg->ph / (float)tg->h;
    if (is_rect) {
        c.vp[0] = 0; c.vp[1] = 0; c.vp[2] = tg->pw; c.vp[3] = tg->ph;
    } else {
        float hx = std::fabs(S.vp_scale[0]) , hy = std::fabs(S.vp_scale[1]);
        float cx = S.vp_trans[0], cy = S.vp_trans[1];
        float x0 = (cx - hx) * sx, y0 = (cy - hy) * sy;
        int vx = (int)std::floor(x0 + 0.5f), vy = (int)std::floor((tg->ph - (cy + hy) * sy) + 0.5f);
        int vw = (int)std::floor(2 * hx * sx + 0.5f), vh = (int)std::floor(2 * hy * sy + 0.5f);
        (void)y0;
        c.vp[0] = vx; c.vp[1] = vy; c.vp[2] = std::max(vw, 1); c.vp[3] = std::max(vh, 1);
    }
    scissor_rect(*tg, c.sc);
}

void flush() {
    if (!g_have_batch || g_idx.empty()) { g_pool.clear(); g_idx.clear(); g_have_batch = false; g_epoch++; return; }
    if (g_dump) std::fprintf(stderr, "[draw] rt %d cyc %d tex %d fog %d blend %d atest %d zt %d zw %d decal %d cull %d vp %d,%d,%d,%d sc %d,%d,%d,%d tris %d verts %d cc %d,%d,%d,%d/%d,%d,%d,%d // %d,%d,%d,%d/%d,%d,%d,%d prim %.2f,%.2f,%.2f,%.2f env %.2f,%.2f,%.2f,%.2f om %06x %08x\n", g_batch_ctx.rt, g_batch_ctx.pipe.cycles, g_batch_ctx.pipe.tex, g_batch_ctx.pipe.fog, g_batch_ctx.pipe.blend, g_batch_ctx.pipe.atest, g_batch_ctx.depth_test, g_batch_ctx.depth_write, g_batch_ctx.decal, g_batch_ctx.cull, g_batch_ctx.vp[0], g_batch_ctx.vp[1], g_batch_ctx.vp[2], g_batch_ctx.vp[3], g_batch_ctx.sc[0], g_batch_ctx.sc[1], g_batch_ctx.sc[2], g_batch_ctx.sc[3], (int)g_idx.size() / 3, (int)g_pool.size(), g_batch_ctx.pipe.cc[0][0][0], g_batch_ctx.pipe.cc[0][0][1], g_batch_ctx.pipe.cc[0][0][2], g_batch_ctx.pipe.cc[0][0][3], g_batch_ctx.pipe.cc[1][0][0], g_batch_ctx.pipe.cc[1][0][1], g_batch_ctx.pipe.cc[1][0][2], g_batch_ctx.pipe.cc[1][0][3], g_batch_ctx.pipe.cc[0][1][0], g_batch_ctx.pipe.cc[0][1][1], g_batch_ctx.pipe.cc[0][1][2], g_batch_ctx.pipe.cc[0][1][3], g_batch_ctx.pipe.cc[1][1][0], g_batch_ctx.pipe.cc[1][1][1], g_batch_ctx.pipe.cc[1][1][2], g_batch_ctx.pipe.cc[1][1][3], g_batch_ctx.prim[0], g_batch_ctx.prim[1], g_batch_ctx.prim[2], g_batch_ctx.prim[3], g_batch_ctx.env[0], g_batch_ctx.env[1], g_batch_ctx.env[2], g_batch_ctx.env[3], S.om_h, S.om_l);
    gfx::draw(g_batch_ctx, g_pool.data(), (int)g_pool.size(), g_idx.data(), (int)g_idx.size());
    g_stats.draws++;
    g_stats.tris += (uint32_t)g_idx.size() / 3;
    g_pool.clear();
    g_idx.clear();
    g_have_batch = false;
    g_epoch++;
}

// Called before adding geometry: makes the batch's state the current one (flushing when it differs).
bool prepare_draw(bool is_rect, bool rect_tex) {
    if (!cur_target()) return false;
    build_ctx(is_rect, rect_tex);
    if (g_have_batch && std::memcmp(&g_ctx, &g_batch_ctx, sizeof(g_ctx)) != 0) flush();
    if (!g_have_batch) { g_batch_ctx = g_ctx; g_have_batch = true; }
    return true;
}

// ------------------------------------------------------------------------------------------ RSP: vertices
void update_mvp() {
    if (!S.mvp_dirty) return;
    mat_mul(S.mvp, S.mv[S.mv_top], S.proj);
    S.mvp_dirty = false;
}

void light_dir_to_model(const Light& l, float out[3]) {
    // directional light direction turned back into model space by the modelview's rotation
    const Mat& m = S.mv[S.mv_top];
    float d[3];
    for (int j = 0; j < 3; j++) d[j] = l.dir[0] * m[j][0] + l.dir[1] * m[j][1] + l.dir[2] * m[j][2];
    // RT64: hlslpp::mul(modelView, float4(dir, 0)): matrix times column vector
    float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len > 0) { out[0] = d[0] / len; out[1] = d[1] / len; out[2] = d[2] / len; } else out[0] = out[1] = out[2] = 0;
}

void to_model(const float v[3], float out[3]) {
    const Mat& m = S.mv[S.mv_top];
    float d[3];
    for (int j = 0; j < 3; j++) d[j] = v[0] * m[j][0] + v[1] * m[j][1] + v[2] * m[j][2];
    float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len > 0) { out[0] = d[0] / len; out[1] = d[1] / len; out[2] = d[2] / len; } else out[0] = out[1] = out[2] = 0;
}

struct RawVtx { int16_t x, y, z; int16_t flag; int16_t s, t; uint8_t r, g, b, a; };

void do_vtx(uint32_t w0, uint32_t w1) {
    int n = (w0 >> 12) & 0xFF;
    int v0 = (int)((w0 >> 1) & 0x7F) - n;
    uint32_t addr = seg_addr(w1);
    if (n <= 0 || v0 < 0 || v0 + n > 32) { if (n > 0 && v0 >= 0) n = 32 - v0; else return; }
    update_mvp();
    const bool lighting = S.cbfd_light;
    float lx[3], ly[3], ldir[12][3];
    int num_lights = std::min(S.light_count, 11);
    if (lighting && S.cbfd_texgen) { to_model(S.look_x, lx); to_model(S.look_y, ly); }
    if (lighting) for (int l = 0; l < num_lights; l++) light_dir_to_model(S.lights[l], ldir[l]);
    const bool point_lighting = (S.geom & G_POINT_LIGHTING) != 0;
    const float* cm = S.coord_mod;
    for (int i = 0; i < n; i++) {
        uint32_t b = addr + (uint32_t)i * 16;
        RawVtx rv;
        rv.x = S16(b); rv.y = S16(b + 2); rv.z = S16(b + 4); rv.flag = S16(b + 6);
        rv.s = S16(b + 8); rv.t = S16(b + 10);
        rv.r = R8(b + 12); rv.g = R8(b + 13); rv.b = R8(b + 14); rv.a = R8(b + 15);
        int slot = v0 + i;
        SVtx& o = S.vtx[slot];
        const float fx = rv.x, fy = rv.y, fz = rv.z;
        // clip space
        const float(*m)[4] = S.mvp;
        o.cx = fx * m[0][0] + fy * m[1][0] + fz * m[2][0] + m[3][0];
        o.cy = fx * m[0][1] + fy * m[1][1] + fz * m[2][1] + m[3][1];
        o.cz = fx * m[0][2] + fy * m[1][2] + fz * m[2][2] + m[3][2];
        o.cw = fx * m[0][3] + fy * m[1][3] + fz * m[2][3] + m[3][3];
        float s = (float)rv.s, t = (float)rv.t;
        float r = rv.r, g = rv.g, bl = rv.b;
        float a = rv.a;
        float nrm[3] = {0, 0, 0};
        if (lighting) {
            if (S.advanced_lighting) {
                uint32_t na = S.normal_base + (uint32_t)(slot << 1);
                nrm[0] = (float)S8(na) / 127.0f; nrm[1] = (float)S8(na + 1) / 127.0f;
                nrm[2] = (float)(int8_t)(rv.flag & 0xFF) / 127.0f;
            } else {
                nrm[0] = (float)(int8_t)rv.r / 127.0f; nrm[1] = (float)(int8_t)rv.g / 127.0f; nrm[2] = (float)(int8_t)rv.b / 127.0f;
            }
            if (S.cbfd_texgen) {
                float u = clampf(nrm[0] * lx[0] + nrm[1] * lx[1] + nrm[2] * lx[2], -1.0f, 1.0f);
                float v = clampf(nrm[0] * ly[0] + nrm[1] * ly[1] + nrm[2] * ly[2], -1.0f, 1.0f);
                if (S.cbfd_texgen_lin) { u = std::acos(-u) * 325.94932f; v = std::acos(-v) * 325.94932f; }
                else { u = (u + 1.0f) * 512.0f; v = (v + 1.0f) * 512.0f; }
                s = (float)(int16_t)clampf(u * 32.0f, -32768.0f, 32767.0f);
                t = (float)(int16_t)clampf(v * 32.0f, -32768.0f, 32767.0f);
            }
            if (rv.flag >= 0) {
                const float px = (o.cx + cm[8]) * cm[12];
                const float py = (o.cy + cm[9]) * cm[13];
                const float pz = (o.cz + cm[10]) * cm[14];
                float lr = S.lights[num_lights].r, lg = S.lights[num_lights].g, lb = S.lights[num_lights].b;
                int l = num_lights - 1;
                if (S.advanced_lighting && l >= 0) {
                    float inten = std::min(1.0f, nrm[0] * ldir[l][0] + nrm[1] * ldir[l][1] + nrm[2] * ldir[l][2]);
                    if (inten > 0) { lr += S.lights[l].r * inten; lg += S.lights[l].g * inten; lb += S.lights[l].b * inten; }
                }
                for (l = num_lights - 2; l >= 0; l--) {
                    const Light& L = S.lights[l];
                    const float vx = px - L.pos[0], vy = py - L.pos[1], vz = pz - L.pos[2];
                    const float len = 2.0f * (vx * vx + vy * vy + vz * vz) / 65536.0f;
                    float inten = len > 0 ? std::min(1.0f, L.ca / len) : 1.0f;
                    if (S.advanced_lighting && point_lighting)
                        inten *= std::min(1.0f, nrm[0] * ldir[l][0] + nrm[1] * ldir[l][1] + nrm[2] * ldir[l][2]);
                    if (inten > 0) { lr += L.r * inten; lg += L.g * inten; lb += L.b * inten; }
                }
                // the colour bytes held the normal when the advanced lighting is off; the game's own colour is
                // in the vertex when it is on
                r = (float)(uint8_t)(std::min(1.0f, lr) * rv.r);
                g = (float)(uint8_t)(std::min(1.0f, lg) * rv.g);
                bl = (float)(uint8_t)(std::min(1.0f, lb) * rv.b);
            }
        }
        // texture scale
        o.s = s * ((float)S.tex_sc / 65536.0f) / 32.0f;
        o.t = t * ((float)S.tex_tc / 65536.0f) / 32.0f;
        o.rgba[0] = (uint8_t)r; o.rgba[1] = (uint8_t)g; o.rgba[2] = (uint8_t)bl; o.rgba[3] = (uint8_t)a;
        if (S.geom & G_FOG) {
            float w = o.cw == 0.0f ? 1e-6f : o.cw;
            float f = (std::max(o.cz, 0.0f) / w) * (float)S.fog_mul + (float)S.fog_off;
            o.rgba[3] = to8(f / 255.0f);
        }
        // clip flags with the 2x guard band
        uint8_t cf = 0; const float w2 = o.cw * 2.0f;
        if (o.cx < -w2) cf |= 1; if (o.cx > w2) cf |= 2;
        if (o.cy < -w2) cf |= 4; if (o.cy > w2) cf |= 8;
        if (o.cz < -o.cw) cf |= 16; if (o.cz > o.cw) cf |= 32;
        o.clip = cf;
        if (g_dump && i < 2) std::fprintf(stderr, "[vtx] slot %d raw %d,%d,%d flag %d col %d,%d,%d,%d -> rgba %d,%d,%d,%d clip %g,%g,%g,%g lit %d nl %d adv %d amb %.2f,%.2f,%.2f\n", slot, rv.x, rv.y, rv.z, rv.flag, rv.r, rv.g, rv.b, rv.a, o.rgba[0], o.rgba[1], o.rgba[2], o.rgba[3], o.cx, o.cy, o.cz, o.cw, (int)lighting, num_lights, (int)S.advanced_lighting, S.lights[num_lights].r, S.lights[num_lights].g, S.lights[num_lights].b);
        g_slot_epoch[slot] = 0;   // pool copy is stale
        g_stats.verts++;
    }
}

inline int pool_vertex(int slot) {
    if (g_slot_epoch[slot] == g_epoch) return g_slot_pool[slot];
    const SVtx& v = S.vtx[slot];
    gfx::Vtx o;
    o.x = v.cx; o.y = v.cy; o.z = v.cz; o.w = v.cw == 0.0f ? 1e-6f : v.cw;
    o.s = v.s; o.t = v.t;
    o.r = v.rgba[0]; o.g = v.rgba[1]; o.b = v.rgba[2]; o.a = v.rgba[3];
    o.pad[0] = o.pad[1] = o.pad[2] = o.pad[3] = 0;
    g_pool.push_back(o);
    g_slot_epoch[slot] = g_epoch;
    g_slot_pool[slot] = (int)g_pool.size() - 1;
    return g_slot_pool[slot];
}

void do_tri(int a, int b, int c) {
    if (a > 31 || b > 31 || c > 31) return;
    if ((S.vtx[a].clip & S.vtx[b].clip & S.vtx[c].clip) != 0) return;   // outside one plane entirely
    if (!prepare_draw(false, false)) return;
    if (g_pool.size() > 65000) { flush(); g_batch_ctx = g_ctx; g_have_batch = true; }
    int ia = pool_vertex(a), ib = pool_vertex(b), ic = pool_vertex(c);
    g_idx.push_back((uint16_t)ia); g_idx.push_back((uint16_t)ib); g_idx.push_back((uint16_t)ic);
}

// ------------------------------------------------------------------------------------------ RDP: rectangles
void rect_draw(int ulx4, int uly4, int lrx4, int lry4, int tile, bool textured, float s0, float t0, float dsdx, float dtdy, bool flip) {
    Target* tg = cur_target();
    if (!tg) return;
    const uint32_t cyc = (S.om_h >> 20) & 3;
    float x0 = ulx4 / 4.0f, y0 = uly4 / 4.0f, x1 = lrx4 / 4.0f, y1 = lry4 / 4.0f;
    if (cyc >= 2) { x1 += 1.0f; y1 += 1.0f; }
    if (cyc == 2) { dsdx *= 0.25f; }
    float w = (float)tg->w, h = (float)tg->h;
    // texture state: for rectangles the tile is the command's
    uint8_t keep = S.tex_tile;
    S.tex_tile = (uint8_t)tile;
    if (!prepare_draw(true, textured)) { S.tex_tile = keep; return; }
    S.tex_tile = keep;
    float ws = x1 - x0, hs = y1 - y0;
    float u0 = s0, v0 = t0, u1, v1, u2, v2;
    if (!flip) { u1 = s0 + dsdx * ws; v1 = t0; u2 = s0; v2 = t0 + dtdy * hs; }
    else { u1 = s0; v1 = t0 + dtdy * ws; u2 = s0 + dsdx * hs; v2 = t0; }
    float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
    float us[4] = {u0, u1, u1 + (u2 - u0), u2}, vs[4] = {v0, v1, v1 + (v2 - v0), v2};
    int base = (int)g_pool.size();
    for (int i = 0; i < 4; i++) {
        gfx::Vtx v{};
        v.x = xs[i] / w * 2.0f - 1.0f; v.y = 1.0f - ys[i] / h * 2.0f; v.z = 0.0f; v.w = 1.0f;
        v.s = us[i]; v.t = vs[i];
        v.r = v.g = v.b = v.a = 255;
        g_pool.push_back(v);
    }
    uint16_t id[6] = {(uint16_t)base, (uint16_t)(base + 1), (uint16_t)(base + 2), (uint16_t)base, (uint16_t)(base + 2), (uint16_t)(base + 3)};
    for (uint16_t i : id) g_idx.push_back(i);
    flush();   // rectangles do not share a batch with triangles' vertex slots
    g_stats.rects++;
}

void fill_or_clear(int ulx4, int uly4, int lrx4, int lry4) {
    // a fill of the depth image clears the depth buffer
    uint32_t phys = S.cimg_addr & RD_MASK;
    if (S.zimg_addr && phys == (S.zimg_addr & RD_MASK)) {
        flush();
        g_depth_epoch++;
        Target* tg = cur_target();
        if (tg) { tg->depth_epoch = g_depth_epoch; float z[4] = {0, 0, 0, 0}; int sc[4] = {0, 0, tg->pw, tg->ph}; gfx::rt_clear(tg->rt, false, true, z, sc); }
        return;
    }
    rect_draw(ulx4, uly4, lrx4, lry4, 0, false, 0, 0, 0, 0, false);
}

// ------------------------------------------------------------------------------------------ RDP: loads
void load_from_image_target(uint32_t src_phys, int tmem_word) {
    // is the image a render target? (shadow silhouettes, framebuffer copies)
    int ti = find_target(src_phys & RD_MASK, true);
    RtSrc& rs = S.rt_src[tmem_word & 511];
    // a buffer counts while the memory behind it is as it was when it was last drawn: the game reuses memory
    // that once held a framebuffer, and a CPU write there leaves a different sample
    if (ti >= 0 && g_targets[ti].drawn && g_targets[ti].sig == rdram_sig(g_targets[ti])) {
        const Target& t = g_targets[ti];
        uint32_t off = (src_phys & RD_MASK) - t.addr;
        rs.valid = true; rs.target = ti;
        rs.x0 = (float)((off / 2) % (uint32_t)t.w);
        rs.y0 = (float)((off / 2) / (uint32_t)t.w);
    } else rs.valid = false;
}

void do_load_block(const Tile& T, int tile, uint32_t w0, uint32_t w1) {
    uint32_t uls = (w0 >> 12) & 0xFFF, ult = w0 & 0xFFF, lrs = (w1 >> 12) & 0xFFF, dxt = w1 & 0xFFF;
    Tile& TT = S.tiles[tile];
    TT.uls = uls; TT.ult = ult; TT.lrs = lrs; TT.lrt = dxt;
    if (uls > lrs || lrs >= 0x800) return;
    uint32_t bytes_per_row = ((uint32_t)S.timg_w << S.timg_siz) >> 1;
    uint32_t src = S.timg_addr + ((uls << S.timg_siz) >> 1) + bytes_per_row * ult;
    uint32_t words = ((lrs - uls) >> (4 - T.siz)) + 1;
    uint32_t dst = (uint32_t)T.tmem * 8;
    load_from_image_target(src, T.tmem);
    bool rgba32 = (T.siz == 3 && T.fmt == 0);
    if (rgba32) {
        for (uint32_t k = 0; k < words; k++) {
            // two texels per source word: RG to the low bank, BA to the high bank, four bytes each
            uint32_t sa = src + k * 8;
            uint32_t t = (k * dxt) >> 11;
            uint32_t da = (dst + k * 4) & 0x7FF;
            if (t & 1) da ^= 4;
            // (k texels pairs map to 4 bytes of each bank)
            for (int q = 0; q < 2; q++) {
                uint8_t r = R8(sa + q * 4), g = R8(sa + q * 4 + 1), b = R8(sa + q * 4 + 2), a = R8(sa + q * 4 + 3);
                uint32_t ba = (da + q * 2) & 0x7FF;
                S.tmem[(ba) ^ 3] = r; S.tmem[(ba + 1) ^ 3] = g;
                S.tmem[(ba + 0x800) ^ 3] = b; S.tmem[(ba + 0x801) ^ 3] = a;
            }
        }
        return;
    }
    for (uint32_t k = 0; k < words; k++) {
        uint32_t t = (k * dxt) >> 11;
        uint32_t da = (dst + k * 8) & 0xFFF;
        uint32_t sa = src + k * 8;
        uint32_t w_a = R32(sa), w_b = R32(sa + 4);
        if (t & 1) std::swap(w_a, w_b);
        if (da + 8 <= 4096) { std::memcpy(S.tmem + da, &w_a, 4); std::memcpy(S.tmem + da + 4, &w_b, 4); }
    }
}

void do_load_tile(const Tile& T, int tile, uint32_t w0, uint32_t w1) {
    Tile& TT = S.tiles[tile];
    TT.uls = (w0 >> 12) & 0xFFF; TT.ult = w0 & 0xFFF; TT.lrs = (w1 >> 12) & 0xFFF; TT.lrt = w1 & 0xFFF;
    uint32_t bytes_per_row = ((uint32_t)S.timg_w << S.timg_siz) >> 1;
    uint32_t src = S.timg_addr + (((uint32_t)(TT.uls >> 2) << S.timg_siz) >> 1) + bytes_per_row * (TT.ult >> 2);
    uint32_t rows = 1 + ((TT.lrt >> 2) - (TT.ult >> 2));
    uint32_t tw = (TT.lrs >> 2) - (TT.uls >> 2);
    uint32_t words = (tw >> (4 - T.siz)) + 1;
    uint32_t dst = (uint32_t)T.tmem * 8, stride = (uint32_t)T.line * 8;
    load_from_image_target(src, T.tmem);
    if (T.siz == 3 && T.fmt == 0) {
        for (uint32_t r = 0; r < rows; r++)
            for (uint32_t k = 0; k < words; k++) {
                uint32_t sa = src + r * bytes_per_row + k * 8;
                uint32_t da = (dst + r * stride + k * 4) & 0x7FF;
                if (r & 1) da ^= 4;
                for (int q = 0; q < 2; q++) {
                    uint32_t ba = (da + q * 2) & 0x7FF;
                    S.tmem[ba ^ 3] = R8(sa + q * 4); S.tmem[(ba + 1) ^ 3] = R8(sa + q * 4 + 1);
                    S.tmem[(ba + 0x800) ^ 3] = R8(sa + q * 4 + 2); S.tmem[(ba + 0x801) ^ 3] = R8(sa + q * 4 + 3);
                }
            }
        return;
    }
    for (uint32_t r = 0; r < rows; r++) {
        for (uint32_t k = 0; k < words; k++) {
            uint32_t sa = src + r * bytes_per_row + k * 8;
            uint32_t da = (dst + r * stride + k * 8) & 0xFFF;
            uint32_t w_a = R32(sa), w_b = R32(sa + 4);
            if (r & 1) std::swap(w_a, w_b);
            if (da + 8 <= 4096) { std::memcpy(S.tmem + da, &w_a, 4); std::memcpy(S.tmem + da + 4, &w_b, 4); }
        }
    }
}

void do_load_tlut(const Tile& T, int tile, uint32_t w0, uint32_t w1) {
    Tile& TT = S.tiles[tile];
    TT.uls = (w0 >> 12) & 0xFFF; TT.ult = w0 & 0xFFF; TT.lrs = (w1 >> 12) & 0xFFF; TT.lrt = w1 & 0xFFF;
    uint32_t count = ((TT.lrs >> 2) - (TT.uls >> 2)) + 1;
    uint32_t src = S.timg_addr + (TT.uls >> 2) * 2;
    int base = ((int)T.tmem - 256) * 4;
    for (uint32_t k = 0; k < count; k++) {
        int idx = base + (int)k;
        if (idx >= 0 && idx < 512) S.pal[idx] = R16(src + k * 2);
    }
}

// ------------------------------------------------------------------------------------------ command loop
void set_geometry(uint32_t off_mask, uint32_t on_mask) {
    // CBFD keeps G_LIGHTING / G_TEXTURE_GEN aside (they are done on the CPU)
    const uint32_t keep = G_LIGHTING | G_TEXTURE_GEN | G_TEXTURE_GEN_LINEAR;
    uint32_t prev = S.geom | (S.cbfd_light ? G_LIGHTING : 0) | (S.cbfd_texgen ? G_TEXTURE_GEN : 0) | (S.cbfd_texgen_lin ? G_TEXTURE_GEN_LINEAR : 0);
    uint32_t req = (prev & off_mask) | on_mask;
    S.cbfd_light = (req & G_LIGHTING) != 0;
    S.cbfd_texgen = (req & G_TEXTURE_GEN) != 0;
    S.cbfd_texgen_lin = (req & G_TEXTURE_GEN_LINEAR) != 0;
    S.geom = req & ~keep;
}

void do_set_light(int index, uint32_t addr) {
    if (index < 0 || index >= 13) return;
    Light& L = S.lights[index];
    L.r = R8(addr) / 255.0f; L.g = R8(addr + 1) / 255.0f; L.b = R8(addr + 2) / 255.0f;
    float dx = S8(addr + 8), dy = S8(addr + 9), dz = S8(addr + 10);
    float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len > 0) { dx /= len; dy /= len; dz /= len; }
    L.dir[0] = dx; L.dir[1] = dy; L.dir[2] = dz;
    L.pos[0] = S16(addr + 32); L.pos[1] = S16(addr + 34); L.pos[2] = S16(addr + 36);
    L.ca = R8(addr + 12) / 16.0f;
}

void do_lookat(int n, uint32_t addr) {
    float d[3] = {(float)S8(addr + 8), (float)S8(addr + 9), (float)S8(addr + 10)};
    float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    float* dst = n ? S.look_y : S.look_x;
    if (len > 0) { dst[0] = d[0] / len; dst[1] = d[1] / len; dst[2] = d[2] / len; } else dst[0] = dst[1] = dst[2] = 0;
}

void do_coord_mod(uint32_t w0, uint32_t w1) {
    if (w0 & 8) return;
    uint32_t idx = (w0 >> 1) & 3, pos = w0 & 0x30;
    float* mod = S.coord_mod;
    if (pos == 0x00) { mod[0 + idx] = (float)(int16_t)(w1 >> 16); mod[1 + idx] = (float)(int16_t)(w1 & 0xFFFF); }
    else if (pos == 0x10) {
        mod[4 + idx] = (float)(w1 >> 16) / 65536.0f; mod[5 + idx] = (float)(w1 & 0xFFFF) / 65536.0f;
        mod[12 + idx] = mod[0 + idx] + mod[4 + idx]; mod[13 + idx] = mod[1 + idx] + mod[5 + idx];
    } else if (pos == 0x20) { mod[8 + idx] = (float)(int16_t)(w1 >> 16); mod[9 + idx] = (float)(int16_t)(w1 & 0xFFFF); }
}

void set_other_mode(bool high, uint32_t w0, uint32_t w1) {
    uint32_t len = (w0 & 0xFF) + 1;
    int sh = 32 - (int)((w0 >> 8) & 0xFF) - (int)len;
    if (sh < 0) sh = 0;
    uint32_t mask = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << sh;
    uint32_t& om = high ? S.om_h : S.om_l;
    om = (om & ~mask) | (w1 & mask);
}

void run_dl(uint32_t addr) {
    uint32_t stack[18];
    int sp = 0;
    uint32_t pc = seg_addr(addr);
    int budget = 2000000;
    for (;;) {
        if (--budget <= 0) { std::fprintf(stderr, "[f3d] display list too long, stopped\n"); return; }
        const uint32_t w0 = R32(pc), w1 = R32(pc + 4);
        pc += 8;
        const uint32_t op = w0 >> 24;
        g_stats.cmds++;
        if (g_dump) std::fprintf(stderr, "[dl] %06x: %08x %08x  (cimg %06x w%d  zimg %06x  om %06x %08x  geom %x vp %.0f,%.0f,%.0f,%.0f)\n", pc - 8, w0, w1, S.cimg_addr, S.cimg_w, S.zimg_addr, S.om_h, S.om_l, S.geom, S.vp_scale[0], S.vp_scale[1], S.vp_trans[0], S.vp_trans[1]);
        if (op >= 0x10 && op <= 0x1F) {   // CBFD four-triangle command
            auto f = [](uint32_t w, int sh, int bits) { return (int)((w >> sh) & ((1u << bits) - 1)); };
            int v[12] = {f(w0, 23, 5), f(w0, 18, 5), (f(w0, 15, 3) << 2) | f(w1, 30, 2),
                         f(w0, 10, 5), f(w0, 5, 5), f(w0, 0, 5),
                         f(w1, 25, 5), f(w1, 20, 5), f(w1, 15, 5),
                         f(w1, 10, 5), f(w1, 5, 5), f(w1, 0, 5)};
            for (int t = 0; t < 4; t++) {
                int a = v[t * 3], b = v[t * 3 + 1], c = v[t * 3 + 2];
                if (a != b && b != c && a != c) do_tri(a, b, c);
            }
            continue;
        }
        switch (op) {
        case 0x00: break;   // G_NOOP
        case 0x01: do_vtx(w0, w1); break;
        case 0x02: {   // G_MODIFYVTX
            int slot = (int)((w0 & 0xFFFF) >> 1), what = (w0 >> 16) & 0xFF;
            if (slot < 32) {
                SVtx& v = S.vtx[slot];
                if (what == 0x10) { v.rgba[0] = w1 >> 24; v.rgba[1] = w1 >> 16; v.rgba[2] = w1 >> 8; v.rgba[3] = w1; }
                else if (what == 0x14) { v.s = (int16_t)(w1 >> 16) / 32.0f; v.t = (int16_t)(w1 & 0xFFFF) / 32.0f; }
                g_slot_epoch[slot] = 0;
            }
            break;
        }
        case 0x03: {   // G_CULLDL
            int a = (int)((w0 & 0xFFFF) / 2), b = (int)((w1 & 0xFFFF) / 2);
            if (a > b || b > 31) break;
            uint8_t all = 0xFF;
            for (int i = a; i <= b; i++) all &= S.vtx[i].clip;
            if (all) { if (sp == 0) { flush(); return; } pc = stack[--sp]; }
            break;
        }
        case 0x04: {   // G_BRANCH_Z: branch when the vertex is nearer than zval
            int slot = (int)((w0 >> 1) & 0x7FF);
            if (slot > 31) break;
            const SVtx& v = S.vtx[slot];
            bool behind = v.cw <= 0.0f;
            float z = v.cw != 0.0f ? v.cz / v.cw : 0.0f;
            float zs = z * S.vp_scale[2] + S.vp_trans[2];
            if (behind || zs < (float)w1 / 65536.0f) pc = seg_addr(S.half1);
            break;
        }
        case 0x05: do_tri((w0 >> 17) & 0x7F, (w0 >> 9) & 0x7F, (w0 >> 1) & 0x7F); break;
        case 0x06: case 0x07:
            do_tri((w0 >> 17) & 0x7F, (w0 >> 9) & 0x7F, (w0 >> 1) & 0x7F);
            do_tri((w1 >> 17) & 0x7F, (w1 >> 9) & 0x7F, (w1 >> 1) & 0x7F);
            break;
        case 0x08: break;   // line
        case 0xD7: {        // G_TEXTURE
            S.tex_tile = (w0 >> 8) & 7; S.tex_level = (w0 >> 11) & 7; S.tex_on = ((w0 >> 1) & 0x7F) != 0;
            S.tex_sc = (uint16_t)(w1 >> 16); S.tex_tc = (uint16_t)w1;
            break;
        }
        case 0xD8: {        // G_POPMTX
            int n = (int)(w1 >> 6);
            S.mv_top = std::max(0, S.mv_top - std::max(n, 1));
            S.mvp_dirty = true;
            break;
        }
        case 0xD9: set_geometry(w0 & 0xFFFFFF, w1); break;
        case 0xDA: {        // G_MTX
            uint8_t fl = (uint8_t)((w0 & 0xFF) ^ 1);
            Mat m; mat_load(m, seg_addr(w1));
            if (fl & 4) {   // projection
                if (fl & 2) std::memcpy(S.proj, m, sizeof(Mat)); else mat_mul(S.proj, m, S.proj);
            } else {
                if ((fl & 1) && S.mv_top < 10) { std::memcpy(S.mv[S.mv_top + 1], S.mv[S.mv_top], sizeof(Mat)); S.mv_top++; }
                if (fl & 2) std::memcpy(S.mv[S.mv_top], m, sizeof(Mat)); else mat_mul(S.mv[S.mv_top], m, S.mv[S.mv_top]);
            }
            S.mvp_dirty = true;
            break;
        }
        case 0xDB: {        // G_MOVEWORD
            uint32_t type = (w0 >> 16) & 0xFF;
            switch (type) {
            case 2: S.light_count = (int)(w1 / 48); break;                      // G_MW_NUMLIGHT (bytes, CBFD: 48 per light)
            case 6: S.segs[(w0 >> 2) & 0xF] = w1 & 0xFFFFFF; break;             // G_MW_SEGMENT
            case 8: S.fog_mul = (int16_t)(w1 >> 16); S.fog_off = (int16_t)(w1 & 0xFFFF); break;   // G_MW_FOG
            case 0x10: do_coord_mod(w0, w1); break;                              // G_MW_COORD_MOD
            default: break;
            }
            break;
        }
        case 0xDC: {        // G_MOVEMEM
            switch (w0 & 0xFF) {
            case 8: {       // viewport
                uint32_t a = seg_addr(w1);
                S.vp_scale[0] = S16(a) / 4.0f; S.vp_scale[1] = S16(a + 2) / 4.0f; S.vp_scale[2] = (float)S16(a + 4); S.vp_scale[3] = (float)S16(a + 6);
                S.vp_trans[0] = S16(a + 8) / 4.0f; S.vp_trans[1] = S16(a + 10) / 4.0f; S.vp_trans[2] = (float)S16(a + 12); S.vp_trans[3] = (float)S16(a + 14);
                break;
            }
            case 10: {      // light / look-at
                uint32_t n = ((w0 >> 5) & 0x3FFF) / 48;
                if (n < 2) do_lookat((int)n, seg_addr(w1)); else do_set_light((int)n - 2, seg_addr(w1));
                break;
            }
            case 14: S.normal_base = seg_addr(w1); break;   // G_MV_NORMALES
            default: break;
            }
            break;
        }
        case 0xDD: S.advanced_lighting = true; break;   // G_LOAD_UCODE: switches on the advanced lighting
        case 0xDE: {        // G_DL
            if (sp < 17 || (w0 >> 16 & 1)) {
                if (!((w0 >> 16) & 1)) stack[sp++] = pc;
                pc = seg_addr(w1);
            }
            break;
        }
        case 0xDF: if (sp == 0) { flush(); return; } pc = stack[--sp]; break;   // G_ENDDL
        case 0xE0: break;   // G_SPNOOP (RT64 hook words are ignored)
        case 0xE1: S.half1 = w1; break;
        case 0xF1: S.half2 = w1; break;
        case 0xE2: set_other_mode(false, w0, w1); break;
        case 0xE3: set_other_mode(true, w0, w1); break;
        case 0xEF: S.om_h = w0 & 0xFFFFFF; S.om_l = w1; break;
        case 0xE4: case 0xE5: {   // texture rectangle (+ the two half words that follow)
            uint32_t h1 = R32(pc + 4), h2 = R32(pc + 12);
            pc += 16;
            int lrx = (w0 >> 12) & 0xFFF, lry = w0 & 0xFFF, tile = (w1 >> 24) & 7, ulx = (w1 >> 12) & 0xFFF, uly = w1 & 0xFFF;
            float s0 = (int16_t)(h1 >> 16) / 32.0f, t0 = (int16_t)(h1 & 0xFFFF) / 32.0f;
            float dsdx = (int16_t)(h2 >> 16) / 1024.0f, dtdy = (int16_t)(h2 & 0xFFFF) / 1024.0f;
            rect_draw(ulx, uly, lrx, lry, tile, true, s0, t0, dsdx, dtdy, op == 0xE5);
            break;
        }
        case 0x64: {   // RT64 extended GBI, as emitted by the host's hooks
            uint32_t sub = w0 & 0xFFFFFF;
            if (sub == 2) {   // G_EX_TEXRECT_V1: signed 10.2 corners
                uint32_t a0 = R32(pc), a1 = R32(pc + 4), b0 = R32(pc + 8), b1 = R32(pc + 12);
                pc += 16;
                int tile = w1 & 7;
                int ulx = (int16_t)(a0 >> 16), uly = (int16_t)(a0 & 0xFFFF), lrx = (int16_t)(a1 >> 16), lry = (int16_t)(a1 & 0xFFFF);
                float s0 = (int16_t)(b0 >> 16) / 32.0f, t0 = (int16_t)(b0 & 0xFFFF) / 32.0f;
                float dsdx = (int16_t)(b1 >> 16) / 1024.0f, dtdy = (int16_t)(b1 & 0xFFFF) / 1024.0f;
                rect_draw(ulx, uly, lrx, lry, tile, true, s0, t0, dsdx, dtdy, false);
            } else if (sub == 3) {   // G_EX_FILLRECT_V1
                uint32_t a0 = R32(pc), a1 = R32(pc + 4);
                pc += 8;
                fill_or_clear((int16_t)(a0 >> 16), (int16_t)(a0 & 0xFFFF), (int16_t)(a1 >> 16), (int16_t)(a1 & 0xFFFF));
            } else if (sub == 5) {   // G_EX_SETSCISSOR_V1
                uint32_t a0 = R32(pc), a1 = R32(pc + 4);
                pc += 8;
                flush();
                S.sc[0] = std::max(0, (int)(int16_t)(a0 >> 16)); S.sc[1] = std::max(0, (int)(int16_t)(a0 & 0xFFFF));
                S.sc[2] = std::max(0, (int)(int16_t)(a1 >> 16)); S.sc[3] = std::max(0, (int)(int16_t)(a1 & 0xFFFF));
            } else if (sub == 0x17 || sub == 0x18) {
                // push/pop scissor: ignore (the next scissor command sets it again)
            }
            break;
        }
        case 0xE6: case 0xE7: case 0xE8: case 0xE9: break;   // syncs
        case 0xEA: case 0xEB: case 0xEC: break;              // key, convert
        case 0xED: {   // G_SETSCISSOR
            flush();
            S.sc[0] = (w0 >> 12) & 0xFFF; S.sc[1] = w0 & 0xFFF; S.sc[2] = (w1 >> 12) & 0xFFF; S.sc[3] = w1 & 0xFFF;
            break;
        }
        case 0xEE: S.prim_z = (uint16_t)(w1 >> 16); break;
        case 0xF0: { Tile T = S.tiles[(w1 >> 24) & 7]; do_load_tlut(T, (w1 >> 24) & 7, w0, w1); break; }
        case 0xF2: {   // G_SETTILESIZE
            Tile& T = S.tiles[(w1 >> 24) & 7];
            T.uls = (w0 >> 12) & 0xFFF; T.ult = w0 & 0xFFF; T.lrs = (w1 >> 12) & 0xFFF; T.lrt = w1 & 0xFFF; T.sized = true;
            break;
        }
        case 0xF3: { int t = (w1 >> 24) & 7; Tile T = S.tiles[t]; do_load_block(T, t, w0, w1); break; }
        case 0xF4: { int t = (w1 >> 24) & 7; Tile T = S.tiles[t]; do_load_tile(T, t, w0, w1); break; }
        case 0xF5: {   // G_SETTILE
            Tile& T = S.tiles[(w1 >> 24) & 7];
            T.fmt = (w0 >> 21) & 7; T.siz = (w0 >> 19) & 3; T.line = (w0 >> 9) & 0x1FF; T.tmem = w0 & 0x1FF;
            T.pal = (w1 >> 20) & 15; T.cmt = (w1 >> 18) & 3; T.maskt = (w1 >> 14) & 15; T.shiftt = (w1 >> 10) & 15;
            T.cms = (w1 >> 8) & 3; T.masks = (w1 >> 4) & 15; T.shifts = w1 & 15;
            T.sized = false;
            break;
        }
        case 0xF6: {   // G_FILLRECT
            int lrx = (w0 >> 12) & 0xFFF, lry = w0 & 0xFFF, ulx = (w1 >> 12) & 0xFFF, uly = w1 & 0xFFF;
            fill_or_clear(ulx, uly, lrx, lry);
            break;
        }
        case 0xF7: S.fill_color = w1; break;
        case 0xF8: for (int i = 0; i < 4; i++) S.fogc[i] = ((w1 >> (24 - 8 * i)) & 255) / 255.0f; break;
        case 0xF9: for (int i = 0; i < 4; i++) S.blendc[i] = ((w1 >> (24 - 8 * i)) & 255) / 255.0f; break;
        case 0xFA: for (int i = 0; i < 4; i++) S.prim[i] = ((w1 >> (24 - 8 * i)) & 255) / 255.0f; S.prim_lod_frac = w0 & 0xFF; break;
        case 0xFB: for (int i = 0; i < 4; i++) S.env[i] = ((w1 >> (24 - 8 * i)) & 255) / 255.0f; break;
        case 0xFC: {   // G_SETCOMBINE
            auto bits = [](uint32_t w, int sh, int n) { return (uint8_t)((w >> sh) & ((1u << n) - 1)); };
            S.cc[0][0][0] = bits(w0, 20, 4); S.cc[0][0][2] = bits(w0, 15, 5); S.cc[0][1][0] = bits(w0, 12, 3); S.cc[0][1][2] = bits(w0, 9, 3);
            S.cc[1][0][0] = bits(w0, 5, 4);  S.cc[1][0][2] = bits(w0, 0, 5);
            S.cc[0][0][1] = bits(w1, 28, 4); S.cc[0][0][3] = bits(w1, 15, 3); S.cc[0][1][1] = bits(w1, 12, 3); S.cc[0][1][3] = bits(w1, 9, 3);
            S.cc[1][0][1] = bits(w1, 24, 4); S.cc[1][1][0] = bits(w1, 21, 3); S.cc[1][1][2] = bits(w1, 18, 3);
            S.cc[1][0][3] = bits(w1, 6, 3);  S.cc[1][1][1] = bits(w1, 3, 3); S.cc[1][1][3] = bits(w1, 0, 3);
            break;
        }
        case 0xFD: S.timg_fmt = (w0 >> 21) & 7; S.timg_siz = (w0 >> 19) & 3; S.timg_w = (int)(w0 & 0xFFF) + 1; S.timg_addr = seg_addr(w1); break;
        case 0xFE: S.zimg_addr = seg_addr(w1); break;
        case 0xFF: {
            flush();
            S.cimg_siz = (w0 >> 19) & 3; S.cimg_w = (int)(w0 & 0xFFF) + 1; S.cimg_addr = seg_addr(w1);
            select_target();
            break;
        }
        default:
            g_unknown_ops[op]++;
            break;
        }
    }
}

}  // namespace

// ------------------------------------------------------------------------------------------ public
void init(uint8_t* rdram, const Config& cfg) {
    g_rd = rdram;
    g_cfg = cfg;
    g_trace = std::getenv("CONKER_TRACE_DL") != nullptr;
    if (const char* d = std::getenv("CONKER_DUMP_TASK")) g_dump_task = (uint32_t)std::atoi(d);
    mat_ident(S.proj);
    for (auto& m : S.mv) mat_ident(m);
    S.cc[0][0][0] = 8; S.cc[1][0][0] = 8;
}

void shutdown() {
    for (auto& kv : g_texcache) gfx::tex_delete(kv.second.id);
    g_texcache.clear();
}

void run_task(uint32_t dl_addr) {
    // per-task reset of what the microcode resets
    S.advanced_lighting = false;
    S.mv_top = 0;
    S.mvp_dirty = true;
    std::memset(S.segs, 0, sizeof(S.segs));
    g_epoch++;
    for (int i = 0; i < 34; i++) g_slot_epoch[i] = 0;
    g_pool.clear(); g_idx.clear(); g_have_batch = false;
    if (g_cur_target >= 0 && g_targets[g_cur_target].rt < 0) g_cur_target = -1;
    // keep the colour image from the last task if the list does not set one
    if (S.cimg_addr && g_cur_target < 0) select_target();
    g_dump = (g_task_no == g_dump_task);
    g_task_no++;
    run_dl(dl_addr);
    flush();
    for (auto& t : g_targets) if (t.rt >= 0 && t.touched) { t.sig = rdram_sig(t); t.touched = false; }
    if (g_dump) {
        for (size_t i = 0; i < g_targets.size(); i++) {
            if (g_targets[i].rt < 0) continue;
            std::vector<uint8_t> px; int w, h;
            gfx::screenshot_rgba(g_targets[i].rt, px, &w, &h);
            char name[256]; std::snprintf(name, sizeof name, "/tmp/claude-0/s/565085732963/scratchpad/conker/run1/rt%zu_task%u.ppm", i, g_task_no - 1);
            FILE* f = std::fopen(name, "wb");
            if (f) { std::fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = h - 1; y >= 0; y--) for (int x = 0; x < w; x++) std::fwrite(&px[((size_t)y * w + x) * 4], 1, 3, f); std::fclose(f); }
        }
    }
    g_dump = false;
}

int target_for_origin(uint32_t origin, int* w, int* h) {
    uint32_t o = origin & RD_MASK;
    int best = -1;
    for (size_t i = 0; i < g_targets.size(); i++) {
        const Target& t = g_targets[i];
        if (t.rt < 0 || !t.main) continue;
        if (o >= t.addr && o < t.addr + (uint32_t)t.w * t.h * 2 && (best < 0 || t.addr > g_targets[best].addr)) best = (int)i;
    }
    if (best < 0) return -1;
    g_targets[best].last_use = g_frame;   // being shown counts as use: a paused game draws its frozen picture as a texture
    if (w) *w = g_targets[best].w;
    if (h) *h = g_targets[best].h;
    return g_targets[best].rt;
}

void end_frame() {
    g_frame++;
    for (auto& t : g_targets) {
        if (t.rt >= 0 && t.last_use + 300 < g_frame && g_cur_target != (int)(&t - &g_targets[0])) {
            gfx::rt_destroy(t.rt);
            t.rt = -1;
        }
    }
    texcache_age();
}

const FrameStats& frame_stats() { return g_stats; }
void reset_frame_stats() { std::memset(&g_stats, 0, sizeof(g_stats)); }

}  // namespace f3d
