// Going on with a run after a restart.
#pragma once

#include <bathcore/safety.hpp>
#include <cstdint>

namespace bath {

// What the board writes down once a minute and at every change, to go on after a restart. The
// recipe itself is in a file.
struct SavedState {
    std::uint16_t run = 0;         // number of the run that is going on, 0 for none
    Fault fault = Fault::none;     // a locked heater stays locked
    std::uint32_t recipe_s = 0;    // how far the recipe was
    float duty = 0;                // the average power of the last minute
    std::uint32_t clock = 0;       // when this was, in seconds since 1970, or 0 if not known
};

// Finds out how far the recipe should be now. That depends on how long the board was off, which
// only the clock can tell, and the clock comes over Wi-Fi. Meanwhile the target stays where it was.
class ResumeClock {
public:
    // If there is still no clock after this time, go on as if the board had never been off.
    static constexpr double kPatience_s = 600;

    void start(const SavedState& saved, double t_s) {
        saved_ = saved;
        start_s_ = t_s;
        waiting_ = true;
    }
    void cancel() { waiting_ = false; }
    bool waiting() const { return waiting_; }

    // Call about once per second. Returns true once, with the position in the recipe.
    bool ready(double t_s, std::uint32_t clock, double& recipe_s) {
        if (!waiting_) return false;
        if (saved_.clock != 0 && clock == 0 && t_s - start_s_ < kPatience_s) return false;
        waiting_ = false;
        const bool known = saved_.clock != 0 && clock > saved_.clock;
        recipe_s = saved_.recipe_s + (known ? clock - saved_.clock : 0);
        return true;
    }

private:
    SavedState saved_;
    double start_s_ = 0;
    bool waiting_ = false;
};

}  // namespace bath
