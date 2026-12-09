// PiDen build: the settings that upstream's launcher shows as tabs (RecompFrontend, not built here) are plain
// recomp::config::Config objects, made at start, loaded from <config dir>/<id>.json (the file upstream writes)
// and overridable from the environment (see apply_env). Also the no-op stand-ins for the parts of the host that
// only exist with RT64 and the launcher (aiming and mouse camera, achievements, save states, texture packs).
//
// Same licence as the upstream host (MIT); see ports/conker/README.md.

#include <cstdio>
#include <cstdlib>
#include <strings.h>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "recomp.h"
#include "librecomp/config.hpp"
#include "librecomp/game.hpp"
#include "recompui/config.h"
#include "recompinput/input_state.h"
#include "conker.hpp"

SDL_Window* window = nullptr; // widescreen.cpp: no window it could widen the view for: the game stays 4:3

namespace {
    std::map<std::string, std::unique_ptr<recomp::config::Config>>& registry() {
        static std::map<std::string, std::unique_ptr<recomp::config::Config>> r;
        return r;
    }
    recomp::config::Config& make(const char* name, const char* id) {
        auto& slot = registry()[id];
        slot = std::make_unique<recomp::config::Config>(name, id, false);
        return *slot;
    }
    enum class ConkerDetail : uint32_t { AlwaysHighest, Original };
    const std::string conker_detail_id = "conker_detail";
}

namespace {
    // CONKER_OPT_<OPTION ID IN CAPITALS>=<choice> sets an enum option for this run (not written to the .json), which is
    // how PiDen's mods.ini switches them: CONKER_OPT_CONKER_DETAIL=AlwaysHighest, CONKER_OPT_REMEMBER_CHEAT_CODES=On,
    // CONKER_OPT_MP_CHARACTERS=12 (Original, 12 or 16). The numbers are the enum values of the upstream options.
    void apply_env() {
        struct Opt { const char* env; const char* id; std::vector<std::pair<const char*, uint32_t>> choices; };
        const Opt opts[] = {
            {"CONKER_OPT_CONKER_DETAIL", "conker_detail", {{"AlwaysHighest", 0}, {"Original", 1}}},
            {"CONKER_OPT_REMEMBER_CHEAT_CODES", "remember_cheat_codes", {{"Off", 0}, {"On", 1}}},
            {"CONKER_OPT_MP_CHARACTERS", "mp_characters", {{"Original", 0}, {"12", 1}, {"16", 2}}},
        };
        for (const Opt& o : opts) {
            const char* v = std::getenv(o.env);
            if (v == nullptr || !*v) continue;
            recomp::config::Config* c = recompui::config::find_option_config(o.id);
            if (c == nullptr) continue;
            bool found = false;
            for (auto& ch : o.choices) {
                if (strcasecmp(ch.first, v) == 0) { c->set_option_value(o.id, ch.second); found = true; }
            }
            if (!found) fprintf(stderr, "[config] %s=%s: not a choice of %s\n", o.env, v, o.id);
        }
    }
}

namespace piden {
    // Called once after recomp::register_config_path().
    void init_config() {
        recomp::config::Config& general = make("General", "general");
        conker::more_bots::add_options(general);
        conker::cheat_codes::add_options(general);

        recomp::config::Config& graphics = make("Graphics", "graphics");
        static const std::vector<recomp::config::ConfigOptionEnumOption> detail_choices = {
            {ConkerDetail::AlwaysHighest, "AlwaysHighest", "Always Highest"},
            {ConkerDetail::Original, "Original", "Original"},
        };
        graphics.add_enum_option(conker_detail_id, "Conker's Detail", "Keep Conker on his most detailed model.",
            detail_choices, ConkerDetail::Original);

        recomp::config::Config& sound = make("Sound", "sound");
        conker::sound_volumes::add_options(sound);

        for (auto& entry : registry()) {
            entry.second->load_config();
        }
        apply_env();
    }
}

namespace recompui::config {
    recomp::config::Config& get_config(const std::string& id) { return *registry().at(id); }
    recomp::config::Config* find_option_config(const std::string& option_id) {
        for (auto& entry : registry()) {
            if (entry.second->has_option(option_id)) {
                return entry.second.get();
            }
        }
        return nullptr;
    }
    recomp::config::Config& get_general_config() { return get_config(general::id); }
    recomp::config::Config& get_graphics_config() { return get_config(graphics::id); }
    recomp::config::Config& get_sound_config() { return get_config(sound::id); }
    double sound::get_main_volume() { return 100.0; }
}

namespace recompinput {
    void get_mouse_deltas(float* x, float* y) { *x = 0.0f; *y = 0.0f; }
    void get_gyro_deltas(int, float* x, float* y) { *x = 0.0f; *y = 0.0f; }
}

bool conker::model_detail::always_highest() {
    auto it = registry().find("graphics");
    if (it == registry().end()) return false;
    return std::get<uint32_t>(it->second->get_option_value(conker_detail_id)) == (uint32_t)ConkerDetail::AlwaysHighest;
}

void conker::save_states::wait_for_writes() {}

// ---- RT64-build-only parts of the host, as no-ops (the game then does what it did on the N64) ----
bool conker::look_aim::leaping_now() { return false; }
void conker::look_aim::leap_frame(uint8_t*) {}
std::vector<uint32_t> conker::look_aim::state() { return {}; }
void conker::look_aim::set_state(const std::vector<uint32_t>&) {}

#define NOOP_HOOK(name) extern "C" void name(uint8_t*, recomp_context*) {}
NOOP_HOOK(conker_look_view)
NOOP_HOOK(conker_aim_lock_on)
NOOP_HOOK(conker_scope_zoom)
NOOP_HOOK(conker_scope_walk)
NOOP_HOOK(conker_shotgun_laser)
NOOP_HOOK(conker_shotgun_laser_walk)
NOOP_HOOK(conker_stat_change)
NOOP_HOOK(conker_match_decided)
