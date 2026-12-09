// PiDen build of Conker's Bad Fur Day: our own RDP/RSP display-list interpreter (f3d_interp.cpp) and its
// OpenGL ES 2.0 back end (gles2_backend.cpp). Written for this port; see ports/conker/README.md.
#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

struct SDL_Window;

namespace gfx {

// ---------------------------------------------------------------------------------------------- vertices
// What the interpreter hands the back end: clip-space position (GL clips it), texture coordinates in
// texels (already scaled by G_TEXTURE), shade colour (alpha = fog factor when G_FOG is on).
struct Vtx {
    float x, y, z, w;
    float s, t;
    uint8_t r, g, b, a;
    uint8_t pad[4];
};
static_assert(sizeof(Vtx) == 32, "Vtx layout");

// ---------------------------------------------------------------------------------------------- pipeline
// Everything that selects a shader. Plain data: hashed and compared as bytes.
struct Pipe {
    uint8_t cc[2][2][4];   // [cycle][0 rgb, 1 alpha][a b c d] raw N64 selector values
    uint8_t cycles;        // 1, 2; 3 = copy; 4 = fill
    uint8_t tex;           // bit0: TEXEL0 used, bit1: TEXEL1 used
    uint8_t fog;           // 0 none, 1 factor = shade alpha, 2 factor = fog colour alpha, 3 factor = 1
    uint8_t blend;         // 0 none (opaque), 1 alpha = combiner alpha, 2 alpha = shade alpha, 3 alpha = fog alpha
    uint8_t atest;         // 0 none, 1 threshold from blend colour alpha, 2 fixed (cvg x alpha / texture edge)
    uint8_t shade_fog_a;   // vertex alpha is the fog factor (G_FOG): shade alpha reads 1 in the combiner
    uint8_t pad[2];
    bool operator==(const Pipe& o) const;
};

struct TexBinding {
    uint32_t id = 0;        // GL texture
    uint8_t wrapS = 0, wrapT = 0;   // 0 repeat, 1 mirror, 2 clamp
    uint8_t linear = 1;
    uint8_t pad = 0;
    float scale[2] = {1, 1};  // gl_coord = texel * scale + offset
    float offset[2] = {0, 0};
};

struct DrawCtx {
    Pipe pipe;
    TexBinding tex[2];
    float prim[4], env[4], fog[4], blend[4], fillc[4];
    float misc[4];              // prim lod frac, lod frac, k4, k5
    uint8_t depth_test, depth_write, decal, cull;   // cull: bit0 front, bit1 back
    uint8_t zsrc_prim; uint8_t pad8[3];
    float prim_z;
    int32_t vp[4];              // GL viewport in target pixels
    int32_t sc[4];              // GL scissor in target pixels
    int32_t rt;                 // render target handle
};

// ---------------------------------------------------------------------------------------------- back end
struct Stats { uint32_t draws, tris, tex_uploads, tex_bytes, shaders; };

bool init(SDL_Window* window, int frame_w, int frame_h, int out_w, int out_h, bool nearest_present);
void shutdown();
const char* gl_version_string();

// Render targets: one per colour image the game draws to.
int  rt_create(int w, int h);            // pixel size; returns handle
void rt_resize(int rt, int w, int h);
void rt_destroy(int rt);
uint32_t rt_texture(int rt);
void rt_clear(int rt, bool color, bool depth, const float rgba[4], const int sc[4]);
void rt_copy(int dst, int src);           // dst = src (stretched)

// Textures. fmt: 0 RGBA5551, 1 LUMINANCE_ALPHA 8/8, 2 RGBA8888. Returns GL texture id.
uint32_t tex_create(int w, int h, int fmt, const void* data);
void     tex_delete(uint32_t id);

void draw(const DrawCtx& ctx, const Vtx* v, int nv, const uint16_t* idx, int ni);

// Display: show a render target (aspect fitted into the window), swap.
void present(int rt, float u0, float v0, float u1, float v1);   // sub-rectangle of the target's texture
void present_black();
void present_texture16(const uint16_t* big_endian_words_native, int w, int h);  // raw RDRAM framebuffer fallback
void swap();
void window_size(int* w, int* h);
bool screenshot_rgba(int rt, std::vector<uint8_t>& out, int* w, int* h);   // rt < 0: window
Stats& stats();
void set_default_framebuffer();

}  // namespace gfx
