// What is known about the last restarts of the board. Plain data, so it can be saved as it is.
#pragma once

#include <bathcore/probes.hpp>  // crc8
#include <cstdint>

namespace bath {

// Notes of a running board about itself, for whoever starts next.
struct AliveNote {
    std::uint32_t uptime_s = 0;
    std::uint32_t lowest_memory = 0;  // least free memory so far, in bytes
    std::uint32_t clock = 0;          // seconds since 1970, or 0 if the time isn't known yet
    std::uint32_t seal = 0;

    // Memory that was never written holds random numbers, so the note carries a check value.
    void close() { seal = expected_seal(); }
    bool is_valid() const { return seal == expected_seal(); }

private:
    std::uint32_t expected_seal() const {
        return 0xBA740000u | crc8(reinterpret_cast<const std::uint8_t*>(this), 3 * 4);
    }
};

struct Restart {
    std::uint8_t reason = 0;  // as the chip reports it
    // True if the note was written in the last second before the restart. Otherwise the board ran
    // for up to one saving interval longer than the note says.
    bool exact = false;
    AliveNote before;  // the last note of the run that ended
};

class RestartHistory {
public:
    static constexpr int kSize = 10;

    void add(const Restart& restart) {
        entries_[total_ % kSize] = restart;
        ++total_;
    }
    std::uint32_t total() const { return total_; }
    int count() const { return total_ < kSize ? static_cast<int>(total_) : kSize; }
    // 0 is the newest.
    const Restart& newest(int i) const { return entries_[(total_ - 1 - i) % kSize]; }

    // Were the last 3 restarts crashes, all within 10 minutes? Then something is wrong that
    // another start won't fix.
    bool keeps_crashing() const {
        if (count() < 3) return false;
        for (int i = 0; i < 3; ++i) {
            if (!is_crash(newest(i).reason) || !newest(i).exact) return false;
        }
        return newest(0).before.uptime_s + newest(1).before.uptime_s <= 600;
    }

    // Numbers of esp_reset_reason(): panic, the three watchdogs, and low voltage.
    static bool is_crash(std::uint8_t reason) {
        return (reason >= 4 && reason <= 7) || reason == 9;
    }

private:
    std::uint32_t total_ = 0;
    Restart entries_[kSize]{};
};

}  // namespace bath
