#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <unordered_map>
#include <vector>

#include <SDL.h>

#ifndef _LANGUAGE_C
#define _LANGUAGE_C
#endif
#include <PR/gbi.h>

#include "glad/glad.h"

#include "gfx_cc.h"
#include "gfx_rendering_api.h"
#include "gfx_pc.h"

using namespace std;

struct ShaderProgram {
    GLuint opengl_program_id;
    uint8_t num_inputs;
    bool used_textures[SHADER_MAX_TEXTURES];
    uint8_t num_floats;
    GLint attrib_locations[16];
    uint8_t attrib_sizes[16];
    uint8_t num_attribs;
    GLint frame_count_location;
    GLint noise_scale_location;
    GLint three_point_filter_locations[2];
    GLint tex_size_locations[2]; /* legacy (no textureSize()) only: uniform vec2 uTexSizeN */
};

struct Framebuffer {
    uint32_t width, height;
    bool has_depth_buffer;
    uint32_t msaa_level;
    bool invert_y;

    GLuint fbo, clrbuf, clrbuf_msaa, rbo;
};

static std::map<pair<uint64_t, uint32_t>, struct ShaderProgram> shader_program_pool;
static GLuint opengl_vbo;
static GLuint opengl_vao;
static bool current_depth_mask;

static uint32_t frame_count;

static std::vector<Framebuffer> framebuffers;
static size_t current_framebuffer;
static float current_noise_scale;
static int current_anisotropy_level = 4;   /* B1: sane default (0 was invalid for GL_TEXTURE_MAX_ANISOTROPY) */
static FilteringMode current_filter_mode = FILTER_LINEAR;
static MipmapFilteringMode current_mipmap_filter_mode = MIPMAP_LINEAR;
static bool current_textures_linear_filter[2] = {false, false};

static int gl_glsl_version = 130;
static char gl_glsl_version_str[16] = "130";
static GLenum gl_mirror_clamp = GL_MIRROR_CLAMP_TO_EDGE;
static bool gl_es = false;
static bool gl_core_profile = false;
/* "legacy" = no GLSL textureSize(), no VAO requirement, no framebuffer objects with
 * multisampling: ES 2.0 (Raspberry Pi / VideoCore IV) and desktop GL < 3.0. */
static bool gl_legacy = false;
static bool gl_es2 = false;                 /* strictly an ES 2.0 context */
static bool gl_ext_npot = true;             /* NPOT textures may use REPEAT and mipmaps */
static bool gl_ext_aniso = false;
static float gl_max_aniso_level = 1.0f;
static GLint gl_max_vertex_attribs = 16;
static GLint gl_max_varying_vectors = 16;
static bool gl_debug_errors = false;        /* --debug-gl / GE_GLERR: per-frame glGetError drain */
static uint32_t gl_error_total = 0;
static uint32_t gl_frames_drained = 0;
static uint32_t gl_stat_max_attribs = 0, gl_stat_max_varyings = 0;

/* Per GL texture id size, for legacy shaders that cannot call textureSize(). */
struct GfxTexSize { float w, h; };
/* Deliberately leaked: the render thread can still be drawing while exit() runs static destructors. */
static std::unordered_map<GLuint, GfxTexSize>& gl_tex_sizes = *new std::unordered_map<GLuint, GfxTexSize>();
static GLuint gl_bound_tex[2];
static int gl_active_tile = 0;
static struct ShaderProgram* gl_current_prg = NULL;

static const int GL_ES2_MAX_ATTRIBS = 8;    /* VideoCore IV (vc4) limits, enforced by self-check */
static const int GL_ES2_MAX_VARYINGS = 8;

static int gfx_opengl_get_max_texture_size() {
    GLint max_texture_size;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);
    return max_texture_size;
}

static const char* gfx_opengl_get_name() {
    return "OpenGL";
}

/* Is `name` in the context's extension list? (glad has no OES_* flags baked in.) */
static bool has_gl_ext(const char* name) {
    const size_t nlen = strlen(name);
    if ((gl_core_profile || (GLVersion.major >= 3)) && glGetStringi != NULL) {
        GLint n = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n; i++) {
            const char* e = (const char*)glGetStringi(GL_EXTENSIONS, i);
            if (e && strcmp(e, name) == 0) {
                return true;
            }
        }
        return false;
    }
    const char* exts = (const char*)glGetString(GL_EXTENSIONS);
    while (exts && *exts) {
        const char* sp = strchr(exts, ' ');
        const size_t l = sp ? (size_t)(sp - exts) : strlen(exts);
        if (l == nlen && strncmp(exts, name, nlen) == 0) {
            return true;
        }
        exts += l;
        while (*exts == ' ') {
            exts++;
        }
    }
    return false;
}

/* Debug aid (--debug-gl or env GE_GLERR): drain glGetError and log the first few. */
static void gfx_opengl_drain_errors(const char* where) {
    if (!gl_debug_errors) {
        return;
    }
    for (int i = 0; i < 64; i++) {
        const GLenum e = glGetError();
        if (e == GL_NO_ERROR) {
            break;
        }
        if (gl_error_total++ < 50) {
            sysLogPrintf(LOG_WARNING, "GL: error 0x%04x at %s (frame %u)", (unsigned)e, where, frame_count);
        }
    }
}

/* Render size: low-resolution off-screen target + scale-up (see gfx_opengl_set_render_size below). */
struct GlOffscreen {
    bool active;            /* the scene is being drawn into fbo this frame */
    bool failed;            /* creation failed once: stay native */
    bool filter_nearest;
    GLuint fbo, tex, depth, prog, vbo, vao;
    GLint u_tex;
    uint32_t w, h;          /* render target size */
    uint32_t sw, sh;        /* screen size */
    bool fill;
    GLenum depth_fmt;
};
static GlOffscreen gl_off;
/* GL name of the framebuffer the renderer calls "the screen" (fb 0). */
static inline GLuint gl_screen_fbo(void) {
    return gl_off.active ? gl_off.fbo : 0;
}

static struct GfxClipParameters gfx_opengl_get_clip_parameters(void) {
    return { false, framebuffers[current_framebuffer].invert_y };
}

static void gfx_opengl_vertex_array_set_attribs(struct ShaderProgram* prg) {
    size_t num_floats = prg->num_floats;
    size_t pos = 0;

    for (int i = 0; i < prg->num_attribs; i++) {
        if (prg->attrib_locations[i] >= 0) {
            glEnableVertexAttribArray(prg->attrib_locations[i]);
            glVertexAttribPointer(prg->attrib_locations[i], prg->attrib_sizes[i], GL_FLOAT, GL_FALSE,
                                num_floats * sizeof(float), (void*)(pos * sizeof(float)));
        }
        pos += prg->attrib_sizes[i];
    }
}

/* Legacy shaders have no textureSize(): push the bound textures' sizes. The
 * program must be current. Texture ids are recycled by the texture cache, so
 * the map entry is rewritten on every upload. */
static void gfx_opengl_push_tex_sizes(struct ShaderProgram* prg) {
    for (int i = 0; i < 2; i++) {
        if (prg->tex_size_locations[i] >= 0) {
            auto it = gl_tex_sizes.find(gl_bound_tex[i]);
            if (it != gl_tex_sizes.end()) {
                glUniform2f(prg->tex_size_locations[i], it->second.w, it->second.h);
            } else {
                glUniform2f(prg->tex_size_locations[i], 1.0f, 1.0f);
            }
        }
    }
}

static void gfx_opengl_set_uniforms(struct ShaderProgram* prg) {
    if (prg->frame_count_location >= 0) {
        if (gl_legacy) {
            /* no int uniform feeding sin(); wrapped so fp16 fragment math keeps some precision */
            glUniform1f(prg->frame_count_location, (float)(frame_count & 1023));
        } else {
            glUniform1i(prg->frame_count_location, frame_count);
        }
    }
    if (gl_legacy) {
        gfx_opengl_push_tex_sizes(prg);
    }
    if (prg->noise_scale_location >= 0) {
        glUniform1f(prg->noise_scale_location, current_noise_scale);
    }
    if (prg->three_point_filter_locations[0] >= 0) {
        glUniform1i(prg->three_point_filter_locations[0], current_textures_linear_filter[0]);
    }
    if (prg->three_point_filter_locations[1] >= 0) {
        glUniform1i(prg->three_point_filter_locations[1], current_textures_linear_filter[1]);
    }
}

static void gfx_opengl_unload_shader(struct ShaderProgram* old_prg) {
    if (old_prg != NULL) {
        for (int i = 0; i < old_prg->num_attribs; i++) {
            if (old_prg->attrib_locations[i] >= 0) {
                glDisableVertexAttribArray(old_prg->attrib_locations[i]);
            }
        }
    }
}

static void gfx_opengl_load_shader(struct ShaderProgram* new_prg) {
    // if (!new_prg) return;
    glUseProgram(new_prg->opengl_program_id);
    gl_current_prg = new_prg;
    gfx_opengl_vertex_array_set_attribs(new_prg);
    gfx_opengl_set_uniforms(new_prg);
}

/* Generated-shader buffers. All appends are bounds-checked against g_shader_cap
 * (set before each shader is built); overflow is fatal once generation is done. */
#define VS_BUF_SIZE 8192
#define FS_BUF_SIZE 32768
static size_t g_shader_cap = 0;
static bool g_shader_overflow = false;

static void append_str(char* buf, size_t* len, const char* str) {
    const size_t n = strlen(str);
    if (*len + n + 1 > g_shader_cap) {
        g_shader_overflow = true;
        return;
    }
    memcpy(buf + *len, str, n);
    *len += n;
}

static void append_line(char* buf, size_t* len, const char* str) {
    const size_t n = strlen(str);
    if (*len + n + 2 > g_shader_cap) {
        g_shader_overflow = true;
        return;
    }
    memcpy(buf + *len, str, n);
    *len += n;
    buf[(*len)++] = '\n';
}

static void append_fmt(char* buf, size_t* len, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (*len + 1 >= g_shader_cap) {
        g_shader_overflow = true;
    } else {
        const int n = vsnprintf(buf + *len, g_shader_cap - *len, fmt, ap);
        if (n < 0 || (size_t)n >= g_shader_cap - *len) {
            g_shader_overflow = true;
        } else {
            *len += (size_t)n;
        }
    }
    va_end(ap);
}

#define RAND_NOISE "((random(vec3(floor(gl_FragCoord.xy * noise_scale), float(frame_count))) + 1.0) / 2.0)"

static const char* shader_item_to_str(uint32_t item, bool with_alpha, bool only_alpha, bool inputs_have_alpha,
                                      bool hint_single_element) {
    if (!only_alpha) {
        switch (item) {
            case SHADER_0:
                return with_alpha ? "vec4(0.0, 0.0, 0.0, 0.0)" : "vec3(0.0, 0.0, 0.0)";
            case SHADER_1:
                return with_alpha ? "vec4(1.0, 1.0, 1.0, 1.0)" : "vec3(1.0, 1.0, 1.0)";
            case SHADER_INPUT_1:
                return with_alpha || !inputs_have_alpha ? "vInput1" : "vInput1.rgb";
            case SHADER_INPUT_2:
                return with_alpha || !inputs_have_alpha ? "vInput2" : "vInput2.rgb";
            case SHADER_INPUT_3:
                return with_alpha || !inputs_have_alpha ? "vInput3" : "vInput3.rgb";
            case SHADER_INPUT_4:
                return with_alpha || !inputs_have_alpha ? "vInput4" : "vInput4.rgb";
            case SHADER_TEXEL0:
                return with_alpha ? "texVal0" : "texVal0.rgb";
            case SHADER_TEXEL0A:
                return hint_single_element ? "texVal0.a"
                                           : (with_alpha ? "vec4(texVal0.a, texVal0.a, texVal0.a, texVal0.a)"
                                                         : "vec3(texVal0.a, texVal0.a, texVal0.a)");
            case SHADER_TEXEL1A:
                return hint_single_element ? "texVal1.a"
                                           : (with_alpha ? "vec4(texVal1.a, texVal1.a, texVal1.a, texVal1.a)"
                                                         : "vec3(texVal1.a, texVal1.a, texVal1.a)");
            case SHADER_TEXEL1:
                return with_alpha ? "texVal1" : "texVal1.rgb";
            case SHADER_COMBINED:
                return with_alpha ? "texel" : "texel.rgb";
            case SHADER_NOISE:
                return with_alpha ? "vec4(" RAND_NOISE ", " RAND_NOISE ", " RAND_NOISE ", " RAND_NOISE ")"
                                  : "vec3(" RAND_NOISE ", " RAND_NOISE ", " RAND_NOISE ")";
        }
    } else {
        switch (item) {
            case SHADER_0:
                return "0.0";
            case SHADER_1:
                return "1.0";
            case SHADER_INPUT_1:
                return "vInput1.a";
            case SHADER_INPUT_2:
                return "vInput2.a";
            case SHADER_INPUT_3:
                return "vInput3.a";
            case SHADER_INPUT_4:
                return "vInput4.a";
            case SHADER_TEXEL0:
                return "texVal0.a";
            case SHADER_TEXEL0A:
                return "texVal0.a";
            case SHADER_TEXEL1A:
                return "texVal1.a";
            case SHADER_TEXEL1:
                return "texVal1.a";
            case SHADER_COMBINED:
                return "texel.a";
            case SHADER_NOISE:
                return RAND_NOISE;
        }
    }
    return "";
}

