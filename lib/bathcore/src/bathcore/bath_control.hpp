// Decides the heater power: which mode the bath is in, the controller, and the safety cutoffs.
//
// The caller reports every water reading with on_reading(), asks for the power with choose_duty()
// at the start of each heater period, and checks heater_allowed() all the time in between.
#pragma once

#include <bathsim/controller.hpp>

#include <bathcore/safety.hpp>
#include <cmath>

namespace bath {

enum class Mode { idle, running, manual, fault };
constexpr const char* kModeNames[] = {"idle", "running", "manual", "fault"};

struct ManualSettings {
    double duty = 0;    // 0 to 1
    double max_C = 0;   // stop when the water gets this warm
    double time_s = 0;  // stop after this time
};

class BathControl {
public:
    static constexpr double kMinTarget_C = 0;
    static constexpr double kMaxTarget_C = 80;
    static constexpr double kMaxManual_s = 24 * 3600.0;
    static constexpr int kMaxReadings = 8;  // between two decisions; normally there are 2
    static constexpr int kTerms = 3;        // internal values of the controller that are reported

    // `params` are the controller's settings, in its own order.
    BathControl(const bathsim::ControllerApi& api, const double* params, double period_s)
        : api_(api), controller_(api.create(params)), period_s_(period_s) {}
    ~BathControl() { api_.destroy(controller_); }
    BathControl(const BathControl&) = delete;
    BathControl& operator=(const BathControl&) = delete;

    // --- What a person can ask for. Each returns false and changes nothing if it isn't allowed. ---

    static bool target_ok(double target_C) {
        return target_C >= kMinTarget_C && target_C <= kMaxTarget_C;  // false for NaN
    }
    static bool manual_ok(const ManualSettings& m) {
        return m.duty >= 0 && m.duty <= 1 && target_ok(m.max_C) && m.time_s > 0 &&
               m.time_s <= kMaxManual_s;
    }

    // Holds a temperature. During a run it only changes the target.
    bool run(double target_C) {
        if (mode_ == Mode::fault || !target_ok(target_C)) return false;
        target_C_ = target_C;
        if (mode_ != Mode::running) {
            enter(Mode::running);
            start_controller(0);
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
        const bool was_lost = safety_.water_lost(t_ready_s);
        const Fault fault = safety_.on_water(t_ready_s, water_C, duty_);
        water_C_ = water_C;
        if (fault != Fault::none) {
            lock(fault);
            return;
        }
        if (mode_ == Mode::running && was_lost) {
            // The controller saw nothing for a while. If the bath was steady, go on with the power
            // that held it; otherwise start fresh.
            const double error = target_C_ - water_C;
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
        if (mode_ == Mode::idle || mode_ == Mode::fault || safety_.water_lost(t_s)) {
            duty_ = 0;
            return false;
        }
        return true;
    }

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
    double target_C() const { return mode_ == Mode::running ? target_C_ : 0; }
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

    void lock(Fault fault) {
        if (mode_ == Mode::fault) return;  // keep the first reason
        fault_ = fault;
        enter(Mode::fault);
    }

    void start_controller(double initial_duty) {
        api_.reset(controller_, initial_duty);
        steady_duty_ = initial_duty;
        for (double& term : terms_) term = 0;
        n_readings_ = 0;
        has_decided_ = false;
    }

    double ask_controller(double t_s) {
        if (!has_decided_ && n_readings_ == 0) return 0;  // wait for the first reading
        bathsim::Context ctx;
        ctx.t = t_s;
        ctx.dt = period_s_;
        ctx.setpoint = target_C_;
        ctx.measured = water_C_;
        ctx.readings = bathsim::Readings(readings_, n_readings_);
        const double raw = api_.update(controller_, &ctx);
        n_readings_ = 0;
        has_decided_ = true;
        if (!std::isfinite(raw)) {
            lock(Fault::bad_controller);
            return 0;
        }
        if (api_.n_telemetry <= kMaxTelemetry) {
            double all[kMaxTelemetry] = {};
            api_.telemetry(controller_, all);
            for (int i = 0; i < kTerms; ++i) terms_[i] = all[i];
        }
        const double duty = raw < 0 ? 0 : raw > 1 ? 1 : raw;
        steady_duty_ += (duty - steady_duty_) * period_s_ / 60;  // average over about a minute
        return duty;
    }

    const bathsim::ControllerApi& api_;
    void* controller_;
    double period_s_;

    Mode mode_ = Mode::idle;
    Fault fault_ = Fault::none;
    Safety safety_;
    double duty_ = 0;

    double target_C_ = 0;
    ManualSettings manual_;
    double manual_start_s_ = 0;

    double water_C_ = 0;
    bathsim::Reading readings_[kMaxReadings]{};
    int n_readings_ = 0;
    bool has_decided_ = false;  // since the controller was started
    double steady_duty_ = 0;
    double terms_[kTerms]{};
};

}  // namespace bath
