// On/off timing of the heater relay (slow PWM). A power of 25% with a 2 s period means: on for the
// first 0.5 s of every 2 s. The hot plate is far too slow to notice the switching.
//
// This only does the arithmetic. The caller passes in the time and switches the pin.
#pragma once

#include <cstdint>

namespace bath {

class HeaterWindow {
public:
    explicit HeaterWindow(std::uint32_t period_ms) : period_ms_(period_ms) {}

    // Begins a period at this moment.
    void start(std::uint32_t now_ms) { period_start_ms_ = now_ms; }

    // Power from 0 to 1. Anything outside is limited, and an invalid number (NaN) means off.
    void set_duty(float duty) {
        if (duty >= 1) duty_ = 1;
        else if (duty > 0) duty_ = duty;
        else duty_ = 0;  // also NaN, because every comparison with NaN is false
    }
    float duty() const { return duty_; }

    // Moves on to the current period. Call it often, with a time that never goes back. Returns true
    // when a new period has begun, which is the moment to choose its power.
    // Unsigned subtraction keeps this right when the millisecond counter starts again at 0, which
    // happens every 49.7 days.
    bool advance(std::uint32_t now_ms) {
        const std::uint32_t periods = (now_ms - period_start_ms_) / period_ms_;
        period_start_ms_ += periods * period_ms_;
        return periods > 0;
    }

    // Should the relay be on at this moment? Only right after advance(). A late call past the end
    // of the period means off.
    bool on_at(std::uint32_t now_ms) const {
        return now_ms - period_start_ms_ <
               static_cast<std::uint32_t>(static_cast<float>(period_ms_) * duty_);
    }

private:
    std::uint32_t period_ms_;
    std::uint32_t period_start_ms_ = 0;
    float duty_ = 0;
};

}  // namespace bath
