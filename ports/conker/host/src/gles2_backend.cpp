// OpenGL ES 2.0 back end of the PiDen build (strict ES 2.0: GLSL ES 1.00 with precision qualifiers, 8 or fewer
// attributes and varyings, no derivatives, no gl_FragDepth, no texelFetch, 16-bit indices, power-of-two
// textures only, so no NPOT wrap problems). All GL entry points are loaded through SDL_GL_GetProcAddress.
#include "gfx.h"

#include <SDL.h>
#include <SDL_opengles2.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

namespace gfx {

bool Pipe::operator==(const Pipe& o) const { return std::memcmp(this, &o, sizeof(Pipe)) == 0; }

namespace {

// ------------------------------------------------------------------------------------------ GL loader
#define GL_FUNCS(X) \
    X(PFNGLGETSTRINGPROC, glGetString) X(PFNGLENABLEPROC, glEnable) X(PFNGLDISABLEPROC, glDisable) \
    X(PFNGLVIEWPORTPROC, glViewport) X(PFNGLSCISSORPROC, glScissor) X(PFNGLCLEARPROC, glClear) \
    X(PFNGLCLEARCOLORPROC, glClearColor) X(PFNGLCLEARDEPTHFPROC, glClearDepthf) X(PFNGLDEPTHMASKPROC, glDepthMask) \
    X(PFNGLCOLORMASKPROC, glColorMask) X(PFNGLDEPTHFUNCPROC, glDepthFunc) X(PFNGLBLENDFUNCPROC, glBlendFunc) \
    X(PFNGLCULLFACEPROC, glCullFace) X(PFNGLFRONTFACEPROC, glFrontFace) X(PFNGLPOLYGONOFFSETPROC, glPolygonOffset) \
    X(PFNGLCREATESHADERPROC, glCreateShader) X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) X(PFNGLDELETESHADERPROC, glDeleteShader) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) X(PFNGLATTACHSHADERPROC, glAttachShader) \
    X(PFNGLBINDATTRIBLOCATIONPROC, glBindAttribLocation) X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
    X(PFNGLUSEPROGRAMPROC, glUseProgram) X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
    X(PFNGLUNIFORM1IPROC, glUniform1i) X(PFNGLUNIFORM1FPROC, glUniform1f) X(PFNGLUNIFORM2FPROC, glUniform2f) \
    X(PFNGLUNIFORM4FVPROC, glUniform4fv) X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) X(PFNGLGENBUFFERSPROC, glGenBuffers) \
    X(PFNGLBINDBUFFERPROC, glBindBuffer) X(PFNGLBUFFERDATAPROC, glBufferData) X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLDRAWELEMENTSPROC, glDrawElements) X(PFNGLDRAWARRAYSPROC, glDrawArrays) \
    X(PFNGLGENTEXTURESPROC, glGenTextures) X(PFNGLBINDTEXTUREPROC, glBindTexture) X(PFNGLDELETETEXTURESPROC, glDeleteTextures) \
    X(PFNGLTEXIMAGE2DPROC, glTexImage2D) X(PFNGLTEXPARAMETERIPROC, glTexParameteri) X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
    X(PFNGLPIXELSTOREIPROC, glPixelStorei) X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
    X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) \
    X(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers) X(PFNGLREADPIXELSPROC, glReadPixels) \
    X(PFNGLGETINTEGERVPROC, glGetIntegerv) X(PFNGLGETERRORPROC, glGetError) X(PFNGLFINISHPROC, glFinish)

#define DECL(T, n) T n = nullptr;
GL_FUNCS(DECL)
#undef DECL

bool load_gl() {
#define LOAD(T, n) n = (T)SDL_GL_GetProcAddress(#n); if (!n) { std::fprintf(stderr, "[gl] missing %s\n", #n); return false; }
    GL_FUNCS(LOAD)
#undef LOAD
    return true;
}