#undef RAND_NOISE

static void append_formula(char* buf, size_t* len, uint8_t c[2][4], bool do_single, bool do_multiply, bool do_mix,
                           bool with_alpha, bool only_alpha, bool opt_alpha) {
    if (do_single) {
        append_str(buf, len, shader_item_to_str(c[only_alpha][3], with_alpha, only_alpha, opt_alpha, false));
    } else if (do_multiply) {
        append_str(buf, len, shader_item_to_str(c[only_alpha][0], with_alpha, only_alpha, opt_alpha, false));
        append_str(buf, len, " * ");
        append_str(buf, len, shader_item_to_str(c[only_alpha][2], with_alpha, only_alpha, opt_alpha, true));
    } else if (do_mix) {
        append_str(buf, len, "mix(");
        append_str(buf, len, shader_item_to_str(c[only_alpha][1], with_alpha, only_alpha, opt_alpha, false));
        append_str(buf, len, ", ");
        append_str(buf, len, shader_item_to_str(c[only_alpha][0], with_alpha, only_alpha, opt_alpha, false));
        append_str(buf, len, ", ");
        append_str(buf, len, shader_item_to_str(c[only_alpha][2], with_alpha, only_alpha, opt_alpha, true));
        append_str(buf, len, ")");
    } else {
        append_str(buf, len, "(");
        append_str(buf, len, shader_item_to_str(c[only_alpha][0], with_alpha, only_alpha, opt_alpha, false));
        append_str(buf, len, " - ");
        append_str(buf, len, shader_item_to_str(c[only_alpha][1], with_alpha, only_alpha, opt_alpha, false));
        append_str(buf, len, ") * ");
        append_str(buf, len, shader_item_to_str(c[only_alpha][2], with_alpha, only_alpha, opt_alpha, true));
        append_str(buf, len, " + ");
        append_str(buf, len, shader_item_to_str(c[only_alpha][3], with_alpha, only_alpha, opt_alpha, false));
    }
}

/* Count the attribute slots / varying vectors a generated shader source declares,
 * the way GLSL ES 1.00 appendix A counts them: every attribute takes one slot
 * whatever its size; varyings are packed into vec4 rows (vec4 = 1 row, vec3 =
 * 3 columns, vec2 = 2, float = 1; first fit, largest first). Works on the source
 * text so it is independent of how the generator built it. */
static void gfx_opengl_count_interface(const char* src, bool is_vs, int* attribs, int* varyings) {
    int counts[5] = { 0 }; /* number of varyings of 1..4 components */
    int attr = 0;
    const char* p = src;
    while (*p) {
        const char* eol = strchr(p, '\n');
        const size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[160];
        snprintf(line, sizeof(line), "%.*s", (int)(len < sizeof(line) - 1 ? len : sizeof(line) - 1), p);
        char q[32] = "", t[32] = "";
        if (sscanf(line, "%31s %31s", q, t) == 2) {
            const bool is_in = !strcmp(q, "attribute") || (is_vs && !strcmp(q, "INPUT")) || (is_vs && !strcmp(q, "in"));
            const bool is_out = !strcmp(q, "varying") || !strcmp(q, "INPUT") || !strcmp(q, "OUTPUT") ||
                                !strcmp(q, "in") || !strcmp(q, "out");
            int comps = !strcmp(t, "float") ? 1 : !strcmp(t, "vec2") ? 2 : !strcmp(t, "vec3") ? 3 : !strcmp(t, "vec4") ? 4 : 0;
            if (comps) {
                if (is_vs) {
                    if (is_in && strcmp(q, "OUTPUT") && strcmp(q, "varying") && strcmp(q, "out")) {
                        attr++;
                    } else if (is_out && (!strcmp(q, "OUTPUT") || !strcmp(q, "varying") || !strcmp(q, "out"))) {
                        counts[comps]++;
                    }
                } else if (is_out && (!strcmp(q, "INPUT") || !strcmp(q, "varying") || !strcmp(q, "in"))) {
                    counts[comps]++;
                }
            }
        }
        p += len + (eol ? 1 : 0);
    }
    int rows[64] = { 0 }; /* components used per row */
    int nrows = counts[4];
    for (int i = 0; i < counts[4]; i++) rows[i] = 4;
    for (int c = 3; c >= 1; c--) {
        for (int n = 0; n < counts[c]; n++) {
            int r = -1;
            for (int i = 0; i < nrows; i++) {
                if (rows[i] + c <= 4) { r = i; break; }
            }
            if (r < 0 && nrows < 64) r = nrows++;
            if (r >= 0) rows[r] += c;
        }
    }
    if (attribs) *attribs = attr;
    if (varyings) *varyings = nrows;
}

static struct ShaderProgram* gfx_opengl_create_and_load_new_shader(uint64_t shader_id0, uint32_t shader_id1) {
    struct CCFeatures cc_features = { 0 };
    gfx_cc_get_features(shader_id0, shader_id1, &cc_features);

    char vs_buf[VS_BUF_SIZE];
    char fs_buf[FS_BUF_SIZE];
    size_t vs_len = 0;
    size_t fs_len = 0;
    size_t num_floats = 4;

    /* Per-vertex float stream layout (must match gfx_pc.cpp's vbo writer): the
     * position vec4, then `items` in order. On legacy GL the stream after the
     * position is re-declared as packed vec4 attributes/varyings (aP0.., vP0..)
     * so that no shader exceeds vc4's 8 attributes / 8 varying vectors; the
     * original names are #defined (fragment shader) to swizzles of those. */
    struct StreamItem {
        char name[24];
        int size;
    };
    StreamItem items[24];
    int num_items = 0;
    auto add_item = [&](int size, const char* fmt, auto idx) {
        snprintf(items[num_items].name, sizeof(items[num_items].name), fmt, idx);
        items[num_items].size = size;
        num_items++;
    };
    {
        for (int i = 0; i < 2; i++) {
            if (cc_features.used_textures[i]) {
                add_item(2, "vTexCoord%d", i);
                for (int j = 0; j < 2; j++) {
                    if (cc_features.clamp[i][j]) {
                        add_item(1, j == 0 ? "vTexClampS%d" : "vTexClampT%d", i);
                    }
                }
            }
        }
        if (cc_features.opt_fog) {
            add_item(4, "vFog%s", "");
        }
        if (cc_features.opt_grayscale) {
            add_item(4, "vGrayscaleColor%s", "");
        }
        for (int i = 0; i < cc_features.num_inputs && num_items < 24; i++) {
            add_item(cc_features.opt_alpha ? 4 : 3, "vInput%d", i + 1);
        }
    }
    int rest_floats = 0;
    for (int i = 0; i < num_items; i++) {
        rest_floats += items[i].size;
    }
    const int num_chunks = (rest_floats + 3) / 4;

    g_shader_cap = VS_BUF_SIZE;
    g_shader_overflow = false;

    // Vertex shader

    append_fmt(vs_buf, &vs_len, "#version %s\n", gl_glsl_version_str);

    if (gl_es) {
        /* highp: the sky's clip-space w reaches ~2e5, past fp16 mediump's 65504. */
        append_line(vs_buf, &vs_len, "precision highp float;");
    }

    if (gl_glsl_version >= 130) {
        append_line(vs_buf, &vs_len, "#define INPUT in");
        append_line(vs_buf, &vs_len, "#define OUTPUT out");
    } else {
        append_line(vs_buf, &vs_len, "#define INPUT attribute");
        append_line(vs_buf, &vs_len, "#define OUTPUT varying");
    }

    append_line(vs_buf, &vs_len, "INPUT vec4 aVtxPos;");

    if (gl_legacy) {
        for (int k = 0; k < num_chunks; k++) {
            append_fmt(vs_buf, &vs_len, "INPUT vec4 aP%d;\n", k);
            append_fmt(vs_buf, &vs_len, "OUTPUT vec4 vP%d;\n", k);
        }
        num_floats += rest_floats;
    }

    for (int i = 0; i < 2 && !gl_legacy; i++) {
        if (cc_features.used_textures[i]) {
            append_fmt(vs_buf, &vs_len, "INPUT vec2 aTexCoord%d;\n", i);
            append_fmt(vs_buf, &vs_len, "OUTPUT vec2 vTexCoord%d;\n", i);
            num_floats += 2;
            for (int j = 0; j < 2; j++) {
                if (cc_features.clamp[i][j]) {
                    append_fmt(vs_buf, &vs_len, "INPUT float aTexClamp%s%d;\n", j == 0 ? "S" : "T", i);
                    append_fmt(vs_buf, &vs_len, "OUTPUT float vTexClamp%s%d;\n", j == 0 ? "S" : "T", i);
                    num_floats += 1;
                }
            }
        }
    }
    if (cc_features.opt_fog && !gl_legacy) {
        append_line(vs_buf, &vs_len, "INPUT vec4 aFog;");
        append_line(vs_buf, &vs_len, "OUTPUT vec4 vFog;");
        num_floats += 4;
    }

    if (cc_features.opt_grayscale && !gl_legacy) {
        append_line(vs_buf, &vs_len, "INPUT vec4 aGrayscaleColor;");
        append_line(vs_buf, &vs_len, "OUTPUT vec4 vGrayscaleColor;");
        num_floats += 4;
    }

    for (int i = 0; i < cc_features.num_inputs && !gl_legacy; i++) {
        append_fmt(vs_buf, &vs_len, "INPUT vec%d aInput%d;\n", cc_features.opt_alpha ? 4 : 3, i + 1);
        append_fmt(vs_buf, &vs_len, "OUTPUT vec%d vInput%d;\n", cc_features.opt_alpha ? 4 : 3, i + 1);
        num_floats += cc_features.opt_alpha ? 4 : 3;
    }

    append_line(vs_buf, &vs_len, "void main() {");
    for (int k = 0; gl_legacy && k < num_chunks; k++) {
        append_fmt(vs_buf, &vs_len, "    vP%d = aP%d;\n", k, k);
    }
    for (int i = 0; i < 2 && !gl_legacy; i++) {
        if (cc_features.used_textures[i]) {
            append_fmt(vs_buf, &vs_len, "    vTexCoord%d = aTexCoord%d;\n", i, i);
            for (int j = 0; j < 2; j++) {
                if (cc_features.clamp[i][j]) {
                    append_fmt(vs_buf, &vs_len, "    vTexClamp%s%d = aTexClamp%s%d;\n", j == 0 ? "S" : "T", i,
                                      j == 0 ? "S" : "T", i);
                }
            }
        }
    }
    if (cc_features.opt_fog && !gl_legacy) {
        append_line(vs_buf, &vs_len, "    vFog = aFog;");
    }
    if (cc_features.opt_grayscale && !gl_legacy) {
        append_line(vs_buf, &vs_len, "    vGrayscaleColor = aGrayscaleColor;");
    }
    for (int i = 0; i < cc_features.num_inputs && !gl_legacy; i++) {
        append_fmt(vs_buf, &vs_len, "    vInput%d = aInput%d;\n", i + 1, i + 1);
    }

    append_line(vs_buf, &vs_len, "    gl_Position = aVtxPos;");
    if (!GLAD_GL_ARB_depth_clamp) {
        // HACK: workaround for no GL_DEPTH_CLAMP
        append_line(vs_buf, &vs_len, "    gl_Position.z *= 0.3;");
    }
    append_line(vs_buf, &vs_len, "}");

    if (g_shader_overflow || vs_len >= VS_BUF_SIZE) {
        sysFatalError("Vertex shader source buffer overflow (ID %llx, %x)", (unsigned long long)shader_id0, shader_id1);
    }

    // Fragment shader

    g_shader_cap = FS_BUF_SIZE;
    g_shader_overflow = false;

    append_fmt(fs_buf, &fs_len, "#version %s\n", gl_glsl_version_str);

    if (gl_es2) {
        /* GL_FRAGMENT_PRECISION_HIGH is optional in ES 2.0 (absent on vc4). */
        append_line(fs_buf, &fs_len, "#ifdef GL_FRAGMENT_PRECISION_HIGH");
        append_line(fs_buf, &fs_len, "precision highp float;");
        append_line(fs_buf, &fs_len, "#else");
        append_line(fs_buf, &fs_len, "precision mediump float;");
        append_line(fs_buf, &fs_len, "#endif");
    } else if (gl_es) {
        append_line(fs_buf, &fs_len, "precision mediump float;");
    }

