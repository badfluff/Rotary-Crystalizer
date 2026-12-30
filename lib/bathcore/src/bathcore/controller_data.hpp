// The 6 bytes in every reading that belong to the controller. Its table in controller_list.cpp says
// what they mean.
#pragma once

#include <bathcore/crc16.hpp>
#include <bathcore/log_entry.hpp>
#include <controller_list.hpp>
#include <cstdint>
#include <cstring>

namespace bath {

constexpr const char* kDataTypeNames[] = {"int8", "int16", "int32", "float32"};

// Changes whenever a table changes, so old bytes aren't decoded with a new table. 0: no table.
inline std::uint16_t layout_code(const DataTable& table) {
    if (table.count == 0) return 0;
    std::uint16_t crc = 0xFFFF;
    for (int i = 0; i < table.count; ++i) {
        const DataField& field = table.fields[i];
        crc = crc16(field.name, std::strlen(field.name) + 1, crc);
        crc = crc16(&field.type, 1, crc);
        crc = crc16(&field.scale, sizeof(field.scale), crc);
    }
    return crc == 0 ? 1 : crc;
}

// Where a field's value is among the controller's internal values, or -1.
inline int telemetry_index(const bathsim::ControllerApi& controller, const DataField& field) {
    for (int i = 0; i < controller.n_telemetry; ++i) {
        if (std::strcmp(controller.telemetry_names[i], field.name) == 0) return i;
    }
    return -1;
}

// `telemetry` holds the internal values in the controller's own order. Unused bytes become 0.
inline void pack_controller_data(const bathsim::ControllerApi& controller, const DataTable& table,
                                 const double* telemetry, std::uint8_t (&bytes)[kControllerDataSize]) {
    std::memset(bytes, 0, sizeof(bytes));
    std::uint8_t* to = bytes;
    auto put = [&to](auto number) {
        std::memcpy(to, &number, sizeof(number));
        to += sizeof(number);
    };
    for (int i = 0; i < table.count; ++i) {
        const DataField& field = table.fields[i];
        const int at = telemetry_index(controller, field);
        const double value = at < 0 ? NAN : telemetry[at];
        switch (field.type) {
            case DataType::int8: put(to_int<std::int8_t>(value, field.scale)); break;
            case DataType::int16: put(to_int<std::int16_t>(value, field.scale)); break;
            case DataType::int32: put(to_int<std::int32_t>(value, field.scale)); break;
            case DataType::float32: put(static_cast<float>(value * field.scale)); break;
        }
    }
}

}  // namespace bath