// ------------------------------------------------------------------------------------------ state
SDL_Window* g_window = nullptr;
SDL_GLContext g_ctx = nullptr;
int g_win_w = 0, g_win_h = 0;
int g_pic_x = 0, g_pic_y = 0, g_pic_w = 0, g_pic_h = 0;   // where the 4:3 picture sits in the window (present())
bool g_nearest_present = false;
int g_frame_w = 0, g_frame_h = 0;
std::string g_version;
Stats g_stats{};
GLenum g_depth_fmt = GL_DEPTH_COMPONENT16;

struct RT {
    bool used = false;
    int w = 0, h = 0;
    GLuint fbo = 0, tex = 0, depth = 0;
};
std::vector<RT> g_rts;
int g_cur_rt = -2;

struct Program {
    GLuint prog = 0;
    GLint u_tex0 = -1, u_tex1 = -1, u_t0 = -1, u_t1 = -1, u_prim = -1, u_env = -1, u_fog = -1, u_blend = -1,
          u_fill = -1, u_misc = -1;
};

struct PipeHash {
    size_t operator()(const Pipe& p) const {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(&p);
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < sizeof(Pipe); i++) h = (h ^ b[i]) * 1099511628211ull;
        return (size_t)h;
    }
};
std::unordered_map<Pipe, Program, PipeHash> g_progs;
Program g_blit;
GLuint g_vbo = 0, g_ibo = 0;
size_t g_vbo_off = 0, g_ibo_off = 0;
constexpr size_t VBO_SIZE = 1 << 21, IBO_SIZE = 1 << 20;
GLuint g_raw_tex = 0;

const Program* g_cur_prog = nullptr;

// ------------------------------------------------------------------------------------------ shaders
GLuint compile(GLenum type, const std::string& src, const char* what) {
    GLuint s = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[gl] %s shader failed:\n%s\n--- source ---\n%s\n", what, log, src.c_str());
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link(const std::string& vs, const std::string& fs, const char* what) {
    GLuint v = compile(GL_VERTEX_SHADER, vs, what);
    GLuint f = compile(GL_FRAGMENT_SHADER, fs, what);
    if (!v || !f) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aTex");
    glBindAttribLocation(p, 2, "aCol");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[gl] %s link failed:\n%s\n", what, log);
        return 0;
    }
    return p;
}

const char* kVert =
    "attribute vec4 aPos;\n"
    "attribute vec2 aTex;\n"
    "attribute vec4 aCol;\n"
    "uniform vec4 uT0;\n"
    "uniform vec4 uT1;\n"
    "varying vec4 vCol;\n"
    "varying vec2 vT0;\n"
    "varying vec2 vT1;\n"
    "void main() {\n"
    "  gl_Position = aPos;\n"
    "  vCol = aCol;\n"
    "  vT0 = aTex * uT0.xy + uT0.zw;\n"
    "  vT1 = aTex * uT1.xy + uT1.zw;\n"
    "}\n";

// Combiner input expressions. Cycle 1 sees the first cycle's result as "comb".
std::string rgb_in(int slot, int v, int cyc) {
    switch (slot) {
    case 0: // a
        switch (v) { case 0: return cyc ? "comb.rgb" : "vec3(0.0)"; case 1: return "t0.rgb"; case 2: return "t1.rgb";
                     case 3: return "uPrim.rgb"; case 4: return "vCol.rgb"; case 5: return "uEnv.rgb";
                     case 6: return "vec3(1.0)"; case 7: return "vec3(0.5)"; default: return "vec3(0.0)"; }
    case 1: // b
        switch (v) { case 0: return cyc ? "comb.rgb" : "vec3(0.0)"; case 1: return "t0.rgb"; case 2: return "t1.rgb";
                     case 3: return "uPrim.rgb"; case 4: return "vCol.rgb"; case 5: return "uEnv.rgb";
                     case 6: return "vec3(0.0)"; case 7: return "vec3(uMisc.z)"; default: return "vec3(0.0)"; }
    case 2: // c
        switch (v) { case 0: return cyc ? "comb.rgb" : "vec3(0.0)"; case 1: return "t0.rgb"; case 2: return "t1.rgb";
                     case 3: return "uPrim.rgb"; case 4: return "vCol.rgb"; case 5: return "uEnv.rgb";
                     case 6: return "vec3(0.0)"; case 7: return cyc ? "vec3(comb.a)" : "vec3(0.0)";
                     case 8: return "vec3(t0.a)"; case 9: return "vec3(t1.a)"; case 10: return "vec3(uPrim.a)";
                     case 11: return "vec3(vCol.a)"; case 12: return "vec3(uEnv.a)"; case 13: return "vec3(uMisc.y)";
                     case 14: return "vec3(uMisc.x)"; case 15: return "vec3(uMisc.w)"; default: return "vec3(0.0)"; }
    default: // d
        switch (v) { case 0: return cyc ? "comb.rgb" : "vec3(0.0)"; case 1: return "t0.rgb"; case 2: return "t1.rgb";
                     case 3: return "uPrim.rgb"; case 4: return "vCol.rgb"; case 5: return "uEnv.rgb";
                     case 6: return "vec3(1.0)"; default: return "vec3(0.0)"; }
    }
}