    /* precision qualifiers do not exist before GLSL 1.30 on desktop */
    if (gl_es || gl_glsl_version >= 130) {
        append_line(fs_buf, &fs_len, "#define LOWP lowp");
    } else {
        append_line(fs_buf, &fs_len, "#define LOWP");
    }

    if (gl_glsl_version >= 130) {
        append_line(fs_buf, &fs_len, "#define INPUT in");
        append_line(fs_buf, &fs_len, "#define OUTPUT_COLOR outColor");
        append_line(fs_buf, &fs_len, "#define SAMPLE_TEX(tex, uv) texture(tex, uv)");
    } else {
        append_line(fs_buf, &fs_len, "#define INPUT varying");
        append_line(fs_buf, &fs_len, "#define OUTPUT_COLOR gl_FragColor");
        append_line(fs_buf, &fs_len, "#define SAMPLE_TEX(tex, uv) texture2D(tex, uv)");
    }

    // Reference approach to color wrapping as per GLideN64
    // Return wrapped value of x in interval [low, high)
    append_line(fs_buf, &fs_len, "#define WRAP(x, low, high) mod((x)-(low), (high)-(low)) + (low)");

    append_line(fs_buf, &fs_len, "#define TEX_OFFSET(tex, uv, texSize, off) SAMPLE_TEX(tex, uv - (off)/texSize)");

    if (gl_legacy) {
        for (int k = 0; k < num_chunks; k++) {
            append_fmt(fs_buf, &fs_len, "INPUT vec4 vP%d;\n", k);
        }
        /* Map the logical names onto swizzles of the packed varyings (read only). */
        int off = 0;
        for (int n = 0; n < num_items; n++) {
            static const char comp[] = "xyzw";
            append_fmt(fs_buf, &fs_len, "#define %s (", items[n].name);
            if (items[n].size == 1) {
                append_fmt(fs_buf, &fs_len, "vP%d.%c", off / 4, comp[off % 4]);
            } else if ((off % 4) + items[n].size <= 4) {
                append_fmt(fs_buf, &fs_len, "vP%d.", off / 4);
                for (int c = 0; c < items[n].size; c++) {
                    append_fmt(fs_buf, &fs_len, "%c", comp[(off + c) % 4]);
                }
            } else {
                append_fmt(fs_buf, &fs_len, "vec%d(", items[n].size);
                for (int c = 0; c < items[n].size; c++) {
                    append_fmt(fs_buf, &fs_len, "%svP%d.%c", c ? ", " : "", (off + c) / 4, comp[(off + c) % 4]);
                }
                append_str(fs_buf, &fs_len, ")");
            }
            append_line(fs_buf, &fs_len, ")");
            off += items[n].size;
        }
    }
    for (int i = 0; i < 2 && !gl_legacy; i++) {
        if (cc_features.used_textures[i]) {
            append_fmt(fs_buf, &fs_len, "INPUT vec2 vTexCoord%d;\n", i);
            for (int j = 0; j < 2; j++) {
                if (cc_features.clamp[i][j]) {
                    append_fmt(fs_buf, &fs_len, "INPUT float vTexClamp%s%d;\n", j == 0 ? "S" : "T", i);
                }
            }
        }
    }
    if (cc_features.opt_fog && !gl_legacy) {
        append_line(fs_buf, &fs_len, "INPUT vec4 vFog;");
    }
    if (cc_features.opt_grayscale && !gl_legacy) {
        append_line(fs_buf, &fs_len, "INPUT vec4 vGrayscaleColor;");
    }
    for (int i = 0; i < cc_features.num_inputs && !gl_legacy; i++) {
        append_fmt(fs_buf, &fs_len, "INPUT vec%d vInput%d;\n", cc_features.opt_alpha ? 4 : 3, i + 1);
    }

    if (cc_features.used_textures[0]) {
        append_line(fs_buf, &fs_len, "uniform sampler2D uTex0;");
        if (current_filter_mode == FILTER_THREE_POINT)
            append_line(fs_buf, &fs_len, "uniform int three_point_filter0;");
    }
    if (cc_features.used_textures[1]) {
        append_line(fs_buf, &fs_len, "uniform sampler2D uTex1;");
        if (current_filter_mode == FILTER_THREE_POINT)
            append_line(fs_buf, &fs_len, "uniform int three_point_filter1;");
    }

    for (int i = 0; i < 2 && gl_legacy; i++) {
        if (cc_features.used_textures[i]) {
            append_fmt(fs_buf, &fs_len, "uniform vec2 uTexSize%d;\n", i);
        }
    }
    /* legacy: frame_count is a float (wrapped on the CPU); float(frame_count) still works */
    append_line(fs_buf, &fs_len, gl_legacy ? "uniform float frame_count;" : "uniform int frame_count;");
    append_line(fs_buf, &fs_len, "uniform float noise_scale;");

    append_line(fs_buf, &fs_len, "float random(in vec3 value) {");
    append_line(fs_buf, &fs_len, "    float rnd = dot(sin(value), vec3(12.9898, 78.233, 37.719));");
    append_line(fs_buf, &fs_len, "    return fract(sin(rnd) * 143758.5453);");
    append_line(fs_buf, &fs_len, "}");

    if (current_filter_mode == FILTER_THREE_POINT) {
        append_line(fs_buf, &fs_len, "vec4 filter3point(in sampler2D tex, in vec2 texCoord, in vec2 texSize) {");
        append_line(fs_buf, &fs_len, "    vec2 offset = fract(texCoord*texSize - vec2(0.5));");
        append_line(fs_buf, &fs_len, "    offset -= step(1.0, offset.x + offset.y);");
        append_line(fs_buf, &fs_len, "    vec4 c0 = TEX_OFFSET(tex, texCoord, texSize, offset);");
        append_line(fs_buf, &fs_len, "    vec4 c1 = TEX_OFFSET(tex, texCoord, texSize, vec2(offset.x - sign(offset.x), offset.y));");
        append_line(fs_buf, &fs_len, "    vec4 c2 = TEX_OFFSET(tex, texCoord, texSize, vec2(offset.x, offset.y - sign(offset.y)));");
        append_line(fs_buf, &fs_len, "    return c0 + abs(offset.x)*(c1-c0) + abs(offset.y)*(c2-c0);");
        append_line(fs_buf, &fs_len, "}");
    }

    if (cc_features.opt_blur) {
        // blur filter, used for menu backgrounds
        // used to be two for loops from 0 to 4, but apparently intel drivers crashed trying to unroll it
        // used to have a const weight array, but apparently drivers for the GT620 don't like const array initializers

        if (current_filter_mode == FILTER_THREE_POINT)
            append_line(fs_buf, &fs_len, "LOWP vec4 hookTexture2D(in sampler2D t, in vec2 uv, in vec2 texSize, in int three_point_filter) {");
        else
            append_line(fs_buf, &fs_len, "LOWP vec4 hookTexture2D(in sampler2D t, in vec2 uv, in vec2 texSize) {");

        append_line(fs_buf, &fs_len, "    LOWP vec4 cw = vec4(0.0);");
        append_line(fs_buf, &fs_len, "    for (int i = 0; i < 16; ++i) {");
        if (gl_legacy) {
            /* no integer bit ops in GLSL ES 1.00 / 1.20 */
            append_line(fs_buf, &fs_len, "        vec2 xy = vec2(mod(float(i), 4.0), floor(float(i) / 4.0));");
        } else {
            append_line(fs_buf, &fs_len, "        vec2 xy = vec2(float(i & 3), float(i >> 2));");
        }
        append_line(fs_buf, &fs_len, "        LOWP float w = 0.009947 - length(xy) * 0.001;");
        append_line(fs_buf, &fs_len, "        vec2 scaled_uv = uv + (vec2(-1.5) + xy) / texSize;");

        if (current_filter_mode == FILTER_THREE_POINT)
            append_line(fs_buf, &fs_len, "        LOWP vec4 tex = mix(SAMPLE_TEX(t, scaled_uv), filter3point(t, scaled_uv, texSize), float(three_point_filter));");
        else
            append_line(fs_buf, &fs_len, "        LOWP vec4 tex = SAMPLE_TEX(t, scaled_uv);");

        append_line(fs_buf, &fs_len, "        cw += vec4(tex.rgb * w, w);");
        append_line(fs_buf, &fs_len, "    }");
        append_line(fs_buf, &fs_len, "    return vec4(cw.rgb / cw.a, 1.0);");
        append_line(fs_buf, &fs_len, "}");
    } else {
        if (current_filter_mode == FILTER_THREE_POINT) {
            append_line(fs_buf, &fs_len, "vec4 hookTexture2D(in sampler2D tex, in vec2 uv, in vec2 texSize, in int three_point_filter) {");
            append_line(fs_buf, &fs_len, "    return mix(SAMPLE_TEX(tex, uv), filter3point(tex, uv, texSize), float(three_point_filter));");
            append_line(fs_buf, &fs_len, "}");
        } else {
            append_line(fs_buf, &fs_len, "vec4 hookTexture2D(in sampler2D tex, in vec2 uv, in vec2 texSize) {");
            append_line(fs_buf, &fs_len, "    return SAMPLE_TEX(tex, uv);");
            append_line(fs_buf, &fs_len, "}");
        }
    }

    if (gl_glsl_version >= 130) {
        append_line(fs_buf, &fs_len, "out vec4 outColor;");
    }

    append_line(fs_buf, &fs_len, "void main() {");

    for (int i = 0; i < 2; i++) {
        if (cc_features.used_textures[i]) {
            bool s = cc_features.clamp[i][0], t = cc_features.clamp[i][1];

            if (gl_legacy) {
                append_fmt(fs_buf, &fs_len, "    vec2 texSize%d = uTexSize%d;\n", i, i);
            } else {
                append_fmt(fs_buf, &fs_len, "    vec2 texSize%d = vec2(textureSize(uTex%d, 0));\n", i, i);
            }

            if (!s && !t) {
                append_fmt(fs_buf, &fs_len, "    vec2 vTexCoordAdj%d = vTexCoord%d;\n", i, i);
            } else {
                if (s && t) {
                    append_fmt(fs_buf, &fs_len,
                                      "    vec2 vTexCoordAdj%d = clamp(vTexCoord%d, 0.5 / texSize%d, "
                                      "vec2(vTexClampS%d, vTexClampT%d));\n",
                                      i, i, i, i, i);
                } else if (s) {
                    append_fmt(fs_buf, &fs_len,
                                      "    vec2 vTexCoordAdj%d = vec2(clamp(vTexCoord%d.s, 0.5 / "
                                      "texSize%d.s, vTexClampS%d), vTexCoord%d.t);\n",
                                      i, i, i, i, i);
                } else {
                    append_fmt(fs_buf, &fs_len,
                                      "    vec2 vTexCoordAdj%d = vec2(vTexCoord%d.s, clamp(vTexCoord%d.t, "
                                      "0.5 / texSize%d.t, vTexClampT%d));\n",
                                      i, i, i, i, i);
                }
            }

            if (current_filter_mode == FILTER_THREE_POINT)
                append_fmt(fs_buf, &fs_len, "    vec4 texVal%d = hookTexture2D(uTex%d, vTexCoordAdj%d, texSize%d, three_point_filter%d);\n", i, i, i, i, i);
            else
                append_fmt(fs_buf, &fs_len, "    vec4 texVal%d = hookTexture2D(uTex%d, vTexCoordAdj%d, texSize%d);\n", i, i, i, i);
        }
    }

    append_line(fs_buf, &fs_len, cc_features.opt_alpha ? "    vec4 texel;" : "    vec3 texel;");
    for (int c = 0; c < (cc_features.opt_2cyc ? 2 : 1); c++) {
        append_str(fs_buf, &fs_len, "    texel = ");
        if (!cc_features.color_alpha_same[c] && cc_features.opt_alpha) {
            append_str(fs_buf, &fs_len, "vec4(");
            append_formula(fs_buf, &fs_len, cc_features.c[c], cc_features.do_single[c][0],
                           cc_features.do_multiply[c][0], cc_features.do_mix[c][0], false, false, true);
            append_str(fs_buf, &fs_len, ", ");
            append_formula(fs_buf, &fs_len, cc_features.c[c], cc_features.do_single[c][1],
                           cc_features.do_multiply[c][1], cc_features.do_mix[c][1], true, true, true);
            append_str(fs_buf, &fs_len, ")");
        } else {
            append_formula(fs_buf, &fs_len, cc_features.c[c], cc_features.do_single[c][0],
                           cc_features.do_multiply[c][0], cc_features.do_mix[c][0], cc_features.opt_alpha, false,
                           cc_features.opt_alpha);
        }
        append_line(fs_buf, &fs_len, ";");

        if (c == 0) {
            append_line(fs_buf, &fs_len, "    texel = WRAP(texel, -1.01, 1.01);");
        }
    }

