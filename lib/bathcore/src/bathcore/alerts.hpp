// Notices what a person should hear about, and keeps the messages until they are sent.
#pragma once

#include <bathcore/bath_control.hpp>
#include <cstdio>
#include <deque>
#include <string>

namespace bath {

struct Alert {
    std::string title, text;
    double t_s = 0;  // when it happened
    bool urgent = true;
};

class AlertQueue {
public:
    static constexpr std::size_t kMax = 10;

    void add(const Alert& alert) {
        if (alerts_.size() == kMax) alerts_.pop_front();  // the newest matter most
        alerts_.push_back(alert);
        ++added_;
    }
    bool empty() const { return alerts_.empty(); }
    int size() const { return static_cast<int>(alerts_.size()); }

    // Take a copy of the oldest, send it, then say so. Others may be added meanwhile.
    Alert oldest(unsigned& id) const {
        id = added_ - static_cast<unsigned>(alerts_.size());
        return alerts_.front();
    }
    void sent(unsigned id) {
        if (!empty() && id == added_ - alerts_.size()) alerts_.pop_front();
    }

private:
    std::deque<Alert> alerts_;
    unsigned added_ = 0;
};

// Compares each second with the one before.
class AlertWatch {
public:
    static constexpr double kProbePatience_s = 60;
    static constexpr double kPlugPatience_s = 5 * 60;

    struct Now {
        Mode mode = Mode::idle;
        Fault fault = Fault::none;
        Hold hold = Hold::none;
        bool water_valid = true;
        double water_C = 0;    // the last good one
        double recipe_C = 0;   // where the recipe is
        bool plate_power = true;
    };

    void check(double t_s, const Now& now, AlertQueue& queue) {
        char text[200];
        if (now.fault != Fault::none && fault_ == Fault::none) {
            std::snprintf(text, sizeof(text), "Reason: %s. Water: %.2f °C. It stays off until you press Reset.",
                          kFaultTexts[static_cast<int>(now.fault)], now.water_C);
            queue.add({"The heater is locked", text, t_s});
        }
        if (now.hold == Hold::too_cold && hold_ != Hold::too_cold) {
            std::snprintf(text, sizeof(text),
                          "The water is at %.2f °C, but the recipe is at %.2f °C. It stays at this "
                          "temperature until you choose how to go on.",
                          now.water_C, now.recipe_C);
            queue.add({"The run is on hold", text, t_s});
        }
        fault_ = now.fault;
        hold_ = now.hold;

        const bool heating = now.mode == Mode::running || now.mode == Mode::manual;
        if (lasts(probe_, t_s, heating && !now.water_valid, kProbePatience_s)) {
            queue.add({"The water probe doesn't answer", "The heater is off until it does.", t_s});
        }
        if (lasts(plug_, t_s, heating && !now.plate_power, kPlugPatience_s)) {
            queue.add({"The hot plate has no power",
                       "The smart plug is off or doesn't answer. The heater waits for it.", t_s});
        }
    }

private:
    static constexpr const char* kFaultTexts[] = {
        "none", "the water was hotter than 85 °C", "the water didn't get warmer",
        "the controller returned an invalid number", "3 crashes within 10 minutes"};

    struct Problem {
        double since_s = -1;
        bool told = false;
    };
    // True once, when it has been bad for so long.
    static bool lasts(Problem& p, double t_s, bool bad, double patience_s) {
        if (!bad) {
            p = Problem();
            return false;
        }
        if (p.since_s < 0) p.since_s = t_s;
        if (p.told || t_s - p.since_s < patience_s) return false;
        p.told = true;
        return true;
    }

    Fault fault_ = Fault::none;
    Hold hold_ = Hold::none;
    Problem probe_, plug_;
};

}  // namespace bath
