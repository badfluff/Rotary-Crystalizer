// Decides the heater power: which mode the bath is in, the controller, and the safety cutoffs.
//
// The caller reports every water reading with on_reading(), asks for the power with choose_duty()
// at the start of each heater period, and checks heater_allowed() all the time in between.
#pragma once

#include <bathsim/controller.hpp>

#include <bathcore/recipe.hpp>
#include <bathcore/safety.hpp>
#include <cmath>
#include <cstdint>
#include <memory>

namespace bath {

enum class Mode { idle, running, manual, fault };
constexpr const char* kModeNames[] = {"idle", "running", "manual", "fault"};

// Why the recipe stands still.
enum class Hold {
    none,
    by_hand,    // someone asked for it
    too_cold,   // the bath fell too far below the recipe
    reheating,  // on the way back to the recipe after a hold
};
constexpr const char* kHoldNames[] = {"none", "by_hand", "too_cold", "reheating"};

struct ManualSettings {
    double duty = 0;    // 0 to 1
    double max_C = 0;   // stop when the water gets this warm
    double time_s = 0;  // stop after this time
};

// Everything that defines a run. It never changes once it is made, so tasks can share it.
struct RunPlan {
    static constexpr int kMaxSettings = 16;

    std::uint16_t number = 0;  // 1, 2, 3, ... for the log
    Recipe recipe;
    const bathsim::ControllerApi* controller = nullptr;
    double settings[kMaxSettings]{};  // of the controller, in its own order
    // So far below the recipe the bath may be, once the target has begun to fall.
    double hold_below_C = 0.5;
    static constexpr double kMinHoldBelow_C = 0.2;  // the probe has steps of 0.0625
    static constexpr double kMaxHoldBelow_C = 80;   // never

    bool is_valid() const {
        if (recipe.empty() || !controller || controller->n_params > kMaxSettings) return false;
        if (!(hold_below_C >= kMinHoldBelow_C && hold_below_C <= kMaxHoldBelow_C)) return false;
        for (int i = 0; i < controller->n_params; ++i) {
            const bathsim::ParamInfo& info = controller->params[i];
            if (!(settings[i] >= info.min && settings[i] <= info.max)) return false;
        }
        return true;
    }
    bool same_controller(const RunPlan& other) const {
        if (controller != other.controller) return false;
        for (int i = 0; i < controller->n_params; ++i) {
            if (settings[i] != other.settings[i]) return false;
        }
        return true;
    }
};
using Plan = std::shared_ptr<const RunPlan>;

// Where a run is, so that it can go on after a restart.
struct RunState {
    double recipe_s = 0;
    double duty = 0;  // the power that held the bath before
    bool cooling = false;
    Hold hold = Hold::none;
    double held_C = 0;
};

class BathControl {
public:
    static constexpr double kMaxReheat_C_per_h = 10;  // the bath must be able to follow
    static constexpr double kColdTime_s = 10;  // this long too cold before the hold begins
    static constexpr double kMaxManual_s = 24 * 3600.0;
    static constexpr int kMaxReadings = 8;  // between two decisions; normally there are 2
    static constexpr int kTerms = 3;        // internal values of the controller that are reported

    explicit BathControl(double period_s) : period_s_(period_s) {}
    ~BathControl() { forget_controller(); }
    BathControl(const BathControl&) = delete;
    BathControl& operator=(const BathControl&) = delete;

    // --- What a person can ask for. Each returns false and changes nothing if it isn't allowed. ---

    static bool manual_ok(const ManualSettings& m) {
        return m.duty >= 0 && m.duty <= 1 && Recipe::target_ok(m.max_C) && m.time_s > 0 &&
               m.time_s <= kMaxManual_s;
    }

    // Starts a run. The previous one must have ended.
    bool run(const Plan& plan, double t_s) {
        if (mode_ == Mode::fault || mode_ == Mode::running || !plan || !plan->is_valid()) {
            return false;
        }
        forget_controller();
        plan_ = plan;
        controller_ = plan->controller->create(plan->settings);
        recipe_start_s_ = t_s;
        waiting_ = false;
        hold_ = Hold::none;
        cooling_ = false;
        last_recipe_C_ = NAN;
        cold_since_s_ = -1;
        enter(Mode::running);
        start_controller(0);
        return true;
    }