std::string alpha_in(int slot, int v, int cyc) {
    if (slot == 2) { // c
        switch (v) { case 0: return "uMisc.y"; case 1: return "t0.a"; case 2: return "t1.a"; case 3: return "uPrim.a";
                     case 4: return "vCol.a"; case 5: return "uEnv.a"; case 6: return "uMisc.x"; default: return "0.0"; }
    }
    switch (v) { case 0: return cyc ? "comb.a" : "0.0"; case 1: return "t0.a"; case 2: return "t1.a";
                 case 3: return "uPrim.a"; case 4: return "vCol.a"; case 5: return "uEnv.a"; case 6: return "1.0";
                 default: return "0.0"; }
}

std::string gen_fragment(const Pipe& p) {
    std::string s;
    s += "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n";
    s += "varying vec4 vCol;\nvarying vec2 vT0;\nvarying vec2 vT1;\n";
    s += "uniform sampler2D uTex0;\nuniform sampler2D uTex1;\n";
    s += "uniform vec4 uPrim;\nuniform vec4 uEnv;\nuniform vec4 uFog;\nuniform vec4 uBlend;\nuniform vec4 uFill;\nuniform vec4 uMisc;\n";
    s += "void main() {\n";
    s += (p.tex & 1) ? "  vec4 t0 = texture2D(uTex0, vT0);\n" : "  vec4 t0 = vec4(1.0);\n";
    s += (p.tex & 2) ? "  vec4 t1 = texture2D(uTex1, vT1);\n" : "  vec4 t1 = vec4(1.0);\n";
    s += "  vec4 comb = vec4(0.0);\n";
    if (p.cycles == 4) {
        s += "  comb = uFill;\n";
    } else if (p.cycles == 3) {
        s += "  comb = t0;\n";
    } else {
        int first = (p.cycles == 2) ? 0 : 1;   // one-cycle mode runs the second cycle's equation
        int last = 1;
        for (int c = first; c <= last; c++) {
            int cyc = (p.cycles == 2) ? c : 0;
            auto A = [&](int i) { return rgb_in(i, p.cc[c][0][i], cyc); };
            auto AA = [&](int i) { return alpha_in(i, p.cc[c][1][i], cyc); };
            s += "  {\n";
            s += "    vec3 rgb = clamp((" + A(0) + " - " + A(1) + ") * " + A(2) + " + " + A(3) + ", 0.0, 1.0);\n";
            s += "    float al = clamp((" + AA(0) + " - " + AA(1) + ") * " + AA(2) + " + " + AA(3) + ", 0.0, 1.0);\n";
            s += "    comb = vec4(rgb, al);\n";
            s += "  }\n";
        }
    }
    // alpha test
    if (p.atest == 1) s += "  if (comb.a < uBlend.a) discard;\n";
    else if (p.atest == 2) s += "  if (comb.a < 0.5) discard;\n";
    // fog
    if (p.fog == 1) s += "  comb.rgb = mix(comb.rgb, uFog.rgb, clamp(vCol.a, 0.0, 1.0));\n";
    else if (p.fog == 2) s += "  comb.rgb = mix(comb.rgb, uFog.rgb, uFog.a);\n";
    else if (p.fog == 3) s += "  comb.rgb = uFog.rgb;\n";
    // output alpha
    if (p.blend == 2) s += "  comb.a = vCol.a;\n";
    else if (p.blend == 3) s += "  comb.a = uFog.a;\n";
    else if (p.blend == 0) s += "  comb.a = 1.0;\n";
    static const char* dbg = std::getenv("CONKER_DBG_SHADER");
    if (dbg && dbg[0] == 'f') s += "  comb = vec4(1.0, 0.0, 1.0, 1.0);\n";
    else if (dbg && dbg[0] == 's') s += "  comb = vec4(vCol.rgb, 1.0);\n";
    else if (dbg && dbg[0] == 't') s += "  comb = vec4(t0.rgb, 1.0);\n";
    s += "  gl_FragColor = comb;\n}\n";
    return s;
}

