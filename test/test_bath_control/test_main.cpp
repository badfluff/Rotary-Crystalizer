// Runs on the PC: pio test -e native
#include <bathcore/bath_control.hpp>
#include <bathcore/resume.hpp>
#include <controller_list.hpp>
#include <unity.h>

#include <cmath>
#include <deque>

using namespace bath;

void setUp() {}
void tearDown() {}

// A controller that returns whatever the test wants.
static double g_answer = 0;
static double g_reset_duty = -1;
static int g_readings_seen = 0;
class Puppet {
public:
    explicit Puppet(const double*) {}
    void reset(double duty) { g_reset_duty = duty; }
    double update(const bathsim::Context& ctx) {
        g_readings_seen = ctx.readings.size();
        return g_answer;
    }
};
static const bathsim::ControllerApi& puppet() {
    return *bathsim::detail::controller_api<Puppet>("puppet", "");
}

// Reads the water every second and chooses the power every 2 s, like the firmware does.
struct Rig {
    const bathsim::ControllerApi& api;
    const double* params;
    BathControl bath{2};
    double t = 0;
    double water_C = 25;
    bool probe_answers = true;

    explicit Rig(const bathsim::ControllerApi& api = puppet(), const double* params = nullptr)
        : api(api), params(params) {
        seconds(2);
    }
    std::shared_ptr<RunPlan> plan(const Recipe& recipe) const {
        auto plan = std::make_shared<RunPlan>();
        plan->number = 1;
        plan->recipe = recipe;
        plan->controller = &api;
        for (int i = 0; i < api.n_params; ++i) plan->settings[i] = params[i];
        return plan;
    }
    bool run(double target_C) { return bath.run(plan(Recipe::constant(target_C)), t); }
    bool change(double target_C) { return bath.change(plan(Recipe::constant(target_C))); }
    void second() {
        if (probe_answers) bath.on_reading(t, t + 0.75, water_C);
        t += 1;
        bath.heater_allowed(t);
        if (std::fmod(t, 2) == 0) bath.choose_duty(t);
    }
    void seconds(int n) {
        for (int i = 0; i < n; ++i) second();
    }
};

static void expect(const Rig& rig, Mode mode, double duty) {
    TEST_ASSERT_EQUAL_STRING(kModeNames[static_cast<int>(mode)],
                             kModeNames[static_cast<int>(rig.bath.mode())]);
    TEST_ASSERT_EQUAL_DOUBLE(duty, rig.bath.duty());
}

static void test_starts_idle_with_the_heater_off() {
    g_answer = 1;
    Rig rig;
    rig.seconds(10);
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_FALSE(rig.bath.heater_allowed(rig.t));
}

static void test_run_uses_the_controller() {
    g_answer = 0.3;
    Rig rig;
    TEST_ASSERT_TRUE(rig.run(50));
    rig.seconds(4);
    expect(rig, Mode::running, 0.3);
    TEST_ASSERT_EQUAL_INT(2, g_readings_seen);
    g_answer = 7;
    rig.seconds(2);
    expect(rig, Mode::running, 1);
    g_answer = -7;
    rig.seconds(2);
    expect(rig, Mode::running, 0);
}

static void test_targets_outside_the_limits_are_refused() {
    Rig rig;
    for (double target : {-0.1, 80.1, 500.0, double(NAN), double(INFINITY)}) {
        TEST_ASSERT_FALSE(rig.run(target));
    }
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_TRUE(rig.run(40));
    TEST_ASSERT_FALSE(rig.change(500));
    TEST_ASSERT_EQUAL_DOUBLE(40, rig.bath.target_C(rig.t));
}

static void test_new_target_does_not_restart_the_controller() {
    Rig rig;
    rig.run(40);
    g_reset_duty = -1;
    TEST_ASSERT_TRUE(rig.change(45));
    TEST_ASSERT_EQUAL_DOUBLE(-1, g_reset_duty);
    TEST_ASSERT_EQUAL_DOUBLE(45, rig.bath.target_C(rig.t));
}