    // Goes on with a run after a restart. The recipe stands still until continue_recipe(), or for
    // as long as the hold lasts.
    bool resume(const Plan& plan, const RunState& state, double t_s) {
        if (!run(plan, t_s)) return false;
        waiting_ = true;
        stopped_recipe_s_ = state.recipe_s;
        cooling_ = state.cooling;
        hold_ = state.hold;
        held_C_ = hold_ == Hold::none ? plan->recipe.target_C(state.recipe_s) : state.held_C;
        steady_duty_ = state.duty;
        interrupted_ = true;  // so the first reading decides whether to use that power
        return true;
    }
    // The recipe goes on after a restart, from here.
    void continue_recipe(double recipe_s, double t_s) {
        waiting_ = false;
        if (hold_ != Hold::none) return;  // a person decides
        recipe_start_s_ = t_s - recipe_s;
        last_recipe_C_ = NAN;
        cold_since_s_ = -1;
    }

    // Stops the recipe at the present target.
    bool hold(double t_s) {
        if (mode_ != Mode::running || waiting_ || plan_->recipe.is_constant()) return false;
        if (hold_ == Hold::by_hand || hold_ == Hold::too_cold) return false;
        stand_still(Hold::by_hand, target_C(t_s), t_s);
        return true;
    }
    // After a hold: skip the part of the recipe that is warmer than the bath is held.
    bool go_on(double t_s) {
        if (!on_hold()) return false;
        const double at_s = plan_->recipe.time_at_or_below(held_C_, stopped_recipe_s_);
        if (at_s < 0) return false;
        hold_ = Hold::none;
        recipe_start_s_ = t_s - at_s;
        cold_since_s_ = -1;
        return true;
    }
    // After a hold: warm up to where the recipe stopped, then go on with it.
    bool reheat(double rate_C_per_h, double t_s) {
        if (!on_hold()) return false;
        if (!(rate_C_per_h > 0 && rate_C_per_h <= kMaxReheat_C_per_h)) return false;
        hold_ = Hold::reheating;
        reheat_start_s_ = t_s;
        reheat_rate_ = rate_C_per_h;
        cold_since_s_ = -1;
        return true;
    }

    // Locks the heater again after a restart.
    void restore_fault(Fault fault) { lock(fault); }

    // Changes the recipe or the controller's settings of the run that is going on. The clock of the
    // recipe goes on too. Another controller needs another run.
    bool change(const Plan& plan) {
        if (mode_ != Mode::running || !plan || !plan->is_valid()) return false;
        if (plan->number != plan_->number || plan->controller != plan_->controller) return false;
        const bool same = plan->same_controller(*plan_);
        plan_ = plan;
        if (!same) {
            // The new settings go on with the power that held the bath.
            const double duty = steady_duty_;
            forget_controller();
            controller_ = plan->controller->create(plan->settings);
            start_controller(duty);
        }
        return true;
    }

    bool manual(const ManualSettings& settings, double t_s) {
        if (mode_ == Mode::fault || !manual_ok(settings)) return false;
        manual_ = settings;
        manual_start_s_ = t_s;
        enter(Mode::manual);
        return true;
    }

    // Heater off. A fault stays.
    void stop() {
        if (mode_ != Mode::fault) enter(Mode::idle);
    }

    void reset_fault() {
        if (mode_ != Mode::fault) return;
        fault_ = Fault::none;
        safety_.restart();
        enter(Mode::idle);
    }

    // Another probe measures the water now, so nothing known about the water counts any more.
    void water_probe_changed() {
        stop();
        safety_.restart();
        n_readings_ = 0;
    }

    // --- What happens all the time ---

    void on_reading(double t_sample_s, double t_ready_s, double water_C) {
        const Fault fault = safety_.on_water(t_ready_s, water_C, duty_);
        water_C_ = water_C;
        if (fault != Fault::none) {
            lock(fault);
            return;
        }
        if (mode_ == Mode::running) follow_recipe(t_ready_s, water_C);
        if (mode_ == Mode::running && interrupted_ && plate_has_power_) {
            // The controller couldn't heat for a while. If the bath was steady, go on with the
            // power that held it; otherwise start fresh.
            const double error = target_C(t_ready_s) - water_C;
            start_controller(error > -1 && error < 1 ? steady_duty_ : 0);
        }
        if (n_readings_ == kMaxReadings) {  // drop the oldest
            for (int i = 1; i < kMaxReadings; ++i) readings_[i - 1] = readings_[i];
            --n_readings_;
        }
        readings_[n_readings_++] = {t_sample_s, t_ready_s, water_C};
        if (mode_ == Mode::manual && water_C >= manual_.max_C) enter(Mode::idle);
    }

