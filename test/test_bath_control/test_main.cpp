// Runs on the PC: pio test -e native
#include <bathcore/bath_control.hpp>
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
    BathControl bath;
    double t = 0;
    double water_C = 25;
    bool probe_answers = true;

    explicit Rig(const bathsim::ControllerApi& api = puppet(), const double* params = nullptr)
        : bath(api, params, 2) {
        seconds(2);
    }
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
    TEST_ASSERT_TRUE(rig.bath.run(50));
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
        TEST_ASSERT_FALSE(rig.bath.run(target));
    }
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_TRUE(rig.bath.run(40));
    TEST_ASSERT_FALSE(rig.bath.run(500));
    TEST_ASSERT_EQUAL_DOUBLE(40, rig.bath.target_C());
}

static void test_new_target_does_not_restart_the_controller() {
    Rig rig;
    rig.bath.run(40);
    g_reset_duty = -1;
    rig.bath.run(45);
    TEST_ASSERT_EQUAL_DOUBLE(-1, g_reset_duty);
}

static void test_stop() {
    g_answer = 1;
    Rig rig;
    rig.bath.run(50);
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
    rig.bath.run(50);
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

static void test_no_heat_before_the_first_reading() {
    g_answer = 1;
    BathControl bath(puppet(), nullptr, 2);
    bath.run(50);
    TEST_ASSERT_EQUAL_DOUBLE(0, bath.choose_duty(0));
    TEST_ASSERT_FALSE(bath.heater_allowed(0));
}

static void test_too_hot_locks_until_reset() {
    g_answer = 1;
    Rig rig;
    rig.bath.run(80);
    rig.seconds(4);
    rig.water_C = 85.0625;
    rig.second();
    expect(rig, Mode::fault, 0);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::too_hot);
    rig.water_C = 60;
    rig.seconds(10);
    rig.bath.stop();
    TEST_ASSERT_FALSE(rig.bath.run(50));
    TEST_ASSERT_FALSE(rig.bath.manual({0.1, 50, 60}, rig.t));
    expect(rig, Mode::fault, 0);
    rig.bath.reset_fault();
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_TRUE(rig.bath.run(50));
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
    rig.bath.run(50);
    g_answer = NAN;
    rig.seconds(3);
    expect(rig, Mode::fault, 0);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::bad_controller);
}

static void test_changing_the_water_probe_stops_the_bath() {
    g_answer = 1;
    Rig rig;
    rig.bath.run(50);
    rig.seconds(4);
    rig.bath.water_probe_changed();
    expect(rig, Mode::idle, 0);
    TEST_ASSERT_TRUE(rig.bath.run(50));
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

// Kp, Ki, Kd rising, Kd falling, slope window, integral band
static const double kDefaultPid[] = {0.05, 0.0003, 15, 5, 30, 3};
// The default settings get stuck about 3 °C below targets of 60 °C and more, because Kp times the
// band is less than the power that holds them. These don't.
static const double kStrongerPid[] = {0.1, 0.0001, 30, 10, 30, 3};

static void expect_holds(double target, const double* params) {
    Rig rig(*find_controller("firmware_pid"), params);
    Bath bath;
    rig.water_C = 21;
    rig.bath.run(target);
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
    expect_holds(35, kDefaultPid);
    expect_holds(45, kDefaultPid);
    expect_holds(60, kStrongerPid);
    expect_holds(80, kStrongerPid);
}

static void test_probe_that_fell_out_is_noticed() {
    Rig rig(*find_controller("firmware_pid"), kDefaultPid);
    rig.bath.run(55);
    rig.water_C = 24;  // reads the tote air from now on
    rig.seconds(11 * 60);
    TEST_ASSERT_TRUE(rig.bath.fault() == Fault::not_warming);
}

static void test_controller_list() {
    TEST_ASSERT_NOT_NULL(find_controller("firmware_pid"));
    TEST_ASSERT_NOT_NULL(find_controller("bang_bang"));
    TEST_ASSERT_NULL(find_controller("nothing"));
    for (int i = 0; i < controller_count(); ++i) {
        const bathsim::ControllerApi& api = controller_at(i);
        TEST_ASSERT_EQUAL_PTR(&api, find_controller(api.name));  // no name twice
        TEST_ASSERT_LESS_OR_EQUAL_INT(16, api.n_params);
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_starts_idle_with_the_heater_off);
    RUN_TEST(test_run_uses_the_controller);
    RUN_TEST(test_targets_outside_the_limits_are_refused);
    RUN_TEST(test_new_target_does_not_restart_the_controller);
    RUN_TEST(test_stop);
    RUN_TEST(test_manual_power_and_time_limit);
    RUN_TEST(test_manual_temperature_limit);
    RUN_TEST(test_manual_needs_all_three_limits);
    RUN_TEST(test_lost_water_probe_stops_the_heater_and_it_resumes);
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