static void test_a_run_must_end_before_the_next() {
    Rig rig;
    rig.run(40);
    TEST_ASSERT_FALSE(rig.run(45));
    auto other = rig.plan(Recipe::constant(45));
    other->number = 2;  // meant for a run that is no longer there
    TEST_ASSERT_FALSE(rig.bath.change(other));
    rig.bath.stop();
    TEST_ASSERT_NULL(rig.bath.plan().get());
    TEST_ASSERT_FALSE(rig.change(45));
    TEST_ASSERT_TRUE(rig.run(45));
}

static void test_the_target_follows_the_recipe() {
    Rig rig;
    rig.seconds(100);
    Recipe recipe;
    recipe.step(40, 1);
    recipe.ramp(30, 5);
    rig.bath.run(rig.plan(recipe), rig.t);
    const double start = rig.t;
    TEST_ASSERT_EQUAL_DOUBLE(40, rig.bath.target_C(start + 3599));
    TEST_ASSERT_EQUAL_DOUBLE(35, rig.bath.target_C(start + 2 * 3600));
    TEST_ASSERT_EQUAL_DOUBLE(30, rig.bath.target_C(start + 30 * 3600));
    TEST_ASSERT_EQUAL_DOUBLE(3 * 3600, rig.bath.plan()->recipe.end_s());
}

static void test_new_settings_go_on_with_the_same_power() {
    static constexpr bathsim::ParamInfo info[] = {{"gain", 1, 0, 2, "", ""}};
    bathsim::ControllerApi api = puppet();
    api.params = info;
    api.n_params = 1;
    const double gain = 1;
    g_answer = 0.3;
    Rig rig(api, &gain);
    rig.run(40);
    rig.seconds(1200);
    auto plan = rig.plan(Recipe::constant(40));
    plan->settings[0] = 2.5;
    TEST_ASSERT_FALSE(rig.bath.change(plan));  // beyond the limit
    plan = rig.plan(Recipe::constant(40));
    plan->settings[0] = 1.5;
    TEST_ASSERT_TRUE(rig.bath.change(plan));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 0.3, g_reset_duty);
}

static void test_stop() {
    g_answer = 1;
    Rig rig;
    rig.run(50);
    rig.seconds(4);
    rig.bath.stop();
    expect(rig, Mode::idle, 0);  // at once, not at the next period
    rig.seconds(4);
    expect(rig, Mode::idle, 0);
}

static void test_manual_power_and_time_limit() {
    Rig rig;
    TEST_ASSERT_TRUE(rig.bath.manual({0.25, 55, 60}, rig.t));
    rig.seconds(58);
    expect(rig, Mode::manual, 0.25);
    TEST_ASSERT_EQUAL_DOUBLE(2, rig.bath.manual_time_left_s(rig.t));
    rig.seconds(2);
    expect(rig, Mode::idle, 0);
}

static void test_manual_temperature_limit() {
    Rig rig;
    rig.bath.manual({1, 55, 3600}, rig.t);
    rig.seconds(10);
    rig.water_C = 55;
    rig.second();
    expect(rig, Mode::idle, 0);
}

static void test_manual_needs_all_three_limits() {
    Rig rig;
    TEST_ASSERT_FALSE(rig.bath.manual({1.01, 55, 60}, rig.t));
    TEST_ASSERT_FALSE(rig.bath.manual({NAN, 55, 60}, rig.t));
    TEST_ASSERT_FALSE(rig.bath.manual({0.5, 81, 60}, rig.t));
    TEST_ASSERT_FALSE(rig.bath.manual({0.5, 55, 0}, rig.t));
    TEST_ASSERT_FALSE(rig.bath.manual({0.5, 55, 25 * 3600}, rig.t));
    expect(rig, Mode::idle, 0);
}

static void test_lost_water_probe_stops_the_heater_and_it_resumes() {
    g_answer = 0.4;
    Rig rig;
    rig.water_C = 49.5;
    rig.run(50);
    rig.seconds(600);
    rig.probe_answers = false;
    rig.seconds(9);
    TEST_ASSERT_TRUE(rig.bath.heater_allowed(rig.t));
    rig.seconds(3);
    expect(rig, Mode::running, 0);
    TEST_ASSERT_FALSE(rig.bath.heater_allowed(rig.t));
    rig.probe_answers = true;
    rig.seconds(3);
    expect(rig, Mode::running, 0.4);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 0.4, g_reset_duty);  // goes on with the power that held it
}