const Program* get_program(const Pipe& pipe) {
    auto it = g_progs.find(pipe);
    if (it != g_progs.end()) return &it->second;
    Program pr;
    pr.prog = link(kVert, gen_fragment(pipe), "combiner");
    if (pr.prog) {
        pr.u_tex0 = glGetUniformLocation(pr.prog, "uTex0");
        pr.u_tex1 = glGetUniformLocation(pr.prog, "uTex1");
        pr.u_t0 = glGetUniformLocation(pr.prog, "uT0");
        pr.u_t1 = glGetUniformLocation(pr.prog, "uT1");
        pr.u_prim = glGetUniformLocation(pr.prog, "uPrim");
        pr.u_env = glGetUniformLocation(pr.prog, "uEnv");
        pr.u_fog = glGetUniformLocation(pr.prog, "uFog");
        pr.u_blend = glGetUniformLocation(pr.prog, "uBlend");
        pr.u_fill = glGetUniformLocation(pr.prog, "uFill");
        pr.u_misc = glGetUniformLocation(pr.prog, "uMisc");
        g_stats.shaders++;
    }
    return &g_progs.emplace(pipe, pr).first->second;
}

bool make_blit() {
    const char* vs =
        "attribute vec4 aPos; attribute vec2 aTex; attribute vec4 aCol;\n"
        "uniform vec4 uT0; varying vec2 vT0;\n"
        "void main() { gl_Position = aPos; vT0 = aTex; }\n";
    const char* fs =
        "precision mediump float; varying vec2 vT0; uniform sampler2D uTex0;\n"
        "void main() { gl_FragColor = vec4(texture2D(uTex0, vT0).rgb, 1.0); }\n";
    g_blit.prog = link(vs, fs, "blit");
    if (!g_blit.prog) return false;
    g_blit.u_tex0 = glGetUniformLocation(g_blit.prog, "uTex0");
    return true;
}

// ------------------------------------------------------------------------------------------ targets
void rt_alloc(RT& r, int w, int h) {
    r.w = w; r.h = h;
    if (!r.tex) glGenTextures(1, &r.tex);
    glBindTexture(GL_TEXTURE_2D, r.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (!r.depth) glGenRenderbuffers(1, &r.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, r.depth);
    glRenderbufferStorage(GL_RENDERBUFFER, g_depth_fmt, w, h);
    if (!r.fbo) glGenFramebuffers(1, &r.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r.tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r.depth);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) std::fprintf(stderr, "[gl] framebuffer %dx%d incomplete (0x%x)\n", w, h, st);
    g_cur_rt = -3;
}

void bind_rt(int rt) {
    if (g_cur_rt == rt) return;
    g_cur_rt = rt;
    if (rt < 0) glBindFramebuffer(GL_FRAMEBUFFER, 0);
    else glBindFramebuffer(GL_FRAMEBUFFER, g_rts[rt].fbo);
}

void set_attribs() {
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ibo);
}

void apply_tex(int unit, const TexBinding& tb) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tb.id);
    auto wrap = [](uint8_t w) { return w == 0 ? GL_REPEAT : (w == 1 ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE); };
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(tb.wrapS));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(tb.wrapT));
    GLint f = tb.linear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
}

}  // namespace