    // May the heater be on right now? When this turns false, switch off at once.
    bool heater_allowed(double t_s) {
        if (mode_ == Mode::manual && t_s - manual_start_s_ >= manual_.time_s) enter(Mode::idle);
        const bool interrupted = safety_.water_lost(t_s) || !plate_has_power_;
        if (interrupted) interrupted_ = true;
        if (mode_ == Mode::idle || mode_ == Mode::fault || interrupted) {
            duty_ = 0;
            return false;
        }
        return true;
    }

    // False while the hot plate itself has no power, because its smart plug is off. The controller
    // waits meanwhile, and it isn't a fault that the water doesn't warm.
    void set_plate_power(bool on) { plate_has_power_ = on; }

    // The power for the heater period that starts now, from 0 to 1.
    double choose_duty(double t_s) {
        if (!heater_allowed(t_s)) return duty_;
        if (mode_ == Mode::manual) {
            duty_ = manual_.duty;
        } else {
            duty_ = ask_controller(t_s);
        }
        return duty_;
    }

    // --- For the page and the log ---

    Mode mode() const { return mode_; }
    Fault fault() const { return fault_; }
    double duty() const { return duty_; }
    double target_C(double t_s) const {
        if (mode_ != Mode::running) return 0;
        if (hold_ == Hold::reheating) {
            return std::fmin(held_C_ + reheat_rate_ * (t_s - reheat_start_s_) / 3600,
                             recipe_C(t_s));
        }
        return stopped() ? held_C_ : recipe_C(t_s);
    }
    // Where the recipe is, also while the bath is held at another temperature.
    double recipe_C(double t_s) const {
        return mode_ == Mode::running ? plan_->recipe.target_C(recipe_time_s(t_s)) : 0;
    }
    // How far the recipe is. It can be past its end; the final target then holds.
    double recipe_time_s(double t_s) const {
        return stopped() ? stopped_recipe_s_ : t_s - recipe_start_s_;
    }
    Hold hold() const { return mode_ == Mode::running ? hold_ : Hold::none; }
    // For going on after a restart. Reheating isn't continued: a person chooses again.
    RunState state(double t_s) const {
        if (mode_ != Mode::running) return {};
        const Hold hold = hold_ == Hold::reheating ? Hold::too_cold : hold_;
        return {recipe_time_s(t_s), steady_duty_, cooling_, hold, target_C(t_s)};
    }
    // The run that is going on, or null.
    Plan plan() const { return mode_ == Mode::running ? plan_ : nullptr; }
    double term(int i) const { return mode_ == Mode::running ? terms_[i] : 0; }
    double manual_time_left_s(double t_s) const {
        return mode_ == Mode::manual ? manual_.time_s - (t_s - manual_start_s_) : 0;
    }

private:
    static constexpr int kMaxTelemetry = 16;

    void enter(Mode mode) {
        mode_ = mode;
        duty_ = 0;
    }

    bool stopped() const { return waiting_ || hold_ != Hold::none; }
    bool on_hold() const {
        return mode_ == Mode::running && !waiting_ &&
               (hold_ == Hold::by_hand || hold_ == Hold::too_cold);
    }

    void stand_still(Hold hold, double at_C, double t_s) {
        stopped_recipe_s_ = recipe_time_s(t_s);
        hold_ = hold;
        held_C_ = at_C;
    }