static void test_a_plug_that_is_off_is_not_a_fault() {
    g_answer = 0.8;
    Rig rig;
    rig.water_C = 49.5;
    rig.run(50);
    for (int i = 0; i < 300; ++i) {
        rig.water_C += 0.002;
        rig.second();
    }
    rig.bath.set_plate_power(false);
    rig.bath.heater_allowed(rig.t);
    expect(rig, Mode::running, 0);
    rig.seconds(3600);  // no warming for an hour
    expect(rig, Mode::running, 0);
    g_reset_duty = -1;
    rig.bath.set_plate_power(true);
    rig.seconds(4);
    expect(rig, Mode::running, 0.8);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 0.8, g_reset_duty);
}

static void test_resuming_waits_for_the_clock() {
    g_answer = 0.3;
    Recipe recipe;
    recipe.step(40, 1);
    recipe.ramp(30, 5);
    SavedState saved;
    saved.state.recipe_s = 2 * 3600;  // the target was 35
    saved.state.duty = 0.25;
    saved.clock = 1798500000;
    Rig rig;
    rig.water_C = 34.8;
    TEST_ASSERT_TRUE(rig.bath.resume(rig.plan(recipe), saved.state, rig.t));
    ResumeClock resume;
    resume.start(saved, rig.t);
    double position;
    rig.seconds(100);
    TEST_ASSERT_FALSE(resume.ready(rig.t, 0, position));
    TEST_ASSERT_EQUAL_DOUBLE(35, rig.bath.target_C(rig.t));
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 0.25, g_reset_duty);  // it starts with the old power
    // The board was off for 10 minutes in all.
    TEST_ASSERT_TRUE(resume.ready(rig.t, saved.clock + 600, position));
    TEST_ASSERT_FALSE(resume.ready(rig.t, saved.clock + 600, position));  // only once
    rig.bath.continue_recipe(position, rig.t);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 35 - 5.0 / 6, rig.bath.target_C(rig.t));
    rig.seconds(1800);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 32.5 - 5.0 / 6, rig.bath.target_C(rig.t));
}

static void test_resuming_without_a_clock() {
    SavedState saved;
    saved.state.recipe_s = 500;
    saved.clock = 1798500000;
    ResumeClock resume;
    double position = 0;
    resume.start(saved, 10);
    TEST_ASSERT_FALSE(resume.ready(609, 0, position));
    TEST_ASSERT_TRUE(resume.ready(610, 0, position));
    TEST_ASSERT_EQUAL_DOUBLE(500, position);
    saved.clock = 0;  // nobody knows when it was saved, so there is no point in waiting
    resume.start(saved, 10);
    TEST_ASSERT_TRUE(resume.ready(11, 0, position));
    TEST_ASSERT_EQUAL_DOUBLE(500, position);
}

static void test_a_cold_bath_does_not_resume_with_the_old_power() {
    Rig rig;
    rig.water_C = 20;
    rig.bath.resume(rig.plan(Recipe::constant(50)), {0, 0.25}, rig.t);
    rig.seconds(3);
    TEST_ASSERT_EQUAL_DOUBLE(0, g_reset_duty);
}

// 40 °C for an hour, then 1 °C/h down to 30 °C.
static Recipe growing() {
    Recipe recipe;
    recipe.step(40, 1);
    recipe.ramp(30, 1);
    return recipe;
}

// A rig whose water follows the target perfectly until the run is `hours` old.
static void grow(Rig& rig, double hours) {
    TEST_ASSERT_TRUE(rig.bath.run(rig.plan(growing()), rig.t));
    rig.water_C = 40;
    const double end = rig.t + hours * 3600;
    while (rig.t < end) {
        rig.water_C = rig.bath.target_C(rig.t);
        rig.second();
    }
}

static void expect_hold(const Rig& rig, Hold hold, double target_C) {
    TEST_ASSERT_EQUAL_STRING(kHoldNames[static_cast<int>(hold)],
                             kHoldNames[static_cast<int>(rig.bath.hold())]);
    TEST_ASSERT_DOUBLE_WITHIN(0.002, target_C, rig.bath.target_C(rig.t));
}

