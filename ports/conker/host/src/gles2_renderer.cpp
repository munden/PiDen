// ultramodern::renderer::RendererContext of the PiDen build: runs the graphics tasks' display lists through
// our interpreter (f3d_interp.cpp) and shows, at every vertical interrupt, the framebuffer the VI points at.
// Everything here runs on the runtime's graphics thread, which is also the thread that owns the GL context.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <SDL.h>

#include "ultramodern/ultramodern.hpp"
#include "ultramodern/renderer_context.hpp"
#include "f3d.h"
#include "gfx.h"
#include "piden_host.h"

namespace {
    using Clock = std::chrono::steady_clock;

    class GlesRenderer : public ultramodern::renderer::RendererContext {
    public:
        GlesRenderer(uint8_t* rdram, SDL_Window* win) : rdram_(rdram) {
            setup_result = ultramodern::renderer::SetupResult::GraphicsDeviceNotFound;
            chosen_api = ultramodern::renderer::GraphicsApi::Auto;
            if (!win) return;
            int dw = 0, dh = 0;
            SDL_GL_GetDrawableSize(win, &dw, &dh);
            int fw = piden::opts.frame_w, fh = piden::opts.frame_h;
            if (fw <= 0 || fh <= 0) {   // native: as tall as the window, 4:3
                fh = dh > 0 ? dh : 480;
                fw = fh * 4 / 3;
                if (fw > dw && dw > 0) { fw = dw; fh = dw * 3 / 4; }
            }
            // the game's picture is 4:3: fit it in what was asked for
            if (fw * 3 > fh * 4) fw = fh * 4 / 3;
            else if (fh * 4 > fw * 3) fh = fw * 3 / 4;
            fw &= ~1; fh &= ~1;
            if (!gfx::init(win, fw, fh, dw, dh, piden::opts.nearest)) return;
            { const char* v = std::getenv("CONKER_VSYNC"); SDL_GL_SetSwapInterval(v && v[0] == '0' ? 0 : 1); }
            f3d::Config c;
            c.frame_w = fw; c.frame_h = fh;
            f3d::init(rdram, c);
            std::printf("[gfx] game picture %dx%d in a %dx%d window (%s)\n", fw, fh, dw, dh, piden::opts.nearest ? "nearest" : "linear");
            ok_ = true;
            setup_result = ultramodern::renderer::SetupResult::Success;
            last_report_ = Clock::now();
        }

        bool valid() override { return ok_; }
        bool update_config(const ultramodern::renderer::GraphicsConfig&, const ultramodern::renderer::GraphicsConfig&) override { return true; }
        void enable_instant_present() override {}

        void send_dl(const OSTask* task) override {
            if (!ok_) return;
            f3d::run_task((uint32_t)task->t.data_ptr);
            ++dls_;
            dirty_ = true;
        }
        void send_dummy_workload(uint32_t) override {}

        void update_screen() override {
            if (!ok_) return;
            const auto* vi = ultramodern::renderer::get_vi_regs();
            uint32_t type = vi->VI_STATUS_REG & 3;
            uint32_t origin = vi->VI_ORIGIN_REG & 0xFFFFFF;
            if (type == 0 || origin == 0) { gfx::present_black(); gfx::swap(); return; }
            int w = 0, h = 0;
            int rt = f3d::target_for_origin(origin, &w, &h);
            if (std::getenv("CONKER_TRACE_VI")) {
                static uint32_t last[7];
                uint32_t cur[7] = {vi->VI_STATUS_REG, vi->VI_WIDTH_REG, vi->VI_H_START_REG, vi->VI_V_START_REG, vi->VI_X_SCALE_REG, origin};
                if (std::memcmp(cur, last, sizeof(cur))) { std::memcpy(last, cur, sizeof(cur));
                    std::fprintf(stderr, "[vi] status %08x width %u origin %06x hstart %08x vstart %08x xscale %08x yscale %08x -> rt %d (%dx%d)\n", cur[0], cur[1], origin, cur[2], cur[3], cur[4], vi->VI_Y_SCALE_REG, rt, w, h); }
            }
            if (rt >= 0) { last_rt_ = rt; }
            if (rt >= 0) {
                // the part of the framebuffer the VI scans out: its horizontal and vertical window times the scale
                int hs = (vi->VI_H_START_REG >> 16) & 0x3FF, he = vi->VI_H_START_REG & 0x3FF;
                int vs = (vi->VI_V_START_REG >> 16) & 0x3FF, ve = vi->VI_V_START_REG & 0x3FF;
                float cols = (he - hs) * (float)(vi->VI_X_SCALE_REG & 0xFFF) / 1024.0f;
                float rows = (ve - vs) * (float)(vi->VI_Y_SCALE_REG & 0xFFF) / 2048.0f;
                crop_u_ = (cols >= 16 && cols < w) ? cols / (float)w : 1.0f;
                crop_v_ = (rows >= 16 && rows < h) ? rows / (float)h : 1.0f;
            }
            // The game renders 30 frames a second and the VI runs at 60: swap only when something new can be on screen
            // (a display list ran, or the VI shows another buffer / crop), or when a preview/screenshot is due.
            // On vc4 every swap costs a full-screen pass.
            {
                uint32_t key[4] = {origin, (uint32_t)(crop_u_ * 4096), (uint32_t)(crop_v_ * 4096), (uint32_t)last_rt_};
                bool want_shot = piden::preview_wanted() || (piden::opts.screenshot_every && (frames_ % piden::opts.screenshot_every) == 0);
                if (!dirty_ && !want_shot && have_key_ && !std::memcmp(key, last_key_, sizeof(key))) { ++skipped_; return; }
                std::memcpy(last_key_, key, sizeof(key)); have_key_ = true; dirty_ = false;
            }
            if (last_rt_ >= 0) gfx::present(last_rt_, 0, 1.0f - crop_v_, crop_u_, 1.0f);
            else gfx::present_black();
            if (piden::preview_wanted() || (piden::opts.screenshot_every && (frames_ % piden::opts.screenshot_every) == 0)) {
                std::vector<uint8_t> px; int sw, sh;
                gfx::screenshot_rgba(-1, px, &sw, &sh);
                if (piden::preview_wanted()) piden::write_preview(px.data(), sw, sh);
                if (piden::opts.screenshot_every && (frames_ % piden::opts.screenshot_every) == 0) save_bmp(px, sw, sh);
            }
            gfx::swap();
            f3d::end_frame();
            ++frames_;
            report();
            f3d::reset_frame_stats();
        }

