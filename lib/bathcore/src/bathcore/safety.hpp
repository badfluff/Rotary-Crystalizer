// The heater cutoffs. They look only at the water temperature and the power that was really used,
// so they work the same in every mode and with every controller.
#pragma once

#include <cmath>

namespace bath {

// Why the heater was locked. Only a person can clear it.
enum class Fault { none, too_hot, not_warming, bad_controller, crashes };
constexpr const char* kFaultNames[] = {"none", "too_hot", "not_warming", "bad_controller",
                                       "crashes"};

class Safety {
public:
    static constexpr double kMaxWater_C = 85;
    static constexpr double kWaterTimeout_s = 10;
    // Heating this hard for this long has to warm the water by at least this much. In the models of
    // the bath, holding 80 °C takes less than 30% power, so a real bath always passes.
    static constexpr double kHardDuty = 0.5;
    static constexpr double kHardTime_s = 600;
    static constexpr double kHardRise_C = 1;

    // Call for every good water reading, with the power at that moment.
    Fault on_water(double t_s, double water_C, double duty) {
        last_water_s_ = t_s;
        have_water_ = true;
        if (water_C > kMaxWater_C) return Fault::too_hot;

        if (duty < kHardDuty) {
            heating_hard_ = false;
        } else if (!heating_hard_ || water_C >= hard_start_C_ + kHardRise_C) {
            heating_hard_ = true;
            hard_start_s_ = t_s;
            hard_start_C_ = water_C;
        } else if (t_s - hard_start_s_ >= kHardTime_s) {
            heating_hard_ = false;
            return Fault::not_warming;
        }
        return Fault::none;
    }

    // Without a good reading for 10 s the heater must be off. This one clears by itself.
    bool water_lost(double t_s) const {
        return !have_water_ || t_s - last_water_s_ > kWaterTimeout_s;
    }

    // After a fault was cleared, or another probe was chosen for the water.
    void restart() { *this = Safety(); }

private:
    bool have_water_ = false;
    double last_water_s_ = 0;
    bool heating_hard_ = false;
    double hard_start_s_ = 0;
    double hard_start_C_ = 0;
};

}  // namespace bath