static void test_a_cold_bath_heats_while_there_is_no_crystal() {
    g_answer = 0.4;
    Rig rig;
    rig.water_C = 20;
    rig.bath.run(rig.plan(growing()), rig.t);
    rig.seconds(3000);
    expect_hold(rig, Hold::none, 40);
}

static void test_too_cold_during_growth_holds() {
    g_answer = 0.3;
    Rig rig;
    grow(rig, 3);
    expect_hold(rig, Hold::none, 38);
    rig.water_C = 37.6;
    rig.seconds(60);
    expect_hold(rig, Hold::none, 38 - 1.0 / 60);
    rig.water_C = 37;
    rig.seconds(8);
    expect_hold(rig, Hold::none, 38 - 68.0 / 3600);
    rig.seconds(5);
    expect_hold(rig, Hold::too_cold, 37);
    rig.seconds(7200);
    expect_hold(rig, Hold::too_cold, 37);
    // If it gets even colder, it isn't warmed up again either.
    rig.water_C = 36;
    rig.seconds(20);
    expect_hold(rig, Hold::too_cold, 36);
    TEST_ASSERT_FALSE(rig.bath.hold(rig.t));
}

static void test_going_on_skips_to_the_present_temperature() {
    Rig rig;
    grow(rig, 3);
    rig.water_C = 37;
    rig.seconds(20);
    rig.seconds(5000);
    TEST_ASSERT_TRUE(rig.bath.go_on(rig.t));
    expect_hold(rig, Hold::none, 37);
    TEST_ASSERT_DOUBLE_WITHIN(1, 4 * 3600, rig.bath.recipe_time_s(rig.t));
    TEST_ASSERT_FALSE(rig.bath.go_on(rig.t));
    for (int i = 0; i < 3600; ++i) {
        rig.water_C = rig.bath.target_C(rig.t);
        rig.second();
    }
    expect_hold(rig, Hold::none, 36);
}

static void test_going_on_needs_a_colder_part_of_the_recipe() {
    Rig rig;
    grow(rig, 3);
    rig.water_C = 29;
    rig.seconds(20);
    TEST_ASSERT_FALSE(rig.bath.go_on(rig.t));
    expect_hold(rig, Hold::too_cold, 29);
}

static void test_reheating_returns_to_the_recipe() {
    Rig rig;
    grow(rig, 3);
    rig.water_C = 37;
    rig.seconds(20);
    TEST_ASSERT_FALSE(rig.bath.reheat(11, rig.t));
    TEST_ASSERT_TRUE(rig.bath.reheat(2, rig.t));
    auto follow = [&](int n) {
        for (int i = 0; i < n; ++i) {
            rig.water_C = rig.bath.target_C(rig.t);
            rig.second();
        }
    };
    follow(900);
    expect_hold(rig, Hold::reheating, 37.5);
    follow(900);
    const double stopped_s = rig.bath.recipe_time_s(rig.t);  // a few seconds after 3 h
    TEST_ASSERT_DOUBLE_WITHIN(30, 3 * 3600, stopped_s);
    follow(3600);
    TEST_ASSERT_TRUE(rig.bath.hold() == Hold::none);
    TEST_ASSERT_DOUBLE_WITHIN(30, 4 * 3600, rig.bath.recipe_time_s(rig.t));
    // The rule still applies.
    rig.water_C -= 1;
    rig.seconds(20);
    TEST_ASSERT_TRUE(rig.bath.hold() == Hold::too_cold);
}

