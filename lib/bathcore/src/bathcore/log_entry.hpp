// One entry of the log: 32 bytes, the same in the flash, on the network and in tools/bath_log.py.
#pragma once

#include <bathcore/bath_control.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace bath {

enum class EntryType : std::uint8_t {
    reading = 1,  // once per second
    start = 2,    // the board started
    clock = 3,    // the time became known
    offsets = 4,  // the probes' offsets, at the start and after a change
    // These three describe a run completely, when it starts and after every change of it.
    run = 5,      // its controller
    setting = 6,  // one for each setting of the controller
    piece = 7,    // one for each straight piece of the target
    state = 8,    // what the board needs to go on after a restart, once a minute
};

// All numbers are little-endian, the byte order of both the ESP32 and a PC.
struct LogEntry {
    std::uint32_t number = 0;  // 1, 2, 3, ... and never the same twice
    std::uint32_t time = 0;    // seconds since 1970, or since the start if the clock isn't set yet
    std::uint16_t boot = 0;    // how many times the board has started
    std::uint16_t run = 0;     // which run this belongs to, 0 for none
    std::uint8_t type = 0;     // EntryType
    std::uint8_t flags = 0;    // see below
    std::uint16_t check = 0;   // checksum of everything else
    std::uint8_t data[16]{};   // depends on the type

    static constexpr std::uint8_t kClockSet = 1;  // `time` counts from 1970
    static constexpr std::uint8_t kRelayOn = 2;
    static constexpr int kModeShift = 2;   // 3 bits
    static constexpr int kFaultShift = 5;  // 3 bits

    void close() { check = checksum(); }
    bool is_valid() const { return type != 0 && type != 0xFF && check == checksum(); }

    template <class T>
    void set(const T& content) {
        static_assert(sizeof(T) <= sizeof(data));
        std::memcpy(data, &content, sizeof(T));
    }
    template <class T>
    T get() const {
        static_assert(sizeof(T) <= sizeof(data));
        T content;
        std::memcpy(&content, data, sizeof(T));
        return content;
    }

private:
    // CRC-16/CCITT. Start it from another number if the meaning of the bytes ever changes, so old
    // entries aren't mistaken for new ones.
    std::uint16_t checksum() const {
        std::uint8_t bytes[32];
        std::memcpy(bytes, this, 32);
        std::uint16_t crc = 0xFFFF;
        for (int i = 0; i < 32; ++i) {
            if (i == 14 || i == 15) continue;  // the checksum itself
            crc ^= static_cast<std::uint16_t>(bytes[i] << 8);
            for (int bit = 0; bit < 8; ++bit) {
                crc = static_cast<std::uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
            }
        }
        return crc;
    }
};
static_assert(sizeof(LogEntry) == 32 && offsetof(LogEntry, data) == 16);

// --- What `data` holds ---

struct ReadingData {
    std::int16_t water, tote, room;  // °C with the offset, times 256; kMissing if no reading
    std::int16_t target;             // °C times 256
    std::int16_t duty;               // power from 0 to 1, times 10000
    std::int16_t terms[3];           // internal values of the controller, times 1000
    static constexpr std::int16_t kMissing = INT16_MIN;
};

struct OffsetsData {
    std::int16_t water, tote, room;  // °C times 256, already included in the readings
};

struct StartData {
    std::uint32_t reason;         // why the board restarted, as the chip reports it
    std::uint32_t ran_for_s;      // how long it had run before
    std::uint32_t lowest_memory;  // least free memory in that time, bytes
    std::uint32_t last_seen;      // when it last ran, seconds since 1970, or 0
};

struct ClockData {
    std::uint32_t uptime_s;  // seconds since the start, at the moment in `time`
};

struct RunData {
    char controller[16];  // its name, cut off if it is longer, and filled up with zeros
};

struct SettingData {
    float value;
    char name[12];  // like the controller's name
};

struct PieceData {
    std::uint16_t index, count;
    float T_C;  // at the start
    float rate_C_per_h;
    std::uint32_t start_s;  // since the start of the run
};

struct StateData {
    std::uint32_t recipe_s;  // how far the recipe is; the entry says which run and when
    float duty;              // average power of the last minute
    std::uint8_t running;    // 1 during a run
    std::uint8_t fault;      // bath::Fault
    std::uint8_t hold;       // bath::Hold
    std::uint8_t cooling;    // 1 once the target has begun to fall
    float held_C;            // the temperature during a hold
};

// Scales a number to 16 bits. Too large ones stop at the limit; NaN becomes kMissing.
inline std::int16_t to_int16(double value, double scale) {
    if (std::isnan(value)) return ReadingData::kMissing;
    const double scaled = std::round(value * scale);
    return static_cast<std::int16_t>(scaled > 32767 ? 32767 : scaled < -32767 ? -32767 : scaled);
}

inline std::uint8_t reading_flags(Mode mode, Fault fault, bool relay_on) {
    return static_cast<std::uint8_t>((relay_on ? LogEntry::kRelayOn : 0) |
                                     static_cast<int>(mode) << LogEntry::kModeShift |
                                     static_cast<int>(fault) << LogEntry::kFaultShift);
}

}  // namespace bath
