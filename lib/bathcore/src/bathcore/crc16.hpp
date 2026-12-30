#pragma once

#include <cstddef>
#include <cstdint>

namespace bath {

// CRC-16/CCITT. To go on with more bytes, pass the result so far.
inline std::uint16_t crc16(const void* data, std::size_t size, std::uint16_t crc = 0xFFFF) {
    const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<std::uint16_t>(bytes[i] << 8);
        for (int bit = 0; bit < 8; ++bit) {
            crc = static_cast<std::uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
        }
    }
    return crc;
}

}  // namespace bath
