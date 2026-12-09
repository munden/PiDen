// PiDen: stand-in for RecompFrontend's recompui/config.h. There is no UI here: the option tabs are plain
// recomp::config::Config objects (librecomp's, which are UI free) that piden_config.cpp makes, with values
// loaded from <config dir>/<id>.json like upstream does. Only what the host modules call is declared.
#pragma once
#include <string>
#include "librecomp/config.hpp"

namespace recompui {
    namespace config {
        namespace general {
            inline const std::string id = "general";
            namespace options {
                inline const std::string rumble_strength = "rumble_strength";
                inline const std::string gyro_sensitivity = "gyro_sensitivity";
                inline const std::string mouse_sensitivity = "mouse_sensitivity";
                inline const std::string joystick_deadzone = "joystick_deadzone";
                inline const std::string debug_mode = "debug_mode";
            }
        }
        namespace graphics {
            inline const std::string id = "graphics";
            namespace options {
                inline const std::string ar_option = "ar_option";
                inline const std::string res_option = "res_option";
            }
        }
        namespace sound {
            inline const std::string id = "sound";
            namespace options {
                inline const std::string main_volume = "main_volume";
            }
            double get_main_volume();
        }
        recomp::config::Config& get_config(const std::string& id);
        recomp::config::Config* find_option_config(const std::string& option_id);
        recomp::config::Config& get_general_config();
        recomp::config::Config& get_graphics_config();
        recomp::config::Config& get_sound_config();
    }
}
