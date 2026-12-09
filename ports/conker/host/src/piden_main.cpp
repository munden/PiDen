// PiDen build of Conker's Bad Fur Day: program entry. A trimmed host/src/main.cpp of CBFD-Recompiled (MIT): the
// same game registration and runtime configuration, minus RT64, the launcher and the other platforms' code.
// Environment (PiDen's contract): PIDEN_ROM / PGR_ROM (the ROM), PIDEN_GAME_DIR / PGR_SAVE_DIR (data and saves),
// PIDEN_RES / PG_RENDER_RES, PIDEN_FILTER / PG_RENDER_FILTER (render size), PIDEN_HOME (where bridge/ lives).
#include <atomic>
#include <chrono>
#include <csignal>
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <execinfo.h>
#include <unistd.h>

#include <SDL.h>

#include "recomp.h"
#include "librecomp/game.hpp"
#include "librecomp/rsp.hpp"
#include "ultramodern/ultramodern.hpp"

#include "conker.hpp"
#include "piden_host.h"
#if defined(CONKER_HAVE_BRIDGE)
#include "piden_bridge.h"
#endif

namespace piden { void init_config(); }

extern "C" void recomp_entrypoint(uint8_t* rdram, recomp_context* ctx);
RspExitReason conker_audio_ucode(uint8_t* rdram, uint32_t ucode_addr);

static uint8_t* crash_rdram = nullptr;

namespace {
    const std::u8string game_id = u8"conker.n64.us.1.0";

    void crash_handler(int sig, siginfo_t* info, void*) {
        char buf[160];
        int n = std::snprintf(buf, sizeof(buf), "[host] signal %d at address %p (n64 0x%08X)\n", sig, info->si_addr,
            crash_rdram ? (uint32_t)((uint8_t*)info->si_addr - crash_rdram + 0x80000000u) : 0u);
        if (write(STDERR_FILENO, buf, n) < 0) {}
        void* frames[48];
        int count = backtrace(frames, 48);
        backtrace_symbols_fd(frames, count, STDERR_FILENO);
        _exit(128 + sig);
    }

    void term_handler(int) { piden::request_quit(); }

    void install_handlers() {
        struct sigaction sa{};
        sa.sa_sigaction = crash_handler;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &sa, nullptr);
        sigaction(SIGBUS, &sa, nullptr);
        struct sigaction st{};
        st.sa_handler = term_handler;
        sigaction(SIGTERM, &st, nullptr);
        sigaction(SIGINT, &st, nullptr);
        sigaction(SIGHUP, &st, nullptr);
    }

    void set_fr_mode(recomp_context* ctx) {
        constexpr uint32_t STATUS_FR = 0x04000000;
        cop0_status_write(ctx, ctx->status_reg | STATUS_FR);
    }
    void on_thread_create(uint8_t*, recomp_context* ctx) { set_fr_mode(ctx); }

    void on_init(uint8_t* rdram, recomp_context* ctx) {
        crash_rdram = rdram;
        set_fr_mode(ctx);
        conker::register_tlb_mapped_code();
        conker::map_tlb_code_pages(rdram);
        constexpr int32_t osCicId = 0x80000310;
        MEM_W(osCicId, 0) = 6105;
        constexpr int32_t osRunningThread = 0x8002BE00;
        ultramodern::set_running_thread_variable(osRunningThread);
    }

    RspUcodeFunc* get_rsp_microcode(const OSTask* task) {
        if (task->t.type == M_AUDTASK) return conker_audio_ucode;
        std::fprintf(stderr, "[host] no RSP microcode for task type %u\n", (unsigned)task->t.type);
        return nullptr;
    }

    void message_box(const char* msg) { std::fprintf(stderr, "[host] %s\n", msg); }

    const char* env2(const char* a, const char* b) {
        const char* v = std::getenv(a);
        if (v && *v) return v;
        v = std::getenv(b);
        return (v && *v) ? v : nullptr;
    }
}

ultramodern::input::connected_device_info_t conker::get_connected_device_info(int controller_num) {
    if (controller_num == 0) return { ultramodern::input::Device::Controller, ultramodern::input::Pak::RumblePak };
#if defined(CONKER_HAVE_BRIDGE)
    if (controller_num > 0 && controller_num < PDB_MAX_PLAYERS && controller_num < pdb_num_players())
        return { ultramodern::input::Device::Controller, ultramodern::input::Pak::RumblePak };
#endif
    return { ultramodern::input::Device::None, ultramodern::input::Pak::None };
}

