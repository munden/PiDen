/* piden_scale_gles2.c - see piden_scale_gles2.h. Logic ported from SM64pi's pi/controller_pg.c (render scale)
 * and GoldenPi's gfx_opengl.cpp (end_scene), which both ran on a real Pi. GLES 2.0 core only. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__has_include)
#  if __has_include(<SDL2/SDL_opengles2.h>)
#    include <SDL2/SDL.h>
#    include <SDL2/SDL_opengles2.h>
#  else
#    include <SDL.h>
#    include <SDL_opengles2.h>
#  endif
#else
#  include <SDL.h>
#  include <SDL_opengles2.h>
#endif

#include "piden_bridge.h"
#include "piden_scale_gles2.h"

#define DEPTH24_OES 0x81A6        /* GL_DEPTH_COMPONENT24_OES */
#define MAX_ATTRIBS 16

static struct {
    int state;                    /* 0 not tried, 1 target in use, -1 native */
    int w, h;                     /* render size */
    int win_w, win_h;
    GLuint fbo, tex, depth, prog, vbo;
} S;

static GLuint make_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { glDeleteShader(sh); return 0; }
    return sh;
}

static void drawable_size(int *w, int *h) {
    SDL_Window *win = SDL_GL_GetCurrentWindow();
    *w = *h = 0;
    if (win) SDL_GL_GetDrawableSize(win, w, h);
}

bool pdb_scale_init(int win_w, int win_h) {
    if (S.state != 0) return S.state == 1;
    S.state = -1;
    int w = 0, h = 0;
    bool nearest = false;
    if (!pdb_render_size(win_w, win_h, &w, &h, &nearest)) return false;
    GLint filter = nearest ? GL_NEAREST : GL_LINEAR;
    GLint old_tex = 0, old_fbo = 0, old_rb = 0, old_vbo = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_tex);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &old_fbo);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &old_rb);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &old_vbo);

    glGenTextures(1, &S.tex);
    glBindTexture(GL_TEXTURE_2D, S.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    GLenum depth_fmt = GL_DEPTH_COMPONENT16;
    if (ext && strstr(ext, "GL_OES_depth24")) depth_fmt = DEPTH24_OES;   /* as deep as the screen's */
    glGenRenderbuffers(1, &S.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, S.depth);
    glRenderbufferStorage(GL_RENDERBUFFER, depth_fmt, w, h);
    glGenFramebuffers(1, &S.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, S.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, S.tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, S.depth);
    bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

    GLuint vs = make_shader(GL_VERTEX_SHADER,
        "attribute vec2 p; varying vec2 uv; void main() { uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }");
    GLuint fs = make_shader(GL_FRAGMENT_SHADER,
        "precision mediump float;\n"
        "varying vec2 uv; uniform sampler2D t; void main() { gl_FragColor = vec4(texture2D(t, uv).rgb, 1.0); }");
    if (ok && vs && fs) {
        S.prog = glCreateProgram();
        glAttachShader(S.prog, vs);
        glAttachShader(S.prog, fs);
        glBindAttribLocation(S.prog, 0, "p");
        glLinkProgram(S.prog);
        GLint linked = 0;
        glGetProgramiv(S.prog, GL_LINK_STATUS, &linked);
        ok = linked != 0;
    } else ok = false;
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (ok) {
        static const float tri[6] = { -1, -1, 3, -1, -1, 3 };          /* one triangle that covers the screen */
        glGenBuffers(1, &S.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, S.vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)old_vbo);
    }
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_tex);
    glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)old_rb);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)old_fbo);
    if (!ok) {
        fprintf(stderr, "piden: render target not available on this GPU; drawing at %dx%d\n", win_w, win_h);
        pdb_scale_shutdown();
        S.state = -1;
        return false;
    }
    S.w = w; S.h = h; S.win_w = win_w; S.win_h = win_h; S.state = 1;
    fprintf(stderr, "piden: drawing at %dx%d, scaled up to the %dx%d screen (%s, %s depth)\n", w, h, win_w, win_h,
            nearest ? "nearest" : "smooth", depth_fmt == DEPTH24_OES ? "24-bit" : "16-bit");
    return true;
}

static void lazy_init(void) {
    if (S.state != 0) return;
    int w, h;
    drawable_size(&w, &h);
    if (w < 16 || h < 16) return;                                       /* no context yet: try again next time */
    pdb_scale_init(w, h);
}

bool pdb_scale_active(void) { return S.state == 1; }

