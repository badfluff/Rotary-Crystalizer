// Every controller that is compiled into the firmware.
#pragma once

#include <bathsim/controller.hpp>
#include <cstdint>

int controller_count();
const bathsim::ControllerApi& controller_at(int i);

// The controller with this name, or nullptr.
const bathsim::ControllerApi* find_controller(const char* name);

// The value a setting has unless a run asks for another one.
double default_setting(const bathsim::ControllerApi& controller, int i);

// --- What a controller writes into each reading of the log ---

// Every reading has this many bytes for the controller, called controller_data.
constexpr int kControllerDataSize = 6;

enum class DataType : std::uint8_t { int8, int16, int32, float32 };

// One number in there. The bytes hold the value times the scale. An int stops at its limits, and
// its lowest value means "no number".
struct DataField {
    const char* name;  // one of the controller's telemetry_names
    DataType type;
    float scale = 1;
};

struct DataTable {
    const DataField* fields = nullptr;
    int count = 0;
};

constexpr int data_size(DataType type) {
    return type == DataType::int8 ? 1 : type == DataType::int16 ? 2 : 4;
}

// How a controller divides its bytes: one field after the other, without gaps.
DataTable data_table(const bathsim::ControllerApi& controller);