void conker::return_to_launcher() { ultramodern::quit(); }
bool conker::start_game_directly() { return true; }

const char* conker::rom_error_text(recomp::RomValidationError error) {
    switch (error) {
        case recomp::RomValidationError::FailedToOpen: return "The file couldn't be opened.";
        case recomp::RomValidationError::NotARom: return "The file isn't an N64 ROM.";
        case recomp::RomValidationError::IncorrectRom: return "This isn't the US version of Conker's Bad Fur Day, the only one supported.";
        case recomp::RomValidationError::IncorrectVersion: return "This is Conker's Bad Fur Day, but not the US version.";
        default: return "The ROM couldn't be loaded.";
    }
}

std::unique_ptr<ultramodern::renderer::RendererContext> conker::create_null_renderer(uint8_t* rdram,
    ultramodern::renderer::WindowHandle window, bool dev) {
    return piden::create_renderer(rdram, window, dev);
}


// PiDen's mods.ini switches the bundled mods (.nrm files built by build.sh, installed in <game dir>/mods/) through
// CONKER_MOD_SKIP_INTRO / CONKER_MOD_SKIP_CUTSCENES / CONKER_MOD_CHEATS = 1 or 0. When any of them is set, the list of
// enabled mods (mods.json in the config dir, the file upstream's launcher keeps) is written from them.
static void write_mods_json() {
    static const struct { const char* env; const char* id; } mods[] = {
        {"CONKER_MOD_SKIP_INTRO", "conker_skip_intro"},
        {"CONKER_MOD_SKIP_CUTSCENES", "conker_skip_any_cutscene"},
        {"CONKER_MOD_CHEATS", "conker_cheats"},
    };
    bool any = false;
    std::string list, order;
    for (const auto& m : mods) {
        // listed in mod_order = "known": the runtime enables a mod it has not seen before on its own
        if (!order.empty()) order += ",";
        order += std::string("\"") + m.id + "\"";
    }
    for (const auto& m : mods) {
        const char* v = std::getenv(m.env);
        if (!v) continue;
        any = true;
        if (std::strcmp(v, "1") == 0) {
            if (!list.empty()) list += ",";
            list += std::string("\"") + m.id + "\"";
        }
    }
    if (!any) return;
    std::ofstream f(recomp::get_config_path() / "mods.json", std::ios::trunc);
    f << "{\"enabled_mods\":[" << list << "],\"latest_game_mode\":\"\",\"mod_order\":[" << order << "]}\n";
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    install_handlers();
    std::set_terminate([] { piden::emergency_exit("fatal: unhandled exception or thread destroyed while joinable", 70); });

    std::filesystem::path rom_path, data_dir;
    int seconds = 0;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--rom") && i + 1 < argc) rom_path = argv[++i];
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--data") && i + 1 < argc) data_dir = std::filesystem::absolute(argv[++i]);
        else if (!std::strcmp(argv[i], "--stats")) piden::opts.show_stats = true;
        else if (argv[i][0] != '-' && rom_path.empty()) rom_path = argv[i];
    }
    if (rom_path.empty()) { if (const char* r = env2("PIDEN_ROM", "PGR_ROM")) rom_path = r; }
    if (data_dir.empty()) {
        if (const char* d = std::getenv("PIDEN_GAME_DIR")) { if (*d) data_dir = d; }
        if (data_dir.empty()) { if (const char* d = std::getenv("PGR_SAVE_DIR")) { if (*d) data_dir = d; } }
        if (data_dir.empty()) data_dir = std::filesystem::absolute("conker_data");
    }
    if (std::getenv("CONKER_STATS")) piden::opts.show_stats = true;
    if (const char* s = std::getenv("CONKER_SHOT_EVERY")) piden::opts.screenshot_every = std::atoi(s);
    if (const char* s = std::getenv("CONKER_SHOT_DIR")) piden::opts.shot_dir = s;

    // The runtime copies a ROM into its data folder unless told not to: never do that here.
    setenv("RECOMP_ROM_IN_PLACE", "1", 0);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO) != 0)
        std::fprintf(stderr, "[host] SDL_Init: %s\n", SDL_GetError());