    append_line(fs_buf, &fs_len, "    texel = WRAP(texel, -0.51, 1.51);");
    append_line(fs_buf, &fs_len, "    texel = clamp(texel, 0.0, 1.0);");
    // TODO discard if alpha is 0?
    if (cc_features.opt_fog) {
        if (cc_features.opt_alpha) {
            append_line(fs_buf, &fs_len, "    texel = vec4(mix(texel.rgb, vFog.rgb, vFog.a), texel.a);");
        } else {
            append_line(fs_buf, &fs_len, "    texel = mix(texel, vFog.rgb, vFog.a);");
        }
    }

    /* D266: CVG_X_ALPHA ("texedge") modelled on the RDP's actual semantics,
     * keyed on the alphacompare field. The inherited line quantized to
     * opaque/discard at a hardcoded 0.19: it kept texels the N64 discards and
     * forced survivors fully opaque, defeating the ALPHA_CVG_SEL blend.
     * GE's Surface 1 IA4 tree strip (D236/D265) rendered as a wall because of
     * it. Now: AC_DITHER -> dithered discard; AC_THRESHOLD -> discard only
     * fully-transparent; AC_NONE -> discard below 0x80 and let survivors keep
     * their alpha for blending. (AC_DECAL never sets SHADER_OPT_TEXTURE_EDGE,
     * see gfx_pc.cpp.) */
    if (cc_features.opt_texture_edge && cc_features.opt_alpha) {
        if (cc_features.opt_noise) {
            append_line(fs_buf, &fs_len,
                        "    if (texel.a < ((random(vec3(floor(gl_FragCoord.xy * noise_scale), float(frame_count))) + 1.0) / 2.0)) discard;");
        } else if (cc_features.opt_alpha_threshold) {
            append_line(fs_buf, &fs_len, "    if (texel.a < 1.0 / 256.0) discard;");
        } else {
            append_line(fs_buf, &fs_len, "    if (texel.a < 0.5) discard;");
        }
    }

    if (cc_features.opt_alpha && cc_features.opt_noise && !cc_features.opt_texture_edge) {
        append_line(fs_buf, &fs_len,
                    "    texel.a *= floor(clamp(random(vec3(floor(gl_FragCoord.xy * noise_scale), float(frame_count))) + "
                    "texel.a, 0.0, 1.0));");
    }

    if (cc_features.opt_grayscale) {
        append_line(fs_buf, &fs_len, "    float intensity = (texel.r + texel.g + texel.b) / 3.0;");
        append_line(fs_buf, &fs_len, "    vec3 new_texel = vGrayscaleColor.rgb * intensity;");
        append_line(fs_buf, &fs_len, "    texel.rgb = mix(texel.rgb, new_texel, vGrayscaleColor.a);");
    }

    if (cc_features.opt_alpha) {
        if (cc_features.opt_alpha_threshold) {
            append_line(fs_buf, &fs_len, "    if (texel.a < 8.0 / 256.0) discard;");
        }
        if (cc_features.opt_invisible) {
            append_line(fs_buf, &fs_len, "    texel.a = 0.0;");
        }

        append_line(fs_buf, &fs_len, "    OUTPUT_COLOR = texel;");
    } else {
        append_line(fs_buf, &fs_len, "    OUTPUT_COLOR = vec4(texel, 1.0);");
    }

    append_line(fs_buf, &fs_len, "}");

    if (g_shader_overflow || fs_len >= FS_BUF_SIZE) {
        sysFatalError("Fragment shader source buffer overflow (ID %llx, %x)", (unsigned long long)shader_id0, shader_id1);
    }

    vs_buf[vs_len] = '\0';
    fs_buf[fs_len] = '\0';

    /* Self-check against the ES 2.0 / vc4 limits (llvmpipe will not enforce them). */
    {
        int vs_attribs = 0, vs_varyings = 0, fs_varyings = 0;
        gfx_opengl_count_interface(vs_buf, true, &vs_attribs, &vs_varyings);
        gfx_opengl_count_interface(fs_buf, false, NULL, &fs_varyings);
        const int n_varyings = vs_varyings > fs_varyings ? vs_varyings : fs_varyings;
        const int max_attribs = gl_es2 ? std::min<int>(gl_max_vertex_attribs, GL_ES2_MAX_ATTRIBS) : gl_max_vertex_attribs;
        const int max_varyings = gl_es2 ? std::min<int>(gl_max_varying_vectors, GL_ES2_MAX_VARYINGS) : gl_max_varying_vectors;
        if ((uint32_t)vs_attribs > gl_stat_max_attribs || (uint32_t)n_varyings > gl_stat_max_varyings) {
            if ((uint32_t)vs_attribs > gl_stat_max_attribs) gl_stat_max_attribs = vs_attribs;
            if ((uint32_t)n_varyings > gl_stat_max_varyings) gl_stat_max_varyings = n_varyings;
            sysLogPrintf(LOG_NOTE, "GL: shader interface new max: %u attributes, %u varying vectors (limits %d/%d)",
                         gl_stat_max_attribs, gl_stat_max_varyings, max_attribs, max_varyings);
        }
        if (gl_debug_errors) {
            sysLogPrintf(LOG_NOTE, "GL: shader (ID %llx, %x): %d attributes, %d varying vectors", (unsigned long long)shader_id0,
                         shader_id1, vs_attribs, n_varyings);
        }
        if (vs_attribs > max_attribs || n_varyings > max_varyings) {
            sysLogPrintf(LOG_WARNING,
                         "GL: !!! LIMIT EXCEEDED: shader (ID %llx, %x) needs %d attributes / %d varying vectors, "
                         "limits are %d / %d !!!",
                         (unsigned long long)shader_id0, shader_id1, vs_attribs, n_varyings, max_attribs, max_varyings);
        }
    }

    const GLchar* sources[2] = { vs_buf, fs_buf };
    const GLint lengths[2] = { (GLint)vs_len, (GLint)fs_len };
    GLint success;

    GLuint vertex_shader = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vertex_shader, 1, &sources[0], &lengths[0]);
    glCompileShader(vertex_shader);
    glGetShaderiv(vertex_shader, GL_COMPILE_STATUS, &success);
    if (!success) {
        GLint max_length = 0;
        glGetShaderiv(vertex_shader, GL_INFO_LOG_LENGTH, &max_length);
        std::vector<char> error_log(max_length > 1 ? max_length : 1, 0);
        glGetShaderInfoLog(vertex_shader, error_log.size(), &max_length, error_log.data());
        sysLogPrintf(LOG_ERROR, "Failed to compile this vertex shader (ID %llx, %x):\n%s", (unsigned long long)shader_id0, shader_id1, vs_buf);
        sysFatalError("Vertex shader compilation failed:\n%s", error_log.data());
    }

    GLuint fragment_shader = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fragment_shader, 1, &sources[1], &lengths[1]);
    glCompileShader(fragment_shader);
    glGetShaderiv(fragment_shader, GL_COMPILE_STATUS, &success);
    if (!success) {
        GLint max_length = 0;
        glGetShaderiv(fragment_shader, GL_INFO_LOG_LENGTH, &max_length);
        std::vector<char> error_log(max_length > 1 ? max_length : 1, 0);
        glGetShaderInfoLog(fragment_shader, error_log.size(), &max_length, error_log.data());
        sysLogPrintf(LOG_ERROR, "Failed to compile this fragment shader (ID %llx, %x):\n%s", (unsigned long long)shader_id0, shader_id1, fs_buf);
        sysFatalError("Fragment shader compilation failed:\n%s", error_log.data());
    }

    GLuint shader_program = glCreateProgram();
    glAttachShader(shader_program, vertex_shader);
    glAttachShader(shader_program, fragment_shader);
    glLinkProgram(shader_program);

    glGetProgramiv(shader_program, GL_LINK_STATUS, &success);
    if (!success) {
        GLint max_length = 0;
        glGetProgramiv(shader_program, GL_INFO_LOG_LENGTH, &max_length);
        std::vector<char> error_log(max_length > 1 ? max_length : 1, 0);
        glGetProgramInfoLog(shader_program, error_log.size(), &max_length, error_log.data());
        sysLogPrintf(LOG_ERROR, "Failed to link shader program (ID %llx, %x).\nVertex shader:\n%s\nFragment shader:\n%s",
                     (unsigned long long)shader_id0, shader_id1, vs_buf, fs_buf);
        sysFatalError("Shader program link failed:\n%s", error_log.data());
    }

    glDetachShader(shader_program, vertex_shader);
    glDetachShader(shader_program, fragment_shader);
    glDeleteShader(vertex_shader);
    glDeleteShader(fragment_shader);

    size_t cnt = 0;

    struct ShaderProgram* prg = &shader_program_pool[make_pair(shader_id0, shader_id1)];
    prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, "aVtxPos");
    prg->attrib_sizes[cnt] = 4;
    ++cnt;

    if (gl_legacy) {
        for (int k = 0; k < num_chunks; k++) {
            char name[16];
            snprintf(name, sizeof(name), "aP%d", k);
            prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, name);
            prg->attrib_sizes[cnt] = (uint8_t)std::min(4, rest_floats - 4 * k);
            ++cnt;
        }
    }

    for (int i = 0; i < 2 && !gl_legacy; i++) {
        if (cc_features.used_textures[i]) {
            char name[32];
            sprintf(name, "aTexCoord%d", i);
            prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, name);
            prg->attrib_sizes[cnt] = 2;
            ++cnt;

            for (int j = 0; j < 2; j++) {
                if (cc_features.clamp[i][j]) {
                    sprintf(name, "aTexClamp%s%d", j == 0 ? "S" : "T", i);
                    prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, name);
                    prg->attrib_sizes[cnt] = 1;
                    ++cnt;
                }
            }
        }
    }

    if (cc_features.opt_fog && !gl_legacy) {
        prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, "aFog");
        prg->attrib_sizes[cnt] = 4;
        ++cnt;
    }

    if (cc_features.opt_grayscale && !gl_legacy) {
        prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, "aGrayscaleColor");
        prg->attrib_sizes[cnt] = 4;
        ++cnt;
    }

    for (int i = 0; i < cc_features.num_inputs && !gl_legacy; i++) {
        char name[16];
        sprintf(name, "aInput%d", i + 1);
        prg->attrib_locations[cnt] = glGetAttribLocation(shader_program, name);
        prg->attrib_sizes[cnt] = cc_features.opt_alpha ? 4 : 3;
        ++cnt;
    }
    prg->opengl_program_id = shader_program;
    prg->num_inputs = cc_features.num_inputs;
    prg->used_textures[0] = cc_features.used_textures[0];
    prg->used_textures[1] = cc_features.used_textures[1];
    prg->num_floats = num_floats;
    prg->num_attribs = cnt;

    glUseProgram(shader_program);

    if (cc_features.used_textures[0]) {
        GLint sampler_location = glGetUniformLocation(shader_program, "uTex0");
        glUniform1i(sampler_location, 0);
    }
    if (cc_features.used_textures[1]) {
        GLint sampler_location = glGetUniformLocation(shader_program, "uTex1");
        glUniform1i(sampler_location, 1);
    }

    prg->frame_count_location = glGetUniformLocation(shader_program, "frame_count");
    prg->noise_scale_location = glGetUniformLocation(shader_program, "noise_scale");
    prg->three_point_filter_locations[0] = glGetUniformLocation(shader_program, "three_point_filter0");
    prg->three_point_filter_locations[1] = glGetUniformLocation(shader_program, "three_point_filter1");
    prg->tex_size_locations[0] = gl_legacy ? glGetUniformLocation(shader_program, "uTexSize0") : -1;
    prg->tex_size_locations[1] = gl_legacy ? glGetUniformLocation(shader_program, "uTexSize1") : -1;

    gfx_opengl_load_shader(prg);
    gfx_opengl_drain_errors("shader creation");

    return prg;
}

static struct ShaderProgram* gfx_opengl_lookup_shader(uint64_t shader_id0, uint32_t shader_id1) {
    auto it = shader_program_pool.find(make_pair(shader_id0, shader_id1));
    return it == shader_program_pool.end() ? nullptr : &it->second;
}

static void gfx_opengl_shader_get_info(struct ShaderProgram* prg, uint8_t* num_inputs, bool used_textures[2]) {
    *num_inputs = prg->num_inputs;
    used_textures[0] = prg->used_textures[0];
    used_textures[1] = prg->used_textures[1];
}

static void gfx_opengl_clear_shaders(void) {
    glUseProgram(0);
    gl_current_prg = NULL;
    if (gl_legacy && !opengl_vao) {
        /* no VAO: attribute enables are global state; the old programs' arrays
         * would otherwise stay enabled with locations the next program may not use */
        for (GLint i = 0; i < gl_max_vertex_attribs; i++) {
            glDisableVertexAttribArray(i);
        }
    }
    for (auto& pair : shader_program_pool) {
        glDeleteProgram(pair.second.opengl_program_id);
    }
    shader_program_pool.clear();
}

static GLuint gfx_opengl_new_texture(void) {
    GLuint ret;
    glGenTextures(1, &ret);
    return ret;
}

