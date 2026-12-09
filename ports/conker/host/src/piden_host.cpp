// PiDen build of Conker: SDL2 window (OpenGL ES 2.0, windowed or KMSDRM full screen), event pump, the PiDen
// bridge's input and quit handling, sound output through SDL's audio queue. MIT like the upstream host.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include <dlfcn.h>
#include <unistd.h>

#include <SDL.h>

#include "piden_host.h"
#if defined(CONKER_HAVE_BRIDGE)
#include "piden_bridge.h"
#endif

namespace piden {
    Opts opts;
    SDL_Window* g_window = nullptr;

    namespace {
        std::atomic<bool> quit_flag{false};
        std::atomic<bool> quit_sent{false};
        std::atomic<int> preview_req{0};
        std::atomic<uint32_t> vi_count{0};
        std::mutex audio_mutex;
        SDL_AudioDeviceID audio_dev = 0;
        std::atomic<uint32_t> poll_ms{0};
    }

    // Leaving because something outside our control went wrong (the display connection died, an exception nobody
    // caught): ask the game to quit, give the runtime's saving thread (writes within 10 ms of a save) time to finish,
    // say why in one line and exit with a non-zero status. Never abort().
    [[noreturn]] void emergency_exit(const char* reason, int code) {
        static std::atomic<bool> entered{false};
        if (entered.exchange(true)) { for (;;) pause(); }   // a second thread got here too: the first one exits
        std::fprintf(stderr, "[host] %s; leaving\n", reason);
        try { ultramodern::quit(); } catch (...) {}
        usleep(400 * 1000);
        std::fflush(stdout);
        std::fflush(stderr);
        std::_Exit(code);
    }

    // Xlib calls exit() when the X connection breaks, from inside SDL, which ran the static destructors of the runtime
    // with its threads still joinable (std::terminate -> abort). Take that path ourselves, cleanly.
    namespace {
        int x_io_error(void*) { emergency_exit("display connection lost", 1); }
        void install_display_loss_handler() {
            void* x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_NOLOAD);
            if (!x11) return;   // no X (KMSDRM): nothing to lose
            using SetIOErr = void* (*)(int (*)(void*));
            if (auto f = (SetIOErr)dlsym(x11, "XSetIOErrorHandler")) f(x_io_error);
            dlclose(x11);
        }
    }

    void request_quit() { quit_flag = true; }
    bool quit_requested() { return quit_flag.load(); }
    void vi_callback() { ++vi_count; }

    void* create_gfx() { return nullptr; }

    ultramodern::renderer::WindowHandle create_window(void*) {
        if (!SDL_WasInit(SDL_INIT_VIDEO) && SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "[host] SDL video init failed: %s\n", SDL_GetError());
            return nullptr;
        }
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        // Full screen (desktop resolution, no mode switch) unless a window is asked for: PIDEN_WINDOWED=1, or
        // CONKER_WINDOW=WxH (tests). The 4:3 picture is centred with black bars by the present pass.
        int w = 640, h = 480;
        Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN;
        const char* ws = std::getenv("CONKER_WINDOW");
        const char* pw = std::getenv("PIDEN_WINDOWED");
        bool windowed = (pw && pw[0] == '1') || (ws && std::sscanf(ws, "%dx%d", &w, &h) == 2);
        if (!windowed) {
            SDL_DisplayMode dm;
            if (SDL_GetDesktopDisplayMode(0, &dm) == 0) { w = dm.w; h = dm.h; }
            flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
        }
        g_window = SDL_CreateWindow("Conker's Bad Fur Day", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, flags);
        if (!g_window) {
            std::fprintf(stderr, "[host] SDL_CreateWindow failed: %s\n", SDL_GetError());
            return nullptr;
        }
        SDL_ShowCursor(SDL_DISABLE);
        install_display_loss_handler();
        return g_window;
    }

    void update_gfx(void*) {
        // main thread, every millisecond: events, the bridge's remote pipe (every 8 ms), the quit flag
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) quit_flag = true;
#if defined(CONKER_HAVE_BRIDGE)
            pdb_handle_event(&e);
