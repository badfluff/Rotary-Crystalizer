// Decides which readings are worth keeping when nobody has collected the log for a while.
#pragma once

#include <bathcore/bath_control.hpp>
#include <cmath>

namespace bath {

// Normally every reading is logged, and the log lasts 11 hours. After 3 hours without the log
// server only every 10th is, so that the rest of the log lasts more than 3 days. A reading in which
// something changed is always kept.
class LogPace {
public:
    static constexpr double kPatience_s = 3 * 3600.0;
    static constexpr int kSlowStep = 10;

    // `uncollected_s`: how long ago someone last fetched the log.
    bool keep(double uncollected_s, Mode mode, Fault fault, bool water_valid, double target_C) {
        // During a ramp the target always moves a little. Only a jump counts as a change.
        const bool changed = mode != mode_ || fault != fault_ || water_valid != water_valid_ ||
                             std::fabs(target_C - target_C_) > 0.2;
        mode_ = mode;
        fault_ = fault;
        water_valid_ = water_valid;
        target_C_ = target_C;
        ++skipped_;
        if (!changed && uncollected_s >= kPatience_s && skipped_ < kSlowStep) return false;
        skipped_ = 0;
        return true;
    }

private:
    Mode mode_ = Mode::idle;
    Fault fault_ = Fault::none;
    bool water_valid_ = false;
    double target_C_ = 0;
    int skipped_ = 0;
};

}  // namespace bath