// ------------------------------------------------------------------------------------------ public
bool init(SDL_Window* window, int frame_w, int frame_h, int, int, bool nearest_present) {
    g_window = window;
    g_frame_w = frame_w; g_frame_h = frame_h;
    g_nearest_present = nearest_present;
    g_ctx = SDL_GL_CreateContext(window);
    if (!g_ctx) {
        std::fprintf(stderr, "[gl] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_GL_MakeCurrent(window, g_ctx);
    if (!load_gl()) return false;
    const char* ver = (const char*)glGetString(GL_VERSION);
    const char* sl = (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION);
    const char* rend = (const char*)glGetString(GL_RENDERER);
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    g_version = std::string(ver ? ver : "?") + " / GLSL " + (sl ? sl : "?") + " / " + (rend ? rend : "?");
    std::printf("[gl] GL_VERSION: %s\n[gl] GL_SHADING_LANGUAGE_VERSION: %s\n[gl] GL_RENDERER: %s\n",
        ver ? ver : "?", sl ? sl : "?", rend ? rend : "?");
    if (ext && std::strstr(ext, "GL_OES_depth24")) g_depth_fmt = GL_DEPTH_COMPONENT24_OES;
    SDL_GL_GetDrawableSize(window, &g_win_w, &g_win_h);
    if (!make_blit()) return false;
    glGenBuffers(1, &g_vbo);
    glGenBuffers(1, &g_ibo);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBufferData(GL_ARRAY_BUFFER, VBO_SIZE, nullptr, GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, IBO_SIZE, nullptr, GL_STREAM_DRAW);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glEnable(GL_SCISSOR_TEST);
    return true;
}

void shutdown() {
    if (g_ctx) { SDL_GL_DeleteContext(g_ctx); g_ctx = nullptr; }
}

const char* gl_version_string() { return g_version.c_str(); }
Stats& stats() { return g_stats; }
void window_size(int* w, int* h) { SDL_GL_GetDrawableSize(g_window, &g_win_w, &g_win_h); *w = g_win_w; *h = g_win_h; }

int rt_create(int w, int h) {
    for (size_t i = 0; i < g_rts.size(); i++) {
        if (!g_rts[i].used) { g_rts[i] = RT{}; g_rts[i].used = true; rt_alloc(g_rts[i], w, h); return (int)i; }
    }
    g_rts.emplace_back();
    g_rts.back().used = true;
    rt_alloc(g_rts.back(), w, h);
    return (int)g_rts.size() - 1;
}
void rt_resize(int rt, int w, int h) { rt_alloc(g_rts[rt], w, h); }
void rt_destroy(int rt) {
    RT& r = g_rts[rt];
    if (!r.used) return;
    glDeleteFramebuffers(1, &r.fbo); glDeleteTextures(1, &r.tex); glDeleteRenderbuffers(1, &r.depth);
    r = RT{};
    g_cur_rt = -3;
}
uint32_t rt_texture(int rt) { return g_rts[rt].tex; }

void rt_clear(int rt, bool color, bool depth, const float rgba[4], const int sc[4]) {
    bind_rt(rt);
    glScissor(sc[0], sc[1], sc[2], sc[3]);
    GLbitfield m = 0;
    if (color) { glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); glClearColor(rgba[0], rgba[1], rgba[2], rgba[3]); m |= GL_COLOR_BUFFER_BIT; }
    if (depth) { glDepthMask(GL_TRUE); glClearDepthf(1.0f); m |= GL_DEPTH_BUFFER_BIT; }
    if (m) glClear(m);
}

uint32_t tex_create(int w, int h, int fmt, const void* data) {
    GLuint id = 0;
    glGenTextures(1, &id);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, id);
    if (fmt == 0) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, data);
    else if (fmt == 1) glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, w, h, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, data);
    else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    g_stats.tex_uploads++;
    g_stats.tex_bytes += (uint32_t)(w * h * (fmt == 2 ? 4 : 2));
    return id;
}
void tex_delete(uint32_t id) { GLuint i = id; glDeleteTextures(1, &i); }