    // Called with every reading. Stops the recipe if the bath got too cold for it, because heating
    // it up again would dissolve what has grown. That counts from when the target begins to fall:
    // before, there is no crystal yet and the bath simply heats.
    void follow_recipe(double t_s, double water_C) {
        if (plan_->recipe.is_constant()) return;
        if (hold_ == Hold::reheating && target_C(t_s) >= recipe_C(t_s)) {
            hold_ = Hold::none;
            recipe_start_s_ = t_s - stopped_recipe_s_;
        }
        const double recipe_now_C = recipe_C(t_s);
        if (recipe_now_C < last_recipe_C_) cooling_ = true;
        if (recipe_now_C > last_recipe_C_) cooling_ = false;
        last_recipe_C_ = recipe_now_C;

        if (!cooling_ || target_C(t_s) - water_C <= plan_->hold_below_C) {
            cold_since_s_ = -1;
            return;
        }
        if (cold_since_s_ < 0) cold_since_s_ = t_s;
        // After a time without heating it is clear at once.
        if (!interrupted_ && t_s - cold_since_s_ < kColdTime_s) return;
        cold_since_s_ = -1;
        if (waiting_ && hold_ == Hold::none) {
            held_C_ = water_C;  // only the clock can tell whether this is too cold
        } else {
            stand_still(Hold::too_cold, water_C, t_s);
        }
    }

    void lock(Fault fault) {
        if (mode_ == Mode::fault) return;  // keep the first reason
        fault_ = fault;
        enter(Mode::fault);
    }

    void forget_controller() {
        if (controller_) plan_->controller->destroy(controller_);
        controller_ = nullptr;
    }

    void start_controller(double initial_duty) {
        plan_->controller->reset(controller_, initial_duty);
        steady_duty_ = initial_duty;
        for (double& term : terms_) term = 0;
        n_readings_ = 0;
        has_decided_ = false;
        interrupted_ = false;
    }

    double ask_controller(double t_s) {
        if (!has_decided_ && n_readings_ == 0) return 0;  // wait for the first reading
        bathsim::Context ctx;
        ctx.t = t_s;
        ctx.dt = period_s_;
        const Recipe& recipe = plan_->recipe;
        ctx.setpoint = target_C(t_s);
        ctx.setpoint_rate = hold_ == Hold::reheating ? reheat_rate_
                            : stopped()              ? 0
                                                     : recipe.rate_C_per_h(recipe_time_s(t_s));
        ctx.setpoint_data = this;
        ctx.setpoint_fn = [](const void* self, double time_s) {
            return static_cast<const BathControl*>(self)->target_C(time_s);
        };
        ctx.measured = water_C_;
        ctx.readings = bathsim::Readings(readings_, n_readings_);
        const bathsim::ControllerApi& api = *plan_->controller;
        const double raw = api.update(controller_, &ctx);
        n_readings_ = 0;
        has_decided_ = true;
        if (!std::isfinite(raw)) {
            lock(Fault::bad_controller);
            return 0;
        }
        if (api.n_telemetry <= kMaxTelemetry) {
            double all[kMaxTelemetry] = {};
            api.telemetry(controller_, all);
            for (int i = 0; i < kTerms; ++i) terms_[i] = all[i];
        }
        const double duty = raw < 0 ? 0 : raw > 1 ? 1 : raw;
        steady_duty_ += (duty - steady_duty_) * period_s_ / 60;  // average over about a minute
        return duty;
    }

    const double period_s_;
    Plan plan_;                   // of the current or the last run
    void* controller_ = nullptr;  // made by plan_->controller
    double recipe_start_s_ = 0;

    // While the recipe stands still, for one of two reasons:
    bool waiting_ = false;  // after a restart, for the clock
    Hold hold_ = Hold::none;
    double stopped_recipe_s_ = 0;
    double held_C_ = 0;
    double reheat_start_s_ = 0;
    double reheat_rate_ = 0;

    bool cooling_ = false;  // the target has begun to fall, so there is a crystal
    double last_recipe_C_ = NAN;
    double cold_since_s_ = -1;

    Mode mode_ = Mode::idle;
    Fault fault_ = Fault::none;
    Safety safety_;
    double duty_ = 0;

    ManualSettings manual_;
    double manual_start_s_ = 0;

    double water_C_ = 0;
    bathsim::Reading readings_[kMaxReadings]{};
    int n_readings_ = 0;
    bool has_decided_ = false;  // since the controller was started
    bool interrupted_ = false;  // the heater had to be off since then
    bool plate_has_power_ = true;
    double steady_duty_ = 0;
    double terms_[kTerms]{};
};

}  // namespace bath
