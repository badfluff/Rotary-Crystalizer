#include "controller_list.hpp"

#include <cstring>

// To add your own controller:
//   1. Put its .cpp file in this folder. The simulator can load the same file.
//   2. Add its class here and in kControllers. The class is the first name in BATHSIM_CONTROLLER().
//   3. To have internal values in the log, give it a table like kFirmwarePidData.
// Its settings start with the values from its own list, unless kOwnDefaults has others.
const bathsim::ControllerApi* bathsim_controller_FirmwarePID();
const bathsim::ControllerApi* bathsim_controller_BangBang();

// What goes into the 6 bytes of controller_data. If you change a table, runs of the old one that are
// still in the log can't be decoded any more. So fetch the log before you upload.
static constexpr DataField kFirmwarePidData[] = {
    {"p_term", DataType::int16, 1000},
    {"i_term", DataType::int16, 1000},
    {"d_term", DataType::int16, 1000},
};

template <const auto& fields>
static constexpr DataTable table() {
    int size = 0;
    for (const DataField& field : fields) size += data_size(field.type);
    return {fields, size <= kControllerDataSize ? static_cast<int>(sizeof(fields) / sizeof(DataField))
                                                : -1};
}

struct Listed {
    const bathsim::ControllerApi* (*make)();
    DataTable data;
};
static constexpr Listed kControllers[] = {
    {bathsim_controller_FirmwarePID, table<kFirmwarePidData>()},
    {bathsim_controller_BangBang, {}},
};

static constexpr bool tables_fit() {
    for (const Listed& listed : kControllers) {
        if (listed.data.count < 0) return false;
    }
    return true;
}
static_assert(tables_fit(), "A table needs more than 6 bytes");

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

const bathsim::ControllerApi& controller_at(int i) { return *kControllers[i].make(); }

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

DataTable data_table(const bathsim::ControllerApi& controller) {
    for (const Listed& listed : kControllers) {
        if (listed.make() == &controller) return listed.data;
    }
    return {};
}