void draw(const DrawCtx& c, const Vtx* v, int nv, const uint16_t* idx, int ni) {
    if (ni < 3 || nv < 3) return;
    const Program* pr = get_program(c.pipe);
    if (!pr || !pr->prog) return;
    bind_rt(c.rt);
    glViewport(c.vp[0], c.vp[1], c.vp[2], c.vp[3]);
    glScissor(c.sc[0], c.sc[1], c.sc[2], c.sc[3]);
    glUseProgram(pr->prog);
    glUniform1i(pr->u_tex0, 0);
    glUniform1i(pr->u_tex1, 1);
    float t0[4] = {c.tex[0].scale[0], c.tex[0].scale[1], c.tex[0].offset[0], c.tex[0].offset[1]};
    float t1[4] = {c.tex[1].scale[0], c.tex[1].scale[1], c.tex[1].offset[0], c.tex[1].offset[1]};
    glUniform4fv(pr->u_t0, 1, t0);
    glUniform4fv(pr->u_t1, 1, t1);
    glUniform4fv(pr->u_prim, 1, c.prim);
    glUniform4fv(pr->u_env, 1, c.env);
    glUniform4fv(pr->u_fog, 1, c.fog);
    glUniform4fv(pr->u_blend, 1, c.blend);
    glUniform4fv(pr->u_fill, 1, c.fillc);
    glUniform4fv(pr->u_misc, 1, c.misc);
    if (c.pipe.tex & 1) apply_tex(0, c.tex[0]);
    if (c.pipe.tex & 2) apply_tex(1, c.tex[1]);
    glActiveTexture(GL_TEXTURE0);

    static const bool dbg_nodepth = std::getenv("CONKER_DBG_NODEPTH") != nullptr, dbg_nocull = std::getenv("CONKER_DBG_NOCULL") != nullptr;
    if (c.depth_test && !dbg_nodepth) { glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); } else glDisable(GL_DEPTH_TEST);
    glDepthMask(c.depth_write ? GL_TRUE : GL_FALSE);
    if (c.decal) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(-2.0f, -2.0f); } else glDisable(GL_POLYGON_OFFSET_FILL);
    if (c.cull && !dbg_nocull) {
        glEnable(GL_CULL_FACE);
        glFrontFace(GL_CCW);
        glCullFace(c.cull == 3 ? GL_FRONT_AND_BACK : (c.cull & 1) ? GL_FRONT : GL_BACK);
    } else glDisable(GL_CULL_FACE);
    if (c.pipe.blend) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); } else glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // stream vertices and indices into the ring buffers
    size_t vb = (size_t)nv * sizeof(Vtx), ib = (size_t)ni * 2;
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ibo);
    if (g_vbo_off + vb > VBO_SIZE) { glBufferData(GL_ARRAY_BUFFER, VBO_SIZE, nullptr, GL_STREAM_DRAW); g_vbo_off = 0; }
    if (g_ibo_off + ib > IBO_SIZE) { glBufferData(GL_ELEMENT_ARRAY_BUFFER, IBO_SIZE, nullptr, GL_STREAM_DRAW); g_ibo_off = 0; }
    glBufferSubData(GL_ARRAY_BUFFER, g_vbo_off, vb, v);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, g_ibo_off, ib, idx);
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)(g_vbo_off + 0));
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)(g_vbo_off + 16));
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vtx), (const void*)(g_vbo_off + 24));
    glDrawElements(GL_TRIANGLES, ni, GL_UNSIGNED_SHORT, (const void*)g_ibo_off);
    g_vbo_off += (vb + 31) & ~(size_t)31;
    g_ibo_off += (ib + 3) & ~(size_t)3;
    g_stats.draws++;
    g_stats.tris += ni / 3;
}

