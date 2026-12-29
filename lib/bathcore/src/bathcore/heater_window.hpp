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

    // Should the relay be on at this moment? Call it often, with a time that never goes back.
    // Unsigned subtraction keeps this right when the millisecond counter starts again at 0, which
    // happens every 49.7 days.
    bool on_at(std::uint32_t now_ms) {
        std::uint32_t elapsed = now_ms - period_start_ms_;
        if (elapsed >= period_ms_) {
            period_start_ms_ += elapsed / period_ms_ * period_ms_;  // skip any missed periods
            elapsed = now_ms - period_start_ms_;
        }
        return elapsed < static_cast<std::uint32_t>(static_cast<float>(period_ms_) * duty_);
    }

private:
    std::uint32_t period_ms_;
    std::uint32_t period_start_ms_ = 0;
    float duty_ = 0;
};

}  // namespace bath
