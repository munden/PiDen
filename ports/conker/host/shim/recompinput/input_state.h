// PiDen: stand-in for RecompFrontend's recompinput/input_state.h. No mouse or gyro on the device.
#pragma once
namespace recompinput {
    void get_mouse_deltas(float* x, float* y);
    void get_gyro_deltas(int controller_num, float* x, float* y);
}