static void gfx_opengl_delete_texture(uint32_t texID) {
    glDeleteTextures(1, &texID);
    gl_tex_sizes.erase(texID);
    for (int i = 0; i < 2; i++) {
        if (gl_bound_tex[i] == texID) {
            gl_bound_tex[i] = 0;
        }
    }
}

static bool gfx_opengl_tex_is_npot(GLuint id) {
    auto it = gl_tex_sizes.find(id);
    if (it == gl_tex_sizes.end()) {
        return false;
    }
    const uint32_t w = (uint32_t)it->second.w, h = (uint32_t)it->second.h;
    return (w & (w - 1)) || (h & (h - 1));
}

static void gfx_opengl_select_texture(int tile, GLuint texture_id, bool linear_filter) {
    glActiveTexture(GL_TEXTURE0 + tile);
    glBindTexture(GL_TEXTURE_2D, texture_id);

    current_textures_linear_filter[tile] = linear_filter;
    gl_bound_tex[tile] = texture_id;
    gl_active_tile = tile;
    if (gl_legacy && gl_current_prg) {
        gfx_opengl_push_tex_sizes(gl_current_prg);
    }
}

static void gfx_opengl_upload_texture(const uint8_t* rgba32_buf, uint32_t width, uint32_t height, bool gen_mipmaps) {
#ifdef PORT
    /* GE_TEXDUMP: PPM-dump every uploaded texture (first N) for B2/D161 triage.
     * D250: this runs on every texture upload -- cache the getenv() like the
     * gfx_pc.cpp import_texture() sites (uncached getenv() measured at ~50%
     * of the hot render thread's CPU time via a live profile). */
    static int ge_texdump_gl = -1;
    if (ge_texdump_gl < 0) ge_texdump_gl = getenv("GE_TEXDUMP") != NULL;
    if (ge_texdump_gl) {
        static int td = 0;
        static int td_fire = 0;
        /* D219: the 400-cap fills up during ordinary level load, long before
         * a player-triggered explosion. Never suppress the 16x14 RGBA fire
         * particle images (assets/oddtextures.c IMAGE_FIRE_N via
         * globalDL_0x078..0x9a8) -- that's the one shape we actually need. */
        const bool is_fire_shape = (width == 16 && height == 14);
        if ((is_fire_shape || td < 400) && width && height && width < 4096 && height < 4096) {
            char nm[128];
            if (is_fire_shape) {
                snprintf(nm, sizeof nm, "texdump/fire%03d_%ux%u_mip%d.ppm", td_fire++, width, height, (int)gen_mipmaps);
            } else {
                snprintf(nm, sizeof nm, "texdump/t%03d_%ux%u_mip%d.ppm", td++, width, height, (int)gen_mipmaps);
            }
            FILE* f = fopen(nm, "wb");
            if (f) {
                fprintf(f, "P6\n%u %u\n255\n", width, height);
                for (uint32_t p = 0; p < width * height; p++)
                    fwrite(rgba32_buf + 4 * p, 1, 3, f);
                fclose(f);
            }
        }
    }
#endif
    /* ES 2.0 requires the internal format to equal the format (unsized GL_RGBA). */
    glTexImage2D(GL_TEXTURE_2D, 0, gl_legacy ? GL_RGBA : GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba32_buf);
    if (gl_legacy) {
        /* the texture bound to the active tile has (possibly new) dimensions */
        gl_tex_sizes[gl_bound_tex[gl_active_tile]] = { (float)width, (float)height };
        if (gl_current_prg) {
            gfx_opengl_push_tex_sizes(gl_current_prg);
        }
    }
    const bool npot = (width & (width - 1)) || (height & (height - 1));
    if (npot && !gl_ext_npot) {
        /* The sampler state may have been set before this (re)upload, with a
         * stale size: make an NPOT texture complete without OES_texture_npot. */
        GLint minf = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minf);
        const bool lin = (minf == GL_LINEAR || minf == GL_LINEAR_MIPMAP_NEAREST || minf == GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, lin ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if ((gen_mipmaps || current_filter_mode == FILTER_THREE_POINT) && current_mipmap_filter_mode != MIPMAP_DISABLED &&
        glGenerateMipmap != NULL && (gl_ext_npot || !npot)) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }
}

static uint32_t gfx_cm_to_opengl(uint32_t val) {
    switch (val) {
        case G_TX_NOMIRROR | G_TX_CLAMP:
            return GL_CLAMP_TO_EDGE;
        case G_TX_MIRROR | G_TX_WRAP:
            return GL_MIRRORED_REPEAT;
        case G_TX_MIRROR | G_TX_CLAMP:
            return gl_mirror_clamp;
        case G_TX_NOMIRROR | G_TX_WRAP:
            return GL_REPEAT;
    }
    return 0;
}

static void gfx_opengl_set_sampler_parameters(int tile, bool linear_filter, uint32_t cms, uint32_t cmt, bool mipmaps) {
    const GLint min_filters[3][3] = {
        // MIPMAP_DISABLED   MIPMAP_NEAREST               MIPMAP_LINEAR
        {  GL_NEAREST,       GL_NEAREST_MIPMAP_NEAREST,   GL_NEAREST_MIPMAP_LINEAR  }, // FILTER_NONE
        {  GL_LINEAR,        GL_LINEAR_MIPMAP_NEAREST,    GL_LINEAR_MIPMAP_LINEAR   }, // FILTER_BILINEAR
        {  GL_NEAREST,       GL_LINEAR_MIPMAP_NEAREST,    GL_LINEAR_MIPMAP_LINEAR   }, // FILTER_THREE_POINT
    };

    // B1: the shader does 3-point on magnification; for minification let the
    // hardware do trilinear mips. THREE_POINT force-generates mips at upload
    // (see gfx_opengl_upload_texture) so it can always sample them here -- this
    // is what kills the grazing-angle shimmer (Depot roof, docs/BRIEF-B2).
    if (current_filter_mode == FILTER_THREE_POINT) {
        mipmaps = true;
    }
    mipmaps = mipmaps && (current_mipmap_filter_mode != MIPMAP_DISABLED);
    /* Without GL_OES_texture_npot an NPOT texture can neither be mipmapped nor
     * use a REPEAT wrap mode (it would be incomplete = black): no mips + clamp. */
    const bool npot_fallback = !gl_ext_npot && gfx_opengl_tex_is_npot(gl_bound_tex[tile]);
    if (npot_fallback) {
        mipmaps = false;
    }
    const int mip_idx = mipmaps ? current_mipmap_filter_mode : 0;
    const GLint min_filter = linear_filter ? min_filters[current_filter_mode][mip_idx] : GL_NEAREST;
    const GLint max_filter = linear_filter && (current_filter_mode == FILTER_LINEAR) ? GL_LINEAR : GL_NEAREST;

    glActiveTexture(GL_TEXTURE0 + tile);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, max_filter);

    if (mipmaps && gl_ext_aniso) {
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, current_anisotropy_level);
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, npot_fallback ? GL_CLAMP_TO_EDGE : gfx_cm_to_opengl(cms));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, npot_fallback ? GL_CLAMP_TO_EDGE : gfx_cm_to_opengl(cmt));
}

static void gfx_opengl_set_depth_mode(bool depth_test, bool depth_update, bool depth_compare, bool depth_source_prim, uint16_t zmode) {
    if (depth_test) {
        glEnable(GL_DEPTH_TEST);
        glDepthMask(depth_update ? GL_TRUE : GL_FALSE);
        current_depth_mask = depth_update;

        if (depth_compare) {
            switch (zmode) {
                case ZMODE_INTER:
                    glDepthFunc(GL_LEQUAL);
                    glDisable(GL_POLYGON_OFFSET_FILL);
                    glPolygonOffset(0, 0);
                    break;

                case ZMODE_OPA:
                case ZMODE_XLU:
                    if (depth_source_prim) {
                        glDepthFunc(GL_LEQUAL);
                    } else {
                        glDepthFunc(GL_LESS);
                    }
                    glDisable(GL_POLYGON_OFFSET_FILL);
                    glPolygonOffset(0, 0);
                    break;

                case ZMODE_DEC:
                    glDepthFunc(GL_LEQUAL);
                    glEnable(GL_POLYGON_OFFSET_FILL);
                    glPolygonOffset(-2, -2);
                    break;
            }
        } else {
            glDepthFunc(GL_ALWAYS);
            glDisable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(0, 0);
        }
    } else {
        glDisable(GL_DEPTH_TEST);
    }
}

static void gfx_opengl_set_depth_range(float znear, float zfar) {
    if (glDepthRangef) {
        glDepthRangef(znear, zfar);
    } else {
        glDepthRange(znear, zfar);
    }
}

static int gl_last_vp[4] = {-1, 0, 0, 0};   /* shadow of the renderer's viewport, restored after the scale-up pass */
static void gfx_opengl_set_viewport(int x, int y, int width, int height) {
    gl_last_vp[0] = x; gl_last_vp[1] = y; gl_last_vp[2] = width; gl_last_vp[3] = height;
    glViewport(x, y, width, height);
}

static void gfx_opengl_set_scissor(int x, int y, int width, int height) {
    glScissor(x, y, width, height);
}

static void gfx_opengl_set_use_alpha(bool use_alpha, bool modulate) {
    if (use_alpha) {
        glEnable(GL_BLEND);
    } else {
        glDisable(GL_BLEND);
    }
    if (modulate) {
        glBlendFunc(GL_DST_COLOR, GL_ZERO);
    } else {
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
}

static void gfx_opengl_draw_triangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris) {
    // printf("flushing %d tris\n", buf_vbo_num_tris);
    glBufferData(GL_ARRAY_BUFFER, sizeof(float) * buf_vbo_len, buf_vbo, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 3 * buf_vbo_num_tris);
}

typedef void (APIENTRY *DEBUGPROC)(GLenum source,
    GLenum type,
    GLuint id,
    GLenum severity,
    GLsizei length,
    const GLchar *message,
    const void *userParam);

static void APIENTRY gl_debug(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *msg, const void *p) {
    sysLogPrintf(LOG_WARNING, "GL: (%05x) %s", id, msg);
}

static void gfx_opengl_enable_debug(void) {
    if (GLAD_GL_KHR_debug) {
        glEnable(GL_DEBUG_OUTPUT);
    }
    if (glDebugMessageControl != NULL) {
        // enable everything except some specific spam messages
        const GLuint disable[] = {
            0x20061, /* "Framebuffer detailed info" */
            0x20071  /* "Buffer detailed info" */
        };
        glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
        glDebugMessageControl(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_OTHER, GL_DONT_CARE, 2, disable, GL_FALSE);
    }
    if (glDebugMessageCallback != NULL) {
        glDebugMessageCallback(gl_debug, NULL);
    }
}

static bool gfx_opengl_supports_framebuffers(void) {
    if (gl_es2) {
        /* ES 2.0 has no multisampled renderbuffers, glBlitFramebuffer, glReadBuffer or
         * packed depth-stencil: draw straight into the default framebuffer. */
        return false;
    }
    if (GLVersion.major > 2) {
        // GL3.0+ supports everything we need, but we'll still check it for sanity
        return (glad_glFramebufferRenderbuffer && glad_glBlitFramebuffer && glad_glRenderbufferStorageMultisample);
    }
    if (GLAD_GL_ARB_framebuffer_object) {
        // some implementations might be missing these
        return (glad_glBlitFramebuffer && glad_glRenderbufferStorageMultisample);
    }
    if (GLAD_GL_EXT_framebuffer_object && GLAD_GL_EXT_framebuffer_blit && GLAD_GL_EXT_framebuffer_multisample) {
        // sanity check
        return (glad_glFramebufferRenderbuffer && glad_glBlitFramebuffer && glad_glRenderbufferStorageMultisample);
    }
    // nothing
    return false;
}

static bool gfx_opengl_supports_shaders(void) {
    if (gl_es) {
        return true; /* ES 2.0 has GLSL ES 1.00, ES 3.x 3.00 es */
    }
    if (GLVersion.major > 2) {
        // should support GLSL130+
        return true;
    }

    // check supported GLSL version
    const char *ver = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
    if (ver) {
        int maj = 0, min = 0;
        sscanf(ver, "%d.%d", &maj, &min);
        if (maj > 1 || (maj == 1 && min > 20)) {
            // above 120, should be fine
            return true;
        }
    }

    // check for extension that adds textureSize
    return GLAD_GL_EXT_gpu_shader4;
}

static void gfx_opengl_log_info(void) {
    const char *version = (const char *)glGetString(GL_VERSION);
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *glsl_version = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
    sysLogPrintf(LOG_NOTE, "GL: version: %s", version ? version : "unknown");
    sysLogPrintf(LOG_NOTE, "GL: vendor: %s", vendor ? vendor : "unknown");
    sysLogPrintf(LOG_NOTE, "GL: renderer: %s", renderer ? renderer : "unknown");
    sysLogPrintf(LOG_NOTE, "GL: GLSL version: %s", glsl_version ? glsl_version : "unknown");
    sysLogPrintf(LOG_NOTE, "GL: ARB_framebuffer_object: %s", gfx_opengl_supports_framebuffers() ? "yes" : "no");
    sysLogPrintf(LOG_NOTE, "GL: ARB_depth_clamp: %s", GLAD_GL_ARB_depth_clamp ? "yes" : "no");
    sysLogPrintf(LOG_NOTE, "GL: ARB_texture_mirror_clamp_to_edge: %s", GLAD_GL_ARB_texture_mirror_clamp_to_edge ? "yes" : "no");
}