static void blit_quad(float u0, float v0, float u1, float v1, int vx, int vy, int vw, int vh, uint32_t tex, bool linear) {
    glUseProgram(g_blit.prog);
    glUniform1i(g_blit.u_tex0, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    GLint f = linear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(vx, vy, vw, vh);
    glScissor(vx, vy, vw, vh);
    Vtx q[4] = {};
    float pos[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    float uv[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
    for (int i = 0; i < 4; i++) { q[i].x = pos[i][0]; q[i].y = pos[i][1]; q[i].z = 0; q[i].w = 1; q[i].s = uv[i][0]; q[i].t = uv[i][1]; }
    uint16_t id[6] = {0, 1, 2, 0, 2, 3};
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ibo);
    if (g_vbo_off + sizeof(q) > VBO_SIZE) { glBufferData(GL_ARRAY_BUFFER, VBO_SIZE, nullptr, GL_STREAM_DRAW); g_vbo_off = 0; }
    if (g_ibo_off + sizeof(id) > IBO_SIZE) { glBufferData(GL_ELEMENT_ARRAY_BUFFER, IBO_SIZE, nullptr, GL_STREAM_DRAW); g_ibo_off = 0; }
    glBufferSubData(GL_ARRAY_BUFFER, g_vbo_off, sizeof(q), q);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, g_ibo_off, sizeof(id), id);
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)(g_vbo_off + 0));
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)(g_vbo_off + 16));
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vtx), (const void*)(g_vbo_off + 24));
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void*)g_ibo_off);
    g_vbo_off += (sizeof(q) + 31) & ~(size_t)31;
    g_ibo_off += (sizeof(id) + 3) & ~(size_t)3;
}

void rt_copy(int dst, int src) {
    bind_rt(dst);
    blit_quad(0, 0, 1, 1, 0, 0, g_rts[dst].w, g_rts[dst].h, g_rts[src].tex, true);
}

void present(int rt, float u0, float v0, float u1, float v1) {
    bind_rt(-1);
    SDL_GL_GetDrawableSize(g_window, &g_win_w, &g_win_h);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, g_win_w, g_win_h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    // 4:3 picture, centred, as large as fits
    int w = g_win_w, h = g_win_w * 3 / 4;
    if (h > g_win_h) { h = g_win_h; w = g_win_h * 4 / 3; }
    int x = (g_win_w - w) / 2, y = (g_win_h - h) / 2;
    g_pic_x = x; g_pic_y = y; g_pic_w = w; g_pic_h = h;
    const RT& r = g_rts[rt];
    bool up = (w > r.w || h > r.h);
    blit_quad(u0, v0, u1, v1, x, y, w, h, r.tex, !(g_nearest_present && up));
}

void present_black() {
    bind_rt(-1);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
}

void present_texture16(const uint16_t* px, int w, int h) {
    if (!g_raw_tex) glGenTextures(1, &g_raw_tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_raw_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, px);
    bind_rt(-1);
    SDL_GL_GetDrawableSize(g_window, &g_win_w, &g_win_h);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, g_win_w, g_win_h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    int ww = g_win_w, hh = g_win_w * 3 / 4;
    if (hh > g_win_h) { hh = g_win_h; ww = g_win_h * 4 / 3; }
    blit_quad(0, 1, 1, 0, (g_win_w - ww) / 2, (g_win_h - hh) / 2, ww, hh, g_raw_tex, true);
}

void swap() {
    SDL_GL_SwapWindow(g_window);
}

bool screenshot_rgba(int rt, std::vector<uint8_t>& out, int* w, int* h) {
    int ww, hh;
    if (rt >= 0) { bind_rt(rt); ww = g_rts[rt].w; hh = g_rts[rt].h; }
    else { bind_rt(-1); SDL_GL_GetDrawableSize(g_window, &ww, &hh); }
    int x0 = 0, y0 = 0;
    if (rt < 0 && g_pic_w > 0) { x0 = g_pic_x; y0 = g_pic_y; ww = g_pic_w; hh = g_pic_h; }   // the picture, without the black bars
    out.resize((size_t)ww * hh * 4);
    glReadPixels(x0, y0, ww, hh, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    *w = ww; *h = hh;
    return true;
}

void set_default_framebuffer() { bind_rt(-1); }

}  // namespace gfx