#endif
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F10) quit_flag = true;
        }
        uint32_t now = SDL_GetTicks();
        if (now - poll_ms.load() >= 8) {
            poll_ms = now;
#if defined(CONKER_HAVE_BRIDGE)
            pdb_poll();
            if (pdb_should_quit()) quit_flag = true;
            if (pdb_frame_wanted() > 0) preview_req = 1;
#endif
        }
        if (quit_flag.load() && !quit_sent.exchange(true)) {
            std::printf("[host] quit requested; leaving\n");
            ultramodern::quit();
        }
    }

    // ---- input
    void poll_input() {}
    bool get_input(int controller, uint16_t* buttons, float* x, float* y) {
#if defined(CONKER_HAVE_BRIDGE)
        if (controller < 0 || controller >= PDB_MAX_PLAYERS) return false;
        pdb_pad pad;
        pdb_read(controller, &pad);
        if (!pad.connected && controller != 0) return false;
        *buttons = pad.buttons;
        *x = pad.stick_x / 80.0f;
        *y = pad.stick_y / 80.0f;
        return true;
#else
        (void)controller; (void)buttons; (void)x; (void)y;
        return false;
#endif
    }
    void set_rumble(int controller, bool on) {
#if defined(CONKER_HAVE_BRIDGE)
        pdb_rumble(controller, on ? 0.8f : 0.0f, on ? 200 : 0);
#else
        (void)controller; (void)on;
#endif
    }

    // ---- preview
    bool preview_wanted() { return preview_req.load() != 0; }
    void write_preview(const uint8_t* rgba, int w, int h) {
#if defined(CONKER_HAVE_BRIDGE)
        pdb_frame_put_rgba(rgba, w, h, true);
#else
        (void)rgba; (void)w; (void)h;
#endif
        preview_req = 0;
    }

    // ---- audio (SDL queue; the game paces itself by what is left in it, see upstream audio_output.cpp)
    void audio_set_frequency(uint32_t hz) {
        std::lock_guard<std::mutex> lock{audio_mutex};
        if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            std::fprintf(stderr, "[audio] SDL audio init failed: %s\n", SDL_GetError());
            return;
        }
        if (audio_dev) { SDL_CloseAudioDevice(audio_dev); audio_dev = 0; }
        SDL_AudioSpec want{};
        want.freq = (int)hz;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 512;
        audio_dev = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
        if (!audio_dev) {
            std::fprintf(stderr, "[audio] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
            return;
        }
        SDL_PauseAudioDevice(audio_dev, 0);
        std::printf("[audio] %u Hz stereo S16 (driver %s)\n", hz, SDL_GetCurrentAudioDriver());
    }
    void audio_queue(int16_t* samples, size_t count) {
        std::lock_guard<std::mutex> lock{audio_mutex};
        if (!audio_dev) return;
        // RDRAM words are host-order, so the two halfwords of a stereo frame come out swapped
        static int16_t buf[16384];
        static float volume = -1.0f;
        if (volume < 0) { const char* v = std::getenv("CONKER_VOLUME"); volume = v ? (float)std::atof(v) / 100.0f : 1.0f; }
        while (count) {
            size_t n = count < 16384 ? count : 16384;
            for (size_t i = 0; i + 1 < n; i += 2) {
                buf[i] = (int16_t)(samples[i + 1] * volume);
                buf[i + 1] = (int16_t)(samples[i] * volume);
            }
            SDL_QueueAudio(audio_dev, buf, (Uint32)(n * sizeof(int16_t)));
            samples += n; count -= n;
        }
    }
    size_t audio_frames_remaining() {
        std::lock_guard<std::mutex> lock{audio_mutex};
        if (!audio_dev) return 0;
        // one buffer left out, as upstream does: the game makes its next buffer short whenever 249+ frames are left
        uint32_t queued = SDL_GetQueuedAudioSize(audio_dev) / 4;
        return queued > 736 ? queued - 736 : 0;
    }
}