static void *gl_load_proc(const char *name) {
    void *ret = SDL_GL_GetProcAddress(name);
    if (ret) {
        return ret;
    }

    // try with postfixes
    static const char *post[] = { "ARB", "EXT" };
    char tmp[256] = { 0 };
    for (size_t i = 0; i < sizeof(post) / sizeof(*post); ++i) {
        snprintf(tmp, sizeof(tmp), "%s%s", name, post[i]);
        ret = SDL_GL_GetProcAddress(tmp);
        if (ret) {
            return ret;
        }
    }

    sysLogPrintf(LOG_ERROR, "GL: could not find function: %s", name);

    return NULL;
}

static void gfx_opengl_init_extensions(void) {
    // patch up some extension values and pointers
    if (!GLAD_GL_ARB_depth_clamp) {
        if (GLAD_GL_EXT_depth_clamp || GLAD_GL_NV_depth_clamp) {
            GLAD_GL_ARB_depth_clamp = 1;
        } else if (!gl_es && GLVersion.major >= 3) {
            // GL3.2+ should have depth_clamp as part of the spec, but some devices don't report it for some reason
            GLAD_GL_ARB_depth_clamp = (GLVersion.major > 3 || (GLVersion.major == 3 && GLVersion.minor >= 2));
        }
    }

    if (!GLAD_GL_ARB_texture_mirror_clamp_to_edge) {
        GLAD_GL_ARB_texture_mirror_clamp_to_edge = GLAD_GL_EXT_texture_mirror_clamp_to_edge;
    }

    if (GLVersion.major < 3 && !GLAD_GL_ARB_framebuffer_object) {
        if (GLAD_GL_EXT_framebuffer_object && GLAD_GL_EXT_framebuffer_blit && GLAD_GL_EXT_framebuffer_multisample) {
            // because of the way glad works we'll have to copy the pointers over
            glad_glGenFramebuffers = glad_glGenFramebuffersEXT;
            glad_glGenRenderbuffers = glad_glGenRenderbuffersEXT;
            glad_glDeleteFramebuffers = glad_glDeleteFramebuffersEXT;
            glad_glDeleteRenderbuffers = glad_glDeleteRenderbuffersEXT;
            glad_glBindFramebuffer = glad_glBindFramebufferEXT;
            glad_glBindRenderbuffer = glad_glBindRenderbufferEXT;
            glad_glFramebufferRenderbuffer = glad_glFramebufferRenderbufferEXT;
            glad_glFramebufferTexture2D = glad_glFramebufferTexture2DEXT;
            glad_glRenderbufferStorage = glad_glRenderbufferStorageEXT;
            glad_glRenderbufferStorageMultisample = glad_glRenderbufferStorageMultisampleEXT;
            glad_glBlitFramebuffer = glad_glBlitFramebufferEXT;
        }
    }
}

static void gfx_opengl_init(void) {
    // check if we're using ES or core, which have more limited feature sets
    // (needed before loading: ES contexts need glad's GLES loader, not the desktop one)
    int val = 0;
    SDL_GL_GetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, &val);
    gl_core_profile = (val == SDL_GL_CONTEXT_PROFILE_CORE);
    gl_es = (val == SDL_GL_CONTEXT_PROFILE_ES);

    if (!(gl_es ? gladLoadGLES2Loader(gl_load_proc) : gladLoadGLLoader(gl_load_proc)) || glGetString == NULL ||
        glEnable == NULL) {
        sysFatalError("Could not load OpenGL.\nReported SDL error: %s", SDL_GetError());
    }

    gl_es2 = gl_es && GLVersion.major == 2;
    gl_legacy = (gl_es && GLVersion.major == 2) || (!gl_es && GLVersion.major < 3);
    gl_debug_errors = sysArgCheck("--debug-gl") || getenv("GE_GLERR") != NULL;

    gfx_opengl_init_extensions();

    if (sysArgCheck("--debug-gl")) {
        gfx_opengl_enable_debug();
        // dump version info as early as possible
        gfx_opengl_log_info();
    }

    if (GLVersion.major < 2 || (!gl_es && GLVersion.major == 2 && GLVersion.minor < 1)) {
        const char *ver = (const char *)glGetString(GL_VERSION);
        sysFatalError("Could not load OpenGL 2.1 / ES 2.0.\nReported version: %d.%d (%s)",
            GLVersion.major, GLVersion.minor, ver ? ver : "unknown");
    }

    if (!gfx_opengl_supports_shaders()) {
        sysLogPrintf(LOG_WARNING, "GL: GLSL 1.30 may be unsupported");
        // maybe replace this with sysFatalError, though the GLSL compiler will cause that later anyway
    }

    if (!gfx_framebuffers_enabled) {
        sysLogPrintf(LOG_WARNING, "GL: framebuffer effects disabled by user");
    } else if (!gfx_opengl_supports_framebuffers()) {
        sysLogPrintf(LOG_WARNING, "GL: GL_ARB_framebuffer_object unsupported, framebuffer effects disabled");
        gfx_framebuffers_enabled = false;
    }

    if (gl_legacy) {
        glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &gl_max_vertex_attribs);
        glGetIntegerv(GL_MAX_VARYING_VECTORS, &gl_max_varying_vectors);
        if (glGetError() != GL_NO_ERROR || gl_max_varying_vectors <= 0) {
            /* desktop 2.1 has no VARYING_VECTORS: derive it from the float count */
            GLint f = 32;
            glGetIntegerv(GL_MAX_VARYING_FLOATS, &f);
            gl_max_varying_vectors = f / 4;
            glGetError();
        }
        sysLogPrintf(LOG_NOTE, "GL: legacy path: MAX_VERTEX_ATTRIBS=%d MAX_VARYING_VECTORS=%d (self-check limits for ES2: %d/%d)",
                     gl_max_vertex_attribs, gl_max_varying_vectors, GL_ES2_MAX_ATTRIBS, GL_ES2_MAX_VARYINGS);
        /* NPOT textures with REPEAT / mipmaps need GL_OES_texture_npot (core in desktop 2.0+) */
        gl_ext_npot = !gl_es || has_gl_ext("GL_OES_texture_npot") || has_gl_ext("GL_ARB_texture_non_power_of_two");
        if (getenv("GE_GL_NO_NPOT")) {
            gl_ext_npot = false; /* test hook: exercise the fallback path */
        }
        if (!gl_ext_npot) {
            sysLogPrintf(LOG_WARNING, "GL: GL_OES_texture_npot missing: NPOT textures use clamp and no mipmaps");
        }
    }
    gl_ext_aniso = has_gl_ext("GL_EXT_texture_filter_anisotropic") || has_gl_ext("GL_ARB_texture_filter_anisotropic") ||
                   (!gl_es && (GLVersion.major > 4 || (GLVersion.major == 4 && GLVersion.minor >= 6)));
    if (gl_ext_aniso) {
        GLfloat a = 1.0f;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &a);
        if (glGetError() == GL_NO_ERROR && a >= 1.0f) {
            gl_max_aniso_level = a;
        }
    }
    if (current_anisotropy_level > (int)gl_max_aniso_level) {
        current_anisotropy_level = (int)gl_max_aniso_level;
    }

    if ((GLVersion.major < 4 || GLVersion.minor < 4) && !GLAD_GL_ARB_texture_mirror_clamp_to_edge) {
        // GL_MIRROR_CLAMP_TO_EDGE unsupported
        gl_mirror_clamp = GL_MIRRORED_REPEAT;
    }

    // determine GLSL version
    if (gl_es2) {
        // GLSL ES 1.00 (ES 2.0, e.g. vc4); the generator picks attribute/varying/texture2D/gl_FragColor below 130
        gl_glsl_version = 100;
        snprintf(gl_glsl_version_str, sizeof(gl_glsl_version_str), "100");
    } else if (gl_es) {
        // ES has its own numbering scheme, but it should support 300 even on 3.1 and 3.2
        gl_glsl_version = 300;
        snprintf(gl_glsl_version_str, sizeof(gl_glsl_version_str), "%d es", gl_glsl_version);
    } else if (!gl_core_profile && gl_legacy) {
        // desktop GL 2.1: GLSL 1.20 (textureSize() is replaced by a uniform)
        gl_glsl_version = 120;
        snprintf(gl_glsl_version_str, sizeof(gl_glsl_version_str), "%d", gl_glsl_version);
    } else if (!gl_core_profile) {
        // in compat profile we can just request the lowest possible
        gl_glsl_version = 130;
        snprintf(gl_glsl_version_str, sizeof(gl_glsl_version_str), "%d", gl_glsl_version);
    } else {
        // otherwise we have to pick a specific version
        if (GLVersion.major == 3 && GLVersion.minor == 2) {
            // 3.2core is the earliest core version and it follows the old numbering scheme
            gl_glsl_version = 150;
        } else {
            // 3.3+ follow the new numbering scheme
            gl_glsl_version = GLVersion.major * 100 + GLVersion.minor * 10;
        }
        snprintf(gl_glsl_version_str, sizeof(gl_glsl_version_str), "%d core", gl_glsl_version);
    }
    sysLogPrintf(LOG_NOTE, "GL: using GLSL version %s", gl_glsl_version_str);

    glGenBuffers(1, &opengl_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, opengl_vbo);

    if (gl_core_profile || gl_es) {
        // warn user that funny things can happen
        sysLogPrintf(LOG_WARNING, "GL: using core profile or ES, watch out for errors");
    }
    if ((gl_core_profile || (gl_es && GLVersion.major >= 3)) && glGenVertexArrays != NULL) {
        // core/es3 will explode if we don't use a VAO for our VBO
        // (ES 2.0 and compat profiles work with the plain client attribute state)
        glGenVertexArrays(1, &opengl_vao);
        glBindVertexArray(opengl_vao);
    }

    if (GLAD_GL_ARB_depth_clamp) {
        glEnable(GL_DEPTH_CLAMP);
    }
    glDepthFunc(GL_LEQUAL);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    framebuffers.resize(1); // for the default screen buffer

    gfx_opengl_drain_errors("init");
}

static void gfx_opengl_on_resize(void) {
}

static void gfx_opengl_start_frame(void) {
    frame_count++;
}

static void gfx_opengl_end_frame(void) {
    glFlush();
    if (gl_debug_errors) {
        gfx_opengl_drain_errors("end of frame");
        if (++gl_frames_drained % 100 == 0) {
            sysLogPrintf(LOG_NOTE, "GL: error drain: %u GL errors in %u frames", gl_error_total, gl_frames_drained);
        }
    }
}

/* Frame capture (dev tool, env GE_PCDUMP) — see gfx_opengl.h. TEMP D70: read
 * the default framebuffer (the window back buffer; the scene renders there
 * directly at 1:1 window size) and write a P6 PPM. */
extern "C" bool gfx_opengl_pcdump_enabled(void) {
    static int cached = -1;
    if (cached < 0) cached = getenv("GE_PCDUMP") != NULL;
    return cached != 0;
}