// 1 kg of water on a hot plate, with the real PID and rough physics.
static void test_a_10_minute_outage_during_a_whole_run() {
    static double settings[RunPlan::kMaxSettings];
    const bathsim::ControllerApi& pid = *find_controller("firmware_pid");
    for (int i = 0; i < pid.n_params; ++i) settings[i] = default_setting(pid, i);
    Rig rig(pid, settings);
    TEST_ASSERT_TRUE(rig.bath.run(rig.plan(growing()), rig.t));
    double plate_C = 25;
    auto simulate = [&](int n) {
        for (int i = 0; i < n; ++i) {
            const double to_water_W = 3 * (plate_C - rig.water_C);
            plate_C += (180 * rig.bath.duty() - to_water_W - 0.3 * (plate_C - 22)) / 300;
            rig.water_C += (to_water_W - 2.5 * (rig.water_C - 22)) / 4400;
            const double exact_C = rig.water_C;
            rig.water_C = std::round(exact_C * 16) / 16;  // what the probe shows
            rig.second();
            rig.water_C = exact_C;
        }
    };
    simulate(3 * 3600);
    expect_hold(rig, Hold::none, 38);  // no false alarm in the heat-up and the first cooling
    TEST_ASSERT_DOUBLE_WITHIN(0.3, 38, rig.water_C);
    rig.bath.set_plate_power(false);
    simulate(600);
    rig.bath.set_plate_power(true);
    TEST_ASSERT_TRUE(rig.bath.hold() == Hold::too_cold);
    const double held_C = rig.water_C;
    TEST_ASSERT_TRUE(held_C < 37.3);
    simulate(3600);
    TEST_ASSERT_DOUBLE_WITHIN(0.5, held_C, rig.water_C);  // it wasn't heated up again
}

static void test_a_hold_by_hand() {
    Rig rig;
    TEST_ASSERT_FALSE(rig.bath.hold(rig.t));  // nothing is running
    grow(rig, 3);
    TEST_ASSERT_TRUE(rig.bath.hold(rig.t));
    rig.seconds(5000);
    expect_hold(rig, Hold::by_hand, 38);
    TEST_ASSERT_TRUE(rig.bath.go_on(rig.t));
    TEST_ASSERT_DOUBLE_WITHIN(2, 3 * 3600, rig.bath.recipe_time_s(rig.t));
    rig.bath.stop();
    TEST_ASSERT_TRUE(rig.run(40));
    TEST_ASSERT_FALSE(rig.bath.hold(rig.t));  // a single target has nothing to hold
}

// The board was off, and the water fell from 38 °C to `water_C`.
static void restart(Rig& rig, double water_C) {
    rig.water_C = water_C;
    rig.seconds(2);
    TEST_ASSERT_TRUE(rig.bath.resume(rig.plan(growing()), {3 * 3600.0, 0.25, true}, rig.t));
    rig.seconds(5);
}

static void test_a_short_outage_does_not_hold() {
    g_answer = 0.3;
    Rig rig;
    restart(rig, 37.2);
    expect_hold(rig, Hold::none, 37.2);  // until the time is known, it isn't warmed up
    TEST_ASSERT_EQUAL_DOUBLE(0.25, g_reset_duty);
    rig.bath.continue_recipe(3.6 * 3600, rig.t);  // the recipe is at 37.4 now
    rig.seconds(60);
    expect_hold(rig, Hold::none, 37.4 - 1.0 / 60);
}

static void test_a_long_outage_holds_with_the_old_power() {
    g_answer = 0.3;
    Rig rig;
    restart(rig, 33);
    rig.bath.continue_recipe(4 * 3600, rig.t);
    rig.seconds(20);
    expect_hold(rig, Hold::too_cold, 33);
    TEST_ASSERT_EQUAL_DOUBLE(0.25, g_reset_duty);
}

static void test_a_hold_survives_a_restart() {
    g_answer = 0.3;
    Rig before;
    grow(before, 3);
    before.water_C = 37;
    before.seconds(20);
    const RunState state = before.bath.state(before.t);
    Rig rig;
    rig.water_C = 36.8;
    TEST_ASSERT_TRUE(rig.bath.resume(rig.plan(growing()), state, rig.t));
    rig.seconds(5);
    TEST_ASSERT_FALSE(rig.bath.go_on(rig.t));  // not before the clock is known
    rig.bath.continue_recipe(9 * 3600, rig.t);
    rig.seconds(100);
    expect_hold(rig, Hold::too_cold, 37);
    TEST_ASSERT_TRUE(rig.bath.go_on(rig.t));
    TEST_ASSERT_DOUBLE_WITHIN(1, 4 * 3600, rig.bath.recipe_time_s(rig.t));
}

static void test_the_limit_can_be_changed() {
    Rig rig;
    auto plan = rig.plan(growing());
    plan->hold_below_C = 0.1;
    TEST_ASSERT_FALSE(rig.bath.run(plan, rig.t));
    plan->hold_below_C = 3;
    rig.water_C = 40;
    TEST_ASSERT_TRUE(rig.bath.run(plan, rig.t));
    rig.seconds(3 * 3600);  // 2 °C of cooling, with water that stays at 40
    rig.water_C = 35.5;
    rig.seconds(20);
    expect_hold(rig, Hold::none, 38 - 20.0 / 3600);
}

