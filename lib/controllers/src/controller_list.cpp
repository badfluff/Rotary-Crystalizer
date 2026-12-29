#include "controller_list.hpp"

#include <cstring>

// To add your own controller:
//   1. Put its .cpp file in this folder. The simulator can load the same file.
//   2. Add its class here and in kControllers. The class is the first name in BATHSIM_CONTROLLER().
// Its settings start with the values from its own list, unless kOwnDefaults has others.
const bathsim::ControllerApi* bathsim_controller_FirmwarePID();
const bathsim::ControllerApi* bathsim_controller_BangBang();

using MakeController = const bathsim::ControllerApi* (*)();
static constexpr MakeController kControllers[] = {
    bathsim_controller_FirmwarePID,
    bathsim_controller_BangBang,
};

// Settings in which this bath differs from the simulator's defaults.
struct OwnDefault {
    const char* controller;
    const char* setting;
    double value;
};
static constexpr OwnDefault kOwnDefaults[] = {
    // Kp times the integral's band (3 °C) must be more than the power that holds the target, which
    // is up to 29% at 80 °C. Otherwise the water stops warming before the integral starts.
    {"firmware_pid", "Kp", 0.1},
    {"firmware_pid", "Ki", 0.0001},
    {"firmware_pid", "Kd_rising", 30},
    {"firmware_pid", "Kd_falling", 10},
};

int controller_count() { return sizeof(kControllers) / sizeof(kControllers[0]); }

const bathsim::ControllerApi& controller_at(int i) { return *kControllers[i](); }

const bathsim::ControllerApi* find_controller(const char* name) {
    for (int i = 0; i < controller_count(); ++i) {
        if (std::strcmp(controller_at(i).name, name) == 0) return &controller_at(i);
    }
    return nullptr;
}

double default_setting(const bathsim::ControllerApi& controller, int i) {
    for (const OwnDefault& own : kOwnDefaults) {
        if (std::strcmp(own.controller, controller.name) == 0 &&
            std::strcmp(own.setting, controller.params[i].name) == 0) {
            return own.value;
        }
    }
    return controller.params[i].value;
}