        void shutdown() override {
            if (!ok_) return;
            f3d::shutdown();
            gfx::shutdown();
            ok_ = false;
        }
        uint32_t get_display_framerate() const override { return 60; }
        float get_resolution_scale() const override { return 1.0f; }

    private:
        void report() {
            auto now = Clock::now();
            if (!piden::opts.show_stats) return;
            const auto& st = f3d::frame_stats();
            acc_draws_ += st.draws; acc_tris_ += st.tris; acc_rects_ += st.rects; acc_binds_ += st.tex_binds;
            if (now - last_report_ < std::chrono::seconds(5)) return;
            // CONKER_PEEK=0x800D2144,0x800CC49A: bytes of game memory (N64 addresses) in the stat line, for checking mods
            if (const char* pk = std::getenv("CONKER_PEEK")) {
                std::printf("[peek]");
                for (const char* q = pk; *q;) {
                    char* e; unsigned long a = std::strtoul(q, &e, 0);
                    if (e == q) break;
                    std::printf(" %lx=%u", a, (unsigned)rdram_[(a & 0x1FFFFFF) ^ 3]);
                    q = (*e == ',') ? e + 1 : e;
                }
                std::printf("\n");
            }
            double s = std::chrono::duration<double>(now - last_report_).count();
            std::printf("[gfx] %.1f swaps/s, %.1f dl/s; per present: %.0f draws %.0f tris %.0f rects %.0f tex binds; tex uploads %u (%.1f MB)\n",
                (frames_ - last_frames_) / s, (dls_ - last_dls_) / s,
                acc_draws_ / double(frames_ - last_frames_ + 1), acc_tris_ / double(frames_ - last_frames_ + 1),
                acc_rects_ / double(frames_ - last_frames_ + 1), acc_binds_ / double(frames_ - last_frames_ + 1),
                gfx::stats().tex_uploads, gfx::stats().tex_bytes / 1048576.0);
            last_report_ = now; last_frames_ = frames_; last_dls_ = dls_;
            acc_draws_ = acc_tris_ = acc_rects_ = acc_binds_ = 0;
        }
        void save_bmp(const std::vector<uint8_t>& px, int w, int h) {
            char name[512];
            std::snprintf(name, sizeof(name), "%s/shot_%05llu.bmp", piden::opts.shot_dir.empty() ? "." : piden::opts.shot_dir.c_str(), (unsigned long long)frames_);
            SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
            if (!s) return;
            for (int y = 0; y < h; y++) std::memcpy((uint8_t*)s->pixels + (size_t)y * s->pitch, &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
            SDL_SaveBMP(s, name);
            SDL_FreeSurface(s);
        }
        uint8_t* rdram_ = nullptr;
        bool ok_ = false, dirty_ = true, have_key_ = false;
        uint32_t last_key_[4] = {};
        uint64_t skipped_ = 0;
        int last_rt_ = -1;
        float crop_u_ = 1.0f, crop_v_ = 1.0f;
        uint64_t frames_ = 0, dls_ = 0, last_frames_ = 0, last_dls_ = 0;
        uint64_t acc_draws_ = 0, acc_tris_ = 0, acc_rects_ = 0, acc_binds_ = 0;
        Clock::time_point last_report_;
    };
}

namespace piden {
    std::unique_ptr<ultramodern::renderer::RendererContext> create_renderer(uint8_t* rdram,
        ultramodern::renderer::WindowHandle window, bool) {
        return std::make_unique<GlesRenderer>(rdram, window);
    }
}