static void test_a_lock_survives_a_restart() {
    Rig rig;
    rig.bath.restore_fault(Fault::too_hot);
    expect(rig, Mode::fault, 0);
    TEST_ASSERT_FALSE(rig.run(40));
}

static void test_no_heat_before_the_first_reading() {
    g_answer = 1;
    BathControl bath(2);
    auto plan = std::make_shared<RunPlan>();
    plan->recipe = Recipe::constant(50);
    plan->controller = &puppet();
    TEST_ASSERT_TRUE(bath.run(plan, 0));
    TEST_ASSERT_EQUAL_DOUBLE(0, bath.choose_duty(0));
    TEST_ASSERT_FALSE(bath.heater_allowed(0));
}

static void test_too_hot_locks_until_reset() {
    g_answer = 1;
    Rig rig;
    rig.run(80);
    rig.seconds(4);
    rig.water_C = 85.0625;
    rig.second();
    expect(rig, Mode::fault, 0);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::too_hot);
    rig.water_C = 60;
    rig.seconds(10);
    rig.bath.stop();
    TEST_ASSERT_FALSE(rig.run(50));
    TEST_ASSERT_FALSE(rig.bath.manual({0.1, 50, 60}, rig.t));
    expect(rig, Mode::fault, 0);
    rig.bath.reset_fault();
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_TRUE(rig.run(50));
}

static void test_not_warming_locks() {
    Rig rig;
    rig.bath.manual({0.5, 55, 3600}, rig.t);
    rig.seconds(595);
    expect(rig, Mode::manual, 0.5);
    rig.seconds(15);
    expect(rig, Mode::fault, 0);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::not_warming);
}

static void test_warming_slowly_enough_is_fine() {
    Rig rig;
    rig.bath.manual({1, 80, 3 * 3600}, rig.t);
    for (int i = 0; i < 3000; ++i) {
        rig.water_C += 0.002;  // 1.2 °C in 10 minutes
        rig.second();
    }
    expect(rig, Mode::manual, 1);
}

static void test_less_than_half_power_never_counts_as_not_warming() {
    Rig rig;
    rig.bath.manual({0.45, 55, 3 * 3600}, rig.t);
    rig.seconds(3600);
    expect(rig, Mode::manual, 0.45);
}

static void test_bad_controller_locks() {
    Rig rig;
    rig.run(50);
    g_answer = NAN;
    rig.seconds(3);
    expect(rig, Mode::fault, 0);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::bad_controller);
}

static void test_changing_the_water_probe_stops_the_bath() {
    g_answer = 1;
    Rig rig;
    rig.run(50);
    rig.seconds(4);
    rig.bath.water_probe_changed();
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_TRUE(rig.run(50));
    TEST_ASSERT_FALSE(rig.bath.heater_allowed(rig.t));  // not before the new probe has answered
}

// --- With the real PID and a rough model of the bath: heater, then plate, then water ---

struct Bath {
    double plate = 21, water = 21;
    std::deque<double> delay = std::deque<double>(20, 21.0);
    double second(double duty) {
        const double to_water = (plate - water) * 1.5;
        plate += (180 * duty - to_water) / 200;
        water += (to_water - 0.9 * (water - 21)) / 4300;
        delay.push_back(water);
        delay.pop_front();
        return std::round(delay.front() * 16) / 16;  // the sensor's steps
    }
};

// The settings from controller_list.cpp.
static const double* default_pid() {
    static double settings[6];
    for (int i = 0; i < 6; ++i) settings[i] = default_setting(*find_controller("firmware_pid"), i);
    return settings;
}

static void expect_holds(double target, const double* params) {
    Rig rig(*find_controller("firmware_pid"), params);
    Bath bath;
    rig.water_C = 21;
    rig.run(target);
    bool always_running = true;
    for (int i = 0; i < 8 * 3600; ++i) {
        rig.water_C = bath.second(rig.bath.duty());
        rig.second();
        always_running &= rig.bath.mode() == Mode::running;
    }
    TEST_ASSERT_TRUE(always_running);
    TEST_ASSERT_DOUBLE_WITHIN(0.5, target, bath.water);
}