#if defined(CONKER_HAVE_BRIDGE)
    pdb_init("conker");
    {
        SDL_DisplayMode dm{};
        int sw = 640, sh = 480;
        if (SDL_GetDesktopDisplayMode(0, &dm) == 0) { sw = dm.w; sh = dm.h; }
        int rw = 0, rh = 0; bool nearest = false;
        if (pdb_render_size(sw, sh, &rw, &rh, &nearest)) { piden::opts.frame_w = rw; piden::opts.frame_h = rh; piden::opts.nearest = nearest; }
        else {
            // unset: native. A bare "nearest" filter still applies.
            const char* f = env2("PIDEN_FILTER", "PG_RENDER_FILTER");
            piden::opts.nearest = f && !std::strcmp(f, "nearest");
        }
    }
#else
    if (const char* r = env2("PIDEN_RES", "PG_RENDER_RES")) {
        int w = 0, h = 0;
        if (std::sscanf(r, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { piden::opts.frame_w = w; piden::opts.frame_h = h; }
    }
    if (const char* f = env2("PIDEN_FILTER", "PG_RENDER_FILTER")) piden::opts.nearest = !std::strcmp(f, "nearest");
#endif

    recomp::register_config_path(data_dir);
    std::filesystem::create_directories(recomp::get_config_path());
    write_mods_json();
    piden::init_config();

    recomp::GameEntry game{};
    game.rom_hash = conker::roms::us_rom_hash;
    game.accept_rom = conker::roms::accept;
    game.internal_name = "CONKER BFD";
    game.display_name = "Conker's Bad Fur Day";
    game.game_id = game_id;
    game.mod_game_id = "conker";
    game.save_type = recomp::SaveType::Eep16k;
    game.is_enabled = true;
    game.has_compressed_code = true;
    game.decompression_routine = conker::decompress_rom;
    game.entrypoint_address = (gpr)(int32_t)0x80001000u;
    game.entrypoint = recomp_entrypoint;
    game.on_init_callback = on_init;
    game.thread_create_callback = on_thread_create;
    recomp::register_game(game);
    conker::register_overlays();
    conker::register_mod_exports();

    if (rom_path.empty()) {
        std::fprintf(stderr, "[host] no ROM: set PIDEN_ROM (or PGR_ROM) or pass --rom <US .z64>\n");
        return EXIT_FAILURE;
    }
    recomp::RomValidationError result = recomp::select_rom(rom_path, game_id);
    if (result != recomp::RomValidationError::Good) {
        std::fprintf(stderr, "[host] %s: %s\n", rom_path.string().c_str(), conker::rom_error_text(result));
        return EXIT_FAILURE;
    }

    std::vector<char*> runtime_argv{ argv[0], (char*)"--game", (char*)"conker" };
    recomp::Configuration cfg{};
    cfg.argc = (int)runtime_argv.size();
    cfg.argv = runtime_argv.data();
    cfg.project_version = recomp::Version{ 0, 1, 7 };
    cfg.rsp_callbacks.get_rsp_microcode = get_rsp_microcode;
    cfg.audio_callbacks = { piden::audio_queue, piden::audio_frames_remaining, piden::audio_set_frequency };
    cfg.renderer_callbacks.create_render_context = piden::create_renderer;
    cfg.input_callbacks = { piden::poll_input, piden::get_input, piden::set_rumble, conker::get_connected_device_info };
    cfg.gfx_callbacks = { piden::create_gfx, piden::create_window, piden::update_gfx };
    cfg.audio_callbacks = conker::audio_clock::wrap(cfg.audio_callbacks);
    cfg.events_callbacks = { piden::vi_callback, nullptr };
    cfg.error_handling_callbacks = { message_box };

    std::thread timer;
    if (seconds > 0) {
        timer = std::thread([seconds] {
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            std::printf("[host] %d seconds elapsed; quitting\n", seconds);
            piden::request_quit();
        });
    }

    recomp::start(cfg);

    if (timer.joinable()) timer.join();
#if defined(CONKER_HAVE_BRIDGE)
    pdb_shutdown();
#endif
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(EXIT_SUCCESS);
}
