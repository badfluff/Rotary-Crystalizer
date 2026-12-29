// Every controller that is compiled into the firmware.
#pragma once

#include <bathsim/controller.hpp>

int controller_count();
const bathsim::ControllerApi& controller_at(int i);

// The controller with this name, or nullptr.
const bathsim::ControllerApi* find_controller(const char* name);
