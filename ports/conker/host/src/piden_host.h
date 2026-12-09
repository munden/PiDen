// PiDen build of Conker: what piden_main.cpp, piden_host.cpp (window, audio, input, quit) and gles2_renderer.cpp
// share. Written for this port; MIT like the upstream host.
#pragma once
#include <cstdint>
#include <memory>
#include "ultramodern/ultramodern.hpp"

struct SDL_Window;

namespace piden {
    struct Opts {
        int  frame_w = 0, frame_h = 0;   // off-screen size of the 4:3 game picture (0: decided from the screen)
        bool nearest = false;            // hard pixels when scaled up
        bool show_stats = false;
        int  screenshot_every = 0;       // CONKER_SHOT_EVERY=n: write shot_NNN.bmp every n presented frames
        std::string shot_dir;
    };
    extern Opts opts;
    extern SDL_Window* g_window;

    // piden_host.cpp
    ultramodern::renderer::WindowHandle create_window(void*);
    void* create_gfx();
    void update_gfx(void*);
    void poll_input();
    bool get_input(int, uint16_t*, float*, float*);
    void set_rumble(int, bool);
    void audio_queue(int16_t* samples, size_t count);
    size_t audio_frames_remaining();
    void audio_set_frequency(uint32_t hz);
    void vi_callback();
    void request_quit();            // from SIGTERM/q: asks the game to leave through ultramodern::quit()
    bool quit_requested();
    [[noreturn]] void emergency_exit(const char* reason, int code);   // flush, one line on stderr, _Exit(code)
    void write_preview(const uint8_t* rgba_bottom_up, int w, int h);   // frame.bmp for the web remote
    bool preview_wanted();

    // gles2_renderer.cpp
    std::unique_ptr<ultramodern::renderer::RendererContext> create_renderer(uint8_t* rdram,
        ultramodern::renderer::WindowHandle window, bool developer_mode);
}
