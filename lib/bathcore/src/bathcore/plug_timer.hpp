// Decides what to tell the smart plug that the hot plate is plugged into, and when.
//
// The plug runs a countdown of its own and switches off at its end. The ESP32 starts it again once
// a minute. So if the ESP32 or the Wi-Fi dies, the hot plate loses its power, even if the relay is
// stuck on.
#pragma once

#include <cmath>

namespace bath {

enum class PlugOrder { none, on, off };

class PlugTimer {
public:
    static constexpr double kCountdown_s = 15 * 60;
    static constexpr double kRenew_s = 60;
    static constexpr double kRetry_s = 5;  // after no answer

    // on: keep the power on. off: a fault, so cut it. none: let the countdown run out.
    PlugOrder next(double t_s, PlugOrder wanted) {
        if (wanted == PlugOrder::none) return PlugOrder::none;
        const bool is_so = confirmed_ == wanted;
        const double since_answer = t_s - answered_s_;
        if (is_so && since_answer < kRenew_s) return PlugOrder::none;
        // A new order goes out at once. The same one again only after a pause.
        if (wanted == tried_ && t_s - tried_s_ < kRetry_s) return PlugOrder::none;
        tried_ = wanted;
        tried_s_ = t_s;
        return wanted;
    }

    // The plug has done what was ordered at the time t_s.
    void confirm(double t_s, PlugOrder order) {
        confirmed_ = order;
        answered_s_ = t_s;
        tried_ = PlugOrder::none;
    }

    // Does the hot plate have power, as far as the ESP32 can know?
    bool powered(double t_s) const {
        return confirmed_ == PlugOrder::on && t_s - answered_s_ < kCountdown_s;
    }
    double since_answer_s(double t_s) const { return t_s - answered_s_; }

private:
    PlugOrder confirmed_ = PlugOrder::none;
    double answered_s_ = -INFINITY;
    PlugOrder tried_ = PlugOrder::none;
    double tried_s_ = -INFINITY;
};

}  // namespace bath