static bool gfx_opengl_dump_fbo(GLuint fbo, uint32_t width, uint32_t height, const char* path) {
    size_t n = (size_t)width * height * 3;
    uint8_t* pixels = (uint8_t*)malloc(n);
    if (!pixels) return false;
    uint8_t* rgba = NULL;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glFinish();
    if (gl_es) {
        /* ES: only RGBA/UNSIGNED_BYTE is guaranteed readable; no glReadBuffer.
         * The default framebuffer is the current read target. */
        if (gl_es2 || fbo != 0) {
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        } else {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            glReadBuffer(GL_BACK);
        }
        rgba = (uint8_t*)malloc((size_t)width * height * 4);
        if (!rgba) { free(pixels); return false; }
        glReadPixels(0, 0, (GLsizei)width, (GLsizei)height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        for (size_t i = 0; i < (size_t)width * height; i++) {
            pixels[i * 3 + 0] = rgba[i * 4 + 0];
            pixels[i * 3 + 1] = rgba[i * 4 + 1];
            pixels[i * 3 + 2] = rgba[i * 4 + 2];
        }
        free(rgba);
    } else {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        if (fbo == 0) {
            glReadBuffer(GL_BACK);
        }
        glReadPixels(0, 0, (GLsizei)width, (GLsizei)height, GL_RGB, GL_UNSIGNED_BYTE, pixels);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }
    {
        GLenum e = glGetError();
        if (e) sysLogPrintf(LOG_WARNING, "dump_bound_fbo: glReadPixels err 0x%x (%ux%u)", (unsigned)e, width, height);
    }
    FILE* f = fopen(path, "wb");
    if (!f) { free(pixels); return false; }
    fprintf(f, "P6\n%u %u\n255\n", width, height);
    /* D168: glReadPixels() returns rows bottom-to-top (GL framebuffer origin is
     * bottom-left); PPM P6 is top-row-first. Emit rows in reverse so the capture
     * is the right way up. Previously written unreversed -> every GE_PCDUMP was
     * vertically flipped (the source of the bogus D114/D116 "text X-mirror"). */
    {
        size_t stride = (size_t)width * 3;
        for (uint32_t row = 0; row < height; row++)
            fwrite(pixels + (size_t)(height - 1 - row) * stride, 1, stride, f);
    }
    fclose(f);
    free(pixels);
    return true;
}

extern "C" bool gfx_opengl_dump_bound_fbo(uint32_t width, uint32_t height, const char* path) {
    return gfx_opengl_dump_fbo(0, width, height, path);
}

extern "C" bool gfx_opengl_dump_render_target(const char* path) {
    if (!gl_off.fbo || !gl_off.w) {
        return false;
    }
    /* the target keeps its contents until the next frame's begin_scene */
    bool ok = gfx_opengl_dump_fbo(gl_off.fbo, gl_off.w, gl_off.h, path);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return ok;
}

/* ------------------------------------------------------------------------------------------------------------
 * Render size: draw the scene at a low resolution into an off-screen target, then scale it up to the screen with
 * one textured full-screen triangle (ES 2.0 has no glBlitFramebuffer). The scene's colour target is an RGBA
 * texture (unsized format, CLAMP_TO_EDGE, no mipmaps: legal for NPOT in core ES 2.0); the depth buffer is a
 * renderbuffer, 24-bit with GL_OES_depth24 (always on desktop / ES3), else 16-bit.
 * gfx_pc.cpp decides the sizes (PG_RENDER_RES) and calls set_render_size / begin_scene / end_scene.
 * The scale-up runs after the last draw of a frame, so only the state the renderer's redundant-state filter
 * assumes is saved and restored (see gfx_opengl_end_scene).
 * ------------------------------------------------------------------------------------------------------------ */

/* Picture capture for the pi-games web remote (port/src/pigames.c; weak, so this tree builds and runs without it). */
extern "C" int pgRemoteTakeFrameRequest(void) __attribute__((weak));
extern "C" int pgRemoteWriteFrameBMP(const unsigned char* pixels, int w, int h, int bytes_per_pixel, int flip_y,
                                     int out_w) __attribute__((weak));

#ifndef GL_DEPTH_COMPONENT24
#define GL_DEPTH_COMPONENT24 0x81A6
#endif

static GLuint gl_compile_simple(GLenum type, const char* src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetShaderInfoLog(sh, sizeof(log) - 1, NULL, log);
        sysLogPrintf(LOG_ERROR, "GL: render-size shader compile failed: %s", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

/* the scale-up program and its one-triangle VBO (plus a private VAO on core/ES3) */
static bool gl_off_init_scaler(void) {
    if (gl_off.prog) {
        return true;
    }
    char vs[512], fs[768];
    const bool in_out = !gl_legacy;     /* GLSL 130+/300 es: in/out/texture(); 100/120: attribute/varying/texture2D */
    snprintf(vs, sizeof(vs), "#version %s\n%s vec2 aPos;\n%s vec2 vUV;\n"
             "void main() { vUV = aPos * 0.5 + 0.5; gl_Position = vec4(aPos, 0.0, 1.0); }\n",
             gl_glsl_version_str, in_out ? "in" : "attribute", in_out ? "out" : "varying");
    snprintf(fs, sizeof(fs), "#version %s\n%s%s vec2 vUV;\nuniform sampler2D uTex;\n%s"
             "void main() { %s = vec4(%s(uTex, vUV).rgb, 1.0); }\n",
             gl_glsl_version_str,
             gl_es ? "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n" : "",
             in_out ? "in" : "varying", in_out ? "out vec4 fragColor;\n" : "", in_out ? "fragColor" : "gl_FragColor",
             in_out ? "texture" : "texture2D");
    GLuint v = gl_compile_simple(GL_VERTEX_SHADER, vs);
    GLuint f = v ? gl_compile_simple(GL_FRAGMENT_SHADER, fs) : 0;
    if (!v || !f) {
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, v);
    glAttachShader(prog, f);
    glBindAttribLocation(prog, 0, "aPos");
    glLinkProgram(prog);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetProgramInfoLog(prog, sizeof(log) - 1, NULL, log);
        sysLogPrintf(LOG_ERROR, "GL: render-size shader link failed: %s", log);
        glDeleteProgram(prog);
        return false;
    }
    gl_off.u_tex = glGetUniformLocation(prog, "uTex");
    static const float tri[6] = { -1.f, -1.f, 3.f, -1.f, -1.f, 3.f };   /* one triangle that covers the screen */
    if (opengl_vao) {
        glGenVertexArrays(1, &gl_off.vao);
        glBindVertexArray(gl_off.vao);
    }
    glGenBuffers(1, &gl_off.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, gl_off.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
    if (opengl_vao) {
        /* core/ES3: the attribute state lives in our own VAO */
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void*)0);
        glBindVertexArray(opengl_vao);
    }
    /* ES 2.0 (no VAO): attribute arrays are global state, so none is touched here; end_scene sets them per frame */
    glBindBuffer(GL_ARRAY_BUFFER, opengl_vbo);
    gl_off.prog = prog;
    return true;
}

static void gl_off_release(void) {
    if (gl_off.fbo) { glDeleteFramebuffers(1, &gl_off.fbo); gl_off.fbo = 0; }
    if (gl_off.tex) { glDeleteTextures(1, &gl_off.tex); gl_off.tex = 0; }
    if (gl_off.depth) { glDeleteRenderbuffers(1, &gl_off.depth); gl_off.depth = 0; }
    gl_off.w = gl_off.h = 0;
}

/* (re)create the colour texture + depth renderbuffer + FBO at w x h; texture unit state is left as found */
static bool gl_off_create(uint32_t w, uint32_t h) {
    gl_off_release();
    GLint act = 0, tex0 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);

    const GLint filter = gl_off.filter_nearest ? GL_NEAREST : GL_LINEAR;
    glGenTextures(1, &gl_off.tex);
    glBindTexture(GL_TEXTURE_2D, gl_off.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
    glActiveTexture((GLenum)act);

    glGenFramebuffers(1, &gl_off.fbo);
    glGenRenderbuffers(1, &gl_off.depth);
    bool ok = false;
    const bool want24 = !gl_es2 || has_gl_ext("GL_OES_depth24");
    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        if (attempt == 1 && !want24) {
            break;      /* 16-bit was already tried */
        }
        gl_off.depth_fmt = (attempt == 0 && want24) ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT16;
        glBindRenderbuffer(GL_RENDERBUFFER, gl_off.depth);
        glRenderbufferStorage(GL_RENDERBUFFER, gl_off.depth_fmt, w, h);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, gl_off.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl_off.tex, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, gl_off.depth);
        ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (!ok) {
            sysLogPrintf(LOG_WARNING, "GL: render-size FBO incomplete with %d-bit depth",
                         gl_off.depth_fmt == GL_DEPTH_COMPONENT24 ? 24 : 16);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!ok) {
        gl_off_release();
        return false;
    }
    gl_off.w = w;
    gl_off.h = h;
    const bool d24 = gl_off.depth_fmt == GL_DEPTH_COMPONENT24;
    sysLogPrintf(LOG_NOTE, "GL: render target %ux%u RGBA texture + %d-bit depth renderbuffer%s", w, h, d24 ? 24 : 16,
                 gl_es2 ? (d24 ? " (GL_OES_depth24)" : " (GL_OES_depth24 not available)") : "");
    return true;
}

static void gl_off_fail(const char* why) {
    sysLogPrintf(LOG_WARNING, "GL: render size: %s; drawing at native size", why);
    gl_off.failed = true;
    gl_off.active = false;
}

static bool gfx_opengl_set_render_size(uint32_t rw, uint32_t rh, uint32_t sw, uint32_t sh, bool fill, bool nearest) {
    gl_off.sw = sw;     /* always told, also when native (the web-remote capture reads the back buffer at this size) */
    gl_off.sh = sh;
    if (rw == 0 || rh == 0 || gl_off.failed) {
        gl_off.active = false;
        return false;
    }
    if (!glGenFramebuffers || !glGenRenderbuffers || !glFramebufferTexture2D || !glCheckFramebufferStatus) {
        gl_off_fail("no framebuffer objects");
        return false;
    }
    GLint maxrb = 0;
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &maxrb);
    const int maxtex = gfx_opengl_get_max_texture_size();
    const int lim = (maxrb > 0 && maxrb < maxtex) ? maxrb : maxtex;
    if ((int)rw > lim || (int)rh > lim) {
        gl_off_fail("size exceeds the GPU's texture/renderbuffer limit");
        return false;
    }
    if (!gl_off_init_scaler()) {
        gl_off_fail("scale-up shader unavailable");
        return false;
    }
    if (gl_off.w != rw || gl_off.h != rh) {
        gl_off.filter_nearest = nearest;
        if (!gl_off_create(rw, rh)) {
            gl_off_fail("could not create the render target");
            return false;
        }
    } else if (gl_off.filter_nearest != nearest) {
        gl_off.filter_nearest = nearest;
        GLint act = 0, tex0 = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
        glBindTexture(GL_TEXTURE_2D, gl_off.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
        glActiveTexture((GLenum)act);
    }
    gl_off.fill = fill;
    gl_off.active = true;
    return true;
}

static void gfx_opengl_begin_scene(void) {
    if (gl_off.active) {
        glBindFramebuffer(GL_FRAMEBUFFER, gl_off.fbo);
    }
}