void pdb_scale_size(int *w, int *h) {
    lazy_init();
    if (S.state == 1) { if (w) *w = S.w; if (h) *h = S.h; return; }
    int dw, dh;
    drawable_size(&dw, &dh);
    if (w) *w = dw;
    if (h) *h = dh;
}

void pdb_scale_begin(void) {
    lazy_init();
    if (S.state != 1) return;
    glBindFramebuffer(GL_FRAMEBUFFER, S.fbo);
    glViewport(0, 0, S.w, S.h);
}

void pdb_scale_end(int screen_w, int screen_h) {
    lazy_init();
    /* 1. the web remote's picture, from what was just drawn (before scale-up) */
    int want = pdb_frame_wanted();
    if (want) {
        static uint8_t *px;
        static size_t cap;
        int w = S.state == 1 ? S.w : screen_w, h = S.state == 1 ? S.h : screen_h;
        size_t need = (size_t)w * (size_t)h * 4;
        if (w >= 16 && h >= 16 && need <= (size_t)8192 * 8192 * 4) {
            if (cap < need) { free(px); px = (uint8_t *)malloc(need); cap = px ? need : 0; }
            if (px) {
                GLint pack = 4, fb = 0;
                glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
                if (S.state == 1) glBindFramebuffer(GL_FRAMEBUFFER, S.fbo);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);        /* bottom row first */
                glPixelStorei(GL_PACK_ALIGNMENT, pack);
                glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fb);
                if (glGetError() == GL_NO_ERROR) pdb_frame_put_rgba(px, w, h, true);
            }
        }
    }
    if (S.state != 1) return;

    /* 2. scale up to the default framebuffer, leaving the game's GL state as it was */
    GLint prog = 0, vbo = 0, act = 0, tex = 0, vp[4], a_en = 0, a_size = 4, a_stride = 0, a_type = GL_FLOAT, a_norm = 0, a_buf = 0;
    void *a_ptr = NULL;
    GLint en[MAX_ATTRIBS] = { 0 }, nattr = 8;
    GLboolean cmask[4];
    GLfloat cc[4];
    GLboolean scis = glIsEnabled(GL_SCISSOR_TEST), depth = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND),
              cull = glIsEnabled(GL_CULL_FACE), sten = glIsEnabled(GL_STENCIL_TEST);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &nattr);
    if (nattr > MAX_ATTRIBS) nattr = MAX_ATTRIBS;
    if (nattr < 1) nattr = 1;
    glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &a_en);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &a_size);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &a_stride);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &a_type);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &a_norm);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &a_buf);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &a_ptr);
    for (int i = 1; i < nattr; i++) {
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en[i]);
        if (en[i]) glDisableVertexAttribArray((GLuint)i);
    }
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    int x, y, fw, fh;
    pdb_fit_rect(S.w, S.h, screen_w, screen_h, &x, &y, &fw, &fh);
    if (fw < screen_w || fh < screen_h) {
        glViewport(0, 0, screen_w, screen_h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);                                  /* the bars */
    }
    glViewport(x, y, fw, fh);
    glUseProgram(S.prog);
    glBindTexture(GL_TEXTURE_2D, S.tex);
    glBindBuffer(GL_ARRAY_BUFFER, S.vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)a_buf);
    if (a_buf || a_ptr) glVertexAttribPointer(0, a_size, (GLenum)a_type, (GLboolean)a_norm, a_stride, a_ptr);
    if (!a_en) glDisableVertexAttribArray(0);
    for (int i = 1; i < nattr; i++) if (en[i]) glEnableVertexAttribArray((GLuint)i);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)vbo);
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex);
    glActiveTexture((GLenum)act);
    glUseProgram((GLuint)prog);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);
    glClearColor(cc[0], cc[1], cc[2], cc[3]);
    if (scis) glEnable(GL_SCISSOR_TEST);
    if (depth) glEnable(GL_DEPTH_TEST);
    if (blend) glEnable(GL_BLEND);
    if (cull) glEnable(GL_CULL_FACE);
    if (sten) glEnable(GL_STENCIL_TEST);
}

void pdb_scale_shutdown(void) {
    if (S.fbo) glDeleteFramebuffers(1, &S.fbo);
    if (S.depth) glDeleteRenderbuffers(1, &S.depth);
    if (S.tex) glDeleteTextures(1, &S.tex);
    if (S.prog) glDeleteProgram(S.prog);
    if (S.vbo) glDeleteBuffers(1, &S.vbo);
    memset(&S, 0, sizeof S);
}