static void test_pid_holds_its_target_without_a_false_alarm() {
    expect_holds(35, default_pid());
    expect_holds(45, default_pid());
    expect_holds(60, default_pid());
    expect_holds(80, default_pid());
}

static void test_probe_that_fell_out_is_noticed() {
    Rig rig(*find_controller("firmware_pid"), default_pid());
    rig.run(55);
    rig.water_C = 24;  // reads the tote air from now on
    rig.seconds(11 * 60);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::not_warming);
}

static void test_controller_list() {
    TEST_ASSERT_NOT_NULL(find_controller("firmware_pid"));
    TEST_ASSERT_NOT_NULL(find_controller("bang_bang"));
    TEST_ASSERT_NULL(find_controller("nothing"));
    TEST_ASSERT_EQUAL_DOUBLE(0.1, default_setting(*find_controller("firmware_pid"), 0));
    TEST_ASSERT_EQUAL_DOUBLE(0.5, default_setting(*find_controller("bang_bang"), 0));
    for (int i = 0; i < controller_count(); ++i) {
        const bathsim::ControllerApi& api = controller_at(i);
        TEST_ASSERT_EQUAL_PTR(&api, find_controller(api.name));  // no name twice
        RunPlan plan;
        plan.recipe = Recipe::constant(40);
        plan.controller = &api;
        for (int j = 0; j < api.n_params; ++j) plan.settings[j] = default_setting(api, j);
        TEST_ASSERT_TRUE(plan.is_valid());
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_starts_idle_with_the_heater_off);
    RUN_TEST(test_run_uses_the_controller);
    RUN_TEST(test_targets_outside_the_limits_are_refused);
    RUN_TEST(test_new_target_does_not_restart_the_controller);
    RUN_TEST(test_a_run_must_end_before_the_next);
    RUN_TEST(test_the_target_follows_the_recipe);
    RUN_TEST(test_new_settings_go_on_with_the_same_power);
    RUN_TEST(test_stop);
    RUN_TEST(test_manual_power_and_time_limit);
    RUN_TEST(test_manual_temperature_limit);
    RUN_TEST(test_manual_needs_all_three_limits);
    RUN_TEST(test_lost_water_probe_stops_the_heater_and_it_resumes);
    RUN_TEST(test_a_plug_that_is_off_is_not_a_fault);
    RUN_TEST(test_resuming_waits_for_the_clock);
    RUN_TEST(test_resuming_without_a_clock);
    RUN_TEST(test_a_cold_bath_does_not_resume_with_the_old_power);
    RUN_TEST(test_a_cold_bath_heats_while_there_is_no_crystal);
    RUN_TEST(test_too_cold_during_growth_holds);
    RUN_TEST(test_going_on_skips_to_the_present_temperature);
    RUN_TEST(test_going_on_needs_a_colder_part_of_the_recipe);
    RUN_TEST(test_reheating_returns_to_the_recipe);
    RUN_TEST(test_a_10_minute_outage_during_a_whole_run);
    RUN_TEST(test_a_hold_by_hand);
    RUN_TEST(test_a_short_outage_does_not_hold);
    RUN_TEST(test_a_long_outage_holds_with_the_old_power);
    RUN_TEST(test_a_hold_survives_a_restart);
    RUN_TEST(test_the_limit_can_be_changed);
    RUN_TEST(test_a_lock_survives_a_restart);
    RUN_TEST(test_no_heat_before_the_first_reading);
    RUN_TEST(test_too_hot_locks_until_reset);
    RUN_TEST(test_not_warming_locks);
    RUN_TEST(test_warming_slowly_enough_is_fine);
    RUN_TEST(test_less_than_half_power_never_counts_as_not_warming);
    RUN_TEST(test_bad_controller_locks);
    RUN_TEST(test_changing_the_water_probe_stops_the_bath);
    RUN_TEST(test_pid_holds_its_target_without_a_false_alarm);
    RUN_TEST(test_probe_that_fell_out_is_noticed);
    RUN_TEST(test_controller_list);
    return UNITY_END();
}