/* web-remote picture: read the finished scene (off-screen target, or the back buffer when native) */
static void gl_capture_frame(void) {
    static unsigned char* buf = NULL;
    static size_t cap = 0;
    if (!pgRemoteTakeFrameRequest || !pgRemoteWriteFrameBMP) {
        return;
    }
    const int out_w = pgRemoteTakeFrameRequest();
    if (out_w <= 0) {
        return;
    }
    uint32_t w, h;
    if (gl_off.active) {
        w = gl_off.w;
        h = gl_off.h;
        glBindFramebuffer(GL_FRAMEBUFFER, gl_off.fbo);
    } else {
        w = gl_off.sw;
        h = gl_off.sh;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    if (w == 0 || h == 0) {
        return;
    }
    const size_t need = (size_t)w * h * 4;
    if (need > cap) {
        free(buf);
        buf = (unsigned char*)malloc(need);
        cap = buf ? need : 0;
        if (!buf) {
            return;
        }
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    pgRemoteWriteFrameBMP(buf, (int)w, (int)h, 4, 1 /* glReadPixels rows are bottom-up */, out_w);
}

static void gfx_opengl_end_scene(void) {
    gl_capture_frame();
    if (!gl_off.active) {
        return;
    }

    /* --- save what the main renderer's cached state assumes (it filters redundant state changes) --- */
    const GLboolean s_scissor = glIsEnabled(GL_SCISSOR_TEST), s_depth = glIsEnabled(GL_DEPTH_TEST),
                    s_blend = glIsEnabled(GL_BLEND), s_cull = glIsEnabled(GL_CULL_FACE);
    GLint act = 0, tex0 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
    struct ShaderProgram* prg = gl_current_prg;
    if (!opengl_vao && prg) {
        /* no VAO (ES 2.0): attribute arrays are global; the scene's must not stay enabled around our draw */
        for (int i = 0; i < prg->num_attribs; i++) {
            if (prg->attrib_locations[i] >= 0) {
                glDisableVertexAttribArray(prg->attrib_locations[i]);
            }
        }
    }

    /* --- scale-up into the window --- */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    int x = 0, y = 0, fw = (int)gl_off.sw, fh = (int)gl_off.sh;
    if (!gl_off.fill) {     /* keep the shape: as large as fits, centred */
        if ((long)gl_off.w * gl_off.sh >= (long)gl_off.h * gl_off.sw) {
            fh = (int)((long)gl_off.sw * gl_off.h / gl_off.w);
        } else {
            fw = (int)((long)gl_off.sh * gl_off.w / gl_off.h);
        }
        x = ((int)gl_off.sw - fw) / 2;
        y = ((int)gl_off.sh - fh) / 2;
    }
    /* clear first: clean bars, and on a tile-based GPU (vc4) no load of last frame's pixels */
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(x, y, fw, fh);
    glUseProgram(gl_off.prog);
    glUniform1i(gl_off.u_tex, 0);
    glBindTexture(GL_TEXTURE_2D, gl_off.tex);
    if (opengl_vao) {
        glBindVertexArray(gl_off.vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(opengl_vao);
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, gl_off.vbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void*)0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisableVertexAttribArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, opengl_vbo);
    }

    /* --- restore --- */
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
    glActiveTexture((GLenum)act);
    glUseProgram(prg ? prg->opengl_program_id : 0);
    if (!opengl_vao && prg) {
        gfx_opengl_vertex_array_set_attribs(prg);   /* re-enable + re-point at opengl_vbo (bound above) */
    }
    if (gl_last_vp[0] >= 0) {
        glViewport(gl_last_vp[0], gl_last_vp[1], gl_last_vp[2], gl_last_vp[3]);
    }
    if (s_scissor) glEnable(GL_SCISSOR_TEST);
    if (s_depth) glEnable(GL_DEPTH_TEST);
    if (s_blend) glEnable(GL_BLEND);
    if (s_cull) glEnable(GL_CULL_FACE);
}

static void gfx_opengl_finish_render(void) {
}

static int gfx_opengl_create_framebuffer() {
    size_t i = framebuffers.size();
    framebuffers.resize(i + 1);

    if (!gfx_framebuffers_enabled) {
        /* no GL objects at all (ES 2.0 has no usable FBO path here); clrbuf stays 0 */
        return i;
    }

    GLuint clrbuf;
    glGenTextures(1, &clrbuf);
    glBindTexture(GL_TEXTURE_2D, clrbuf);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    framebuffers[i].clrbuf = clrbuf;

    GLuint clrbuf_msaa;
    glGenRenderbuffers(1, &clrbuf_msaa);
    framebuffers[i].clrbuf_msaa = clrbuf_msaa;

    GLuint rbo;
    glGenRenderbuffers(1, &rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 1, 1);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    framebuffers[i].rbo = rbo;

    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    framebuffers[i].fbo = fbo;

    return i;
}

static void gfx_opengl_update_framebuffer_parameters(int fb_id, uint32_t width, uint32_t height, uint32_t msaa_level,
                                                     bool opengl_invert_y, bool render_target, bool has_depth_buffer,
                                                     bool can_extract_depth) {
    Framebuffer& fb = framebuffers[fb_id];

    width = max(width, 1U);
    height = max(height, 1U);

    if (!gfx_framebuffers_enabled) {
        msaa_level = 1; /* scene draws to the default framebuffer: no multisampling, no GL_MAX_SAMPLES query */
    }

    if (msaa_level > 1) {
        /* Requesting more samples than the GPU supports is an error, not a clamp. */
        static GLint maxSamples = 0;
        if (maxSamples == 0) {
            glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
        }
        if (maxSamples > 0 && msaa_level > (uint32_t)maxSamples) {
            msaa_level = (uint32_t)maxSamples;
        }
    }

    if (gfx_framebuffers_enabled) {
        glBindFramebuffer(GL_FRAMEBUFFER, fb.fbo);

        if (fb_id != 0) {
            if (fb.width != width || fb.height != height || fb.msaa_level != msaa_level) {
                if (msaa_level <= 1) {
                    glBindTexture(GL_TEXTURE_2D, fb.clrbuf);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, width, height, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
                    glBindTexture(GL_TEXTURE_2D, 0);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fb.clrbuf, 0);
                } else {
                    glBindRenderbuffer(GL_RENDERBUFFER, fb.clrbuf_msaa);
                    glRenderbufferStorageMultisample(GL_RENDERBUFFER, msaa_level, GL_RGB8, width, height);
                    glBindRenderbuffer(GL_RENDERBUFFER, 0);
                    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, fb.clrbuf_msaa);
                }
            }

            if (has_depth_buffer &&
                (fb.width != width || fb.height != height || fb.msaa_level != msaa_level || !fb.has_depth_buffer)) {
                glBindRenderbuffer(GL_RENDERBUFFER, fb.rbo);
                if (msaa_level <= 1) {
                    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
                } else {
                    glRenderbufferStorageMultisample(GL_RENDERBUFFER, msaa_level, GL_DEPTH24_STENCIL8, width, height);
                }
                glBindRenderbuffer(GL_RENDERBUFFER, 0);
            }

            if (!fb.has_depth_buffer && has_depth_buffer) {
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, fb.rbo);
            } else if (fb.has_depth_buffer && !has_depth_buffer) {
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
            }
        }
    } else {
        has_depth_buffer = false;
    }

    fb.width = width;
    fb.height = height;
    fb.has_depth_buffer = has_depth_buffer;
    fb.msaa_level = msaa_level;
    fb.invert_y = opengl_invert_y;
}

bool gfx_opengl_start_draw_to_framebuffer(int fb_id, float noise_scale) {
    if (gfx_framebuffers_enabled && fb_id < (int)framebuffers.size()) {
        Framebuffer& fb = framebuffers[fb_id];
        if (noise_scale != 0.0f) {
            current_noise_scale = 1.0f / noise_scale;
        }
        /* fb_id 0 is the on-screen target: bind the window's default
         * framebuffer (GL name 0), not framebuffers[0].fbo (a generated but
         * attachment-less FBO -> incomplete -> nothing renders on a strict
         * GL implementation like Mesa/llvmpipe). */
        glBindFramebuffer(GL_FRAMEBUFFER, fb_id == 0 ? gl_screen_fbo() : fb.fbo);
        current_framebuffer = fb_id;
        return true;
    } else {
        return false;
    }
}

void gfx_opengl_clear_framebuffer(bool clear_color, bool clear_depth) {
    glDisable(GL_SCISSOR_TEST);
    
    GLbitfield mask = 0;
    if (clear_color) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (clear_depth) {
        glDepthMask(GL_TRUE);
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    glClear(mask);
    if (clear_depth) {
        glDepthMask(current_depth_mask ? GL_TRUE : GL_FALSE);
    }

    glEnable(GL_SCISSOR_TEST);
}

void gfx_opengl_resolve_msaa_color_buffer(int fb_id_target, int fb_id_source) {
    if (!gfx_framebuffers_enabled) {
        return;
    }

    Framebuffer& fb_dst = framebuffers[fb_id_target];
    Framebuffer& fb_src = framebuffers[fb_id_source];
    glDisable(GL_SCISSOR_TEST);
    /* fb_id 0 is the window: GL name 0, not framebuffers[0].fbo (see
     * gfx_opengl_start_draw_to_framebuffer). */
    GLuint dst_fbo = fb_id_target == 0 ? gl_screen_fbo() : fb_dst.fbo;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb_src.fbo);
    if (gl_es && fb_src.msaa_level > 1 && dst_fbo == 0) {
        /* GLES forbids a multisample blit between different formats, and the
         * window's format (usually RGBA8) differs from our RGB8 buffer. Resolve
         * into a single-sample RGB8 buffer first; that blit may convert. */
        static GLuint resolveFbo = 0, resolveRb = 0;
        static uint32_t resolveW = 0, resolveH = 0;
        if (resolveFbo == 0) {
            glGenFramebuffers(1, &resolveFbo);
            glGenRenderbuffers(1, &resolveRb);
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFbo);
        if (resolveW != fb_src.width || resolveH != fb_src.height) {
            glBindRenderbuffer(GL_RENDERBUFFER, resolveRb);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGB8, fb_src.width, fb_src.height);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, resolveRb);
            resolveW = fb_src.width;
            resolveH = fb_src.height;
        }
        glBlitFramebuffer(0, 0, fb_src.width, fb_src.height, 0, 0, fb_src.width, fb_src.height, GL_COLOR_BUFFER_BIT,
                          GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, resolveFbo);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
    glBlitFramebuffer(0, 0, fb_src.width, fb_src.height, 0, 0, fb_dst.width, fb_dst.height, GL_COLOR_BUFFER_BIT,
                      GL_NEAREST);
    /* current_framebuffer is an fb_id, not a GL name. */
    glBindFramebuffer(GL_FRAMEBUFFER, current_framebuffer == 0 ? gl_screen_fbo() : framebuffers[current_framebuffer].fbo);
    glEnable(GL_SCISSOR_TEST);
}

void* gfx_opengl_get_framebuffer_texture_id(int fb_id) {
    return (void*)(uintptr_t)framebuffers[fb_id].clrbuf;
}

void gfx_opengl_select_texture_fb(int fb_id) {
    // glDisable(GL_DEPTH_TEST);
    glActiveTexture(GL_TEXTURE0 + 0);
    glBindTexture(GL_TEXTURE_2D, framebuffers[fb_id].clrbuf);

    current_textures_linear_filter[0] = true;
    gl_bound_tex[0] = framebuffers[fb_id].clrbuf;
    gl_active_tile = 0;
    if (gl_legacy) {
        gl_tex_sizes[gl_bound_tex[0]] = { (float)framebuffers[fb_id].width, (float)framebuffers[fb_id].height };
        if (gl_current_prg) {
            gfx_opengl_push_tex_sizes(gl_current_prg);
        }
    }
}

void gfx_opengl_copy_framebuffer(int fb_dst, int fb_src, int left, int top, bool flip_y, bool use_back) {
    if (!gfx_framebuffers_enabled || fb_dst >= (int)framebuffers.size() || fb_src >= (int)framebuffers.size()) {
        return;
    }

    const Framebuffer& src = framebuffers[fb_src];
    const Framebuffer& dst = framebuffers[fb_dst];

    int srcX0, srcY0, srcX1, srcY1;
    int dstX0, dstY0, dstX1, dstY1;

    dstX0 = dstY0 = 0;
    dstX1 = dst.width;
    dstY1 = dst.height;

    if (left >= 0 && top >= 0) {
        // unscaled rect copy
        srcX0 = left;
        srcY0 = top;
        srcX1 = left + dst.width;
        srcY1 = top + dst.height;
    } else {
        // scaled full copy
        srcX0 = 0;
        srcY0 = 0;
        srcX1 = src.width;
        srcY1 = src.height;
    }

    glDisable(GL_SCISSOR_TEST);

    /* with a render size active, "the screen" (fb 0) is the off-screen target */
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (fb_src == 0 && gl_off.active) ? gl_off.fbo : src.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (fb_dst == 0 && gl_off.active) ? gl_off.fbo : dst.fbo);

    if (flip_y) {
        // flip the dst rect to mirror the image vertically
        std::swap(dstY0, dstY1);
    }

    if (fb_src == 0) {
        // GLES does not support GL_FRONT here
        glReadBuffer((use_back || gl_es) ? GL_BACK : GL_FRONT);
    } else {
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }

    glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glBindFramebuffer(GL_FRAMEBUFFER, (current_framebuffer == 0 && gl_off.active) ? gl_off.fbo : framebuffers[current_framebuffer].fbo);

    glReadBuffer(GL_BACK);

    glEnable(GL_SCISSOR_TEST);
}

void gfx_opengl_set_texture_filter(FilteringMode mode) {
    current_filter_mode = mode;
}

FilteringMode gfx_opengl_get_texture_filter(void) {
    return current_filter_mode;
}

void gfx_opengl_set_mipmap_filter(MipmapFilteringMode mode) {
    current_mipmap_filter_mode = mode;
}

static int gfx_opengl_get_max_anisotropy_level() {
	return gl_ext_aniso ? (int)gl_max_aniso_level : 1;
}

static void gfx_opengl_set_anisotropy_level(int level) {
	current_anisotropy_level = level;
}

struct GfxRenderingAPI gfx_opengl_api = {
    gfx_opengl_get_name,
    gfx_opengl_get_max_texture_size,
    gfx_opengl_get_clip_parameters,
    gfx_opengl_unload_shader,
    gfx_opengl_load_shader,
    gfx_opengl_create_and_load_new_shader,
    gfx_opengl_lookup_shader,
    gfx_opengl_shader_get_info,
    gfx_opengl_clear_shaders,
    gfx_opengl_new_texture,
    gfx_opengl_select_texture,
    gfx_opengl_upload_texture,
    gfx_opengl_set_sampler_parameters,
    gfx_opengl_set_depth_mode,
    gfx_opengl_set_depth_range,
    gfx_opengl_set_viewport,
    gfx_opengl_set_scissor,
    gfx_opengl_set_use_alpha,
    gfx_opengl_draw_triangles,
    gfx_opengl_init,
    gfx_opengl_on_resize,
    gfx_opengl_start_frame,
    gfx_opengl_end_frame,
    gfx_opengl_finish_render,
    gfx_opengl_create_framebuffer,
    gfx_opengl_update_framebuffer_parameters,
    gfx_opengl_start_draw_to_framebuffer,
    gfx_opengl_copy_framebuffer,
    gfx_opengl_clear_framebuffer,
    gfx_opengl_resolve_msaa_color_buffer,
    gfx_opengl_get_framebuffer_texture_id,
    gfx_opengl_select_texture_fb,
    gfx_opengl_delete_texture,
    gfx_opengl_set_texture_filter,
    gfx_opengl_get_texture_filter,
    gfx_opengl_set_mipmap_filter,
    gfx_opengl_set_anisotropy_level,
    gfx_opengl_get_max_anisotropy_level,
    gfx_opengl_set_render_size,
    gfx_opengl_begin_scene,
    gfx_opengl_end_scene
};
