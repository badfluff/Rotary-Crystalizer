#include "controller_list.hpp"

#include <cstring>

// To add your own controller:
//   1. Put its .cpp file in this folder. The simulator can load the same file.
//   2. Add its class here and in kControllers. The class is the first name in BATHSIM_CONTROLLER().
const bathsim::ControllerApi* bathsim_controller_FirmwarePID();
const bathsim::ControllerApi* bathsim_controller_BangBang();

using MakeController = const bathsim::ControllerApi* (*)();
static constexpr MakeController kControllers[] = {
    bathsim_controller_FirmwarePID,
    bathsim_controller_BangBang,
};

int controller_count() { return sizeof(kControllers) / sizeof(kControllers[0]); }

const bathsim::ControllerApi& controller_at(int i) { return *kControllers[i](); }

const bathsim::ControllerApi* find_controller(const char* name) {
    for (int i = 0; i < controller_count(); ++i) {
        if (std::strcmp(controller_at(i).name, name) == 0) return &controller_at(i);
    }
    return nullptr;
}
