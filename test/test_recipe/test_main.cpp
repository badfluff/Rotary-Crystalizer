// Runs on the PC: pio test -e native
#include <bathcore/bath_control.hpp>
#include <bathcore/run_json.hpp>
#include <controller_list.hpp>
#include <unity.h>

#include <cstring>
#include <initializer_list>

#include "simulator_data.hpp"

using namespace bath;

void setUp() {}
void tearDown() {}

// The recipes of make_data.py, in the same order.
static Recipe recipe(int i) {
    Recipe r;
    bool ok = true;
    if (i == 0) {
        ok = r.step(55, 4) && r.ramp(50, 0.5) && r.hold(2);
    } else if (i == 1) {
        ok = r.step(55, 4) && r.ramp(45, 0.25) && r.ramp(31, 0.5);
    } else if (i == 2) {
        ok = r.step(30, 0.5) && r.ramp(47.3, 7) && r.hold(1.25) && r.step(40, 1) &&
             r.ramp(40, 1) && r.ramp(12.5, 11);
    } else {
        ok = r.point(0.5, 55) && r.point(24, 54.3) && r.point(48, 49.1) && r.point(48, 48) &&
             r.point(72, 35);
    }
    TEST_ASSERT_TRUE(ok);
    return r;
}

static void test_targets_are_the_same_as_in_the_simulator() {
    const double* expected[] = {kTargets0, kTargets1, kTargets2, kTargets3};
    for (int i = 0; i < 4; ++i) {
        const Recipe r = recipe(i);
        for (int k = 0; k <= 40; ++k) {
            TEST_ASSERT_DOUBLE_WITHIN(1e-6, expected[i][k], r.target_C(r.end_s() * 1.1 * k / 40));
        }
    }
}

// The same water, target and settings as in make_data.py.
static void check_power(const char* name, const double (&settings)[RunPlan::kMaxSettings],
                        const double* expected) {
    auto plan = std::make_shared<RunPlan>();
    plan->controller = find_controller(name);
    std::memcpy(plan->settings, settings, sizeof(settings));
    plan->hold_below_C = 80;  // this water does whatever it wants
    TEST_ASSERT_TRUE(plan->recipe.step(40, 0.1) && plan->recipe.ramp(35, 2));

    BathControl bath(2);
    TEST_ASSERT_TRUE(bath.run(plan, 0));
    for (int k = 0; k < 600; ++k) {
        for (double t : {2.0 * k, 2.0 * k + 1}) {
            const double water = 39.5 - 8 * std::exp(-t / 300) + 2 * std::sin(t / 97);
            bath.on_reading(t, t + 0.75, std::round(water * 16) / 16);
        }
        const double duty = bath.choose_duty(2.0 * (k + 1));
        if (k % 10 == 0) TEST_ASSERT_DOUBLE_WITHIN(1e-6, expected[k / 10], duty);
    }
}

static void test_controllers_do_the_same_as_in_the_simulator() {
    check_power("firmware_pid", {0.1, 0.0001, 30, 10, 30, 3}, kPower_firmware_pid);
    check_power("bang_bang", {0.3}, kPower_bang_bang);
}

static void test_rate() {
    const Recipe r = recipe(0);
    TEST_ASSERT_EQUAL_DOUBLE(0, r.rate_C_per_h(0));
    TEST_ASSERT_EQUAL_DOUBLE(-0.5, r.rate_C_per_h(4 * 3600));  // at a corner, what follows
    TEST_ASSERT_EQUAL_DOUBLE(0, r.rate_C_per_h(14 * 3600));
    TEST_ASSERT_EQUAL_DOUBLE(16 * 3600, r.end_s());
}

static void test_mistakes_are_refused() {
    Recipe r;
    TEST_ASSERT_FALSE(r.hold(1));  // no temperature yet
    TEST_ASSERT_FALSE(r.ramp(40, 1));
    TEST_ASSERT_FALSE(r.step(81, 1));
    TEST_ASSERT_FALSE(r.step(NAN, 1));
    TEST_ASSERT_FALSE(r.step(40, -1));
    TEST_ASSERT_FALSE(r.step(40, NAN));
    TEST_ASSERT_TRUE(r.empty());
    TEST_ASSERT_TRUE(r.step(40, 1));
    TEST_ASSERT_FALSE(r.ramp(-1, 1));
    TEST_ASSERT_FALSE(r.ramp(30, 0));
    TEST_ASSERT_FALSE(r.ramp(30, -1));
    TEST_ASSERT_FALSE(r.hold(2000));  // longer than 2000 h in all
    TEST_ASSERT_EQUAL_DOUBLE(3600, r.end_s());
    TEST_ASSERT_EQUAL_DOUBLE(40, r.target_C(1e6));
    Recipe p;
    TEST_ASSERT_TRUE(p.point(2, 40));
    TEST_ASSERT_FALSE(p.point(1, 40));  // back in time
}

static void test_it_can_hold_64_segments() {
    Recipe r;
    for (int i = 0; i < 64; ++i) TEST_ASSERT_TRUE(r.step(20 + i % 2, 1));
    TEST_ASSERT_FALSE(r.step(30, 1));
    TEST_ASSERT_EQUAL_DOUBLE(20, r.target_C(62.5 * 3600));
    TEST_ASSERT_EQUAL_DOUBLE(21, r.target_C(1e6));
    Recipe p;
    for (int i = 0; i < 65; ++i) TEST_ASSERT_TRUE(p.point(i, 20 + i % 2));
    TEST_ASSERT_FALSE(p.point(100, 30));
}

static std::string read(const char* text, RunPlan& plan) {
    JsonDocument json;
    TEST_ASSERT_FALSE(deserializeJson(json, text));
    return read_plan(json.as<JsonVariantConst>(), plan);
}

static void test_reading_a_run_from_json() {
    RunPlan plan;
    TEST_ASSERT_EQUAL_STRING("", read(R"({"segments": [
        {"kind": "step", "to_C": 55, "duration_h": 4}, {"kind": "ramp", "to_C": 50, "rate_C_per_h": 0.5},
        {"kind": "hold", "duration_h": 2}], "settings": {"Ki": 0.0002}})", plan).c_str());
    TEST_ASSERT_TRUE(plan.is_valid());
    TEST_ASSERT_EQUAL_DOUBLE(recipe(0).target_C(20000), plan.recipe.target_C(20000));
    TEST_ASSERT_EQUAL_STRING("firmware_pid", plan.controller->name);
    TEST_ASSERT_EQUAL_DOUBLE(0.1, plan.settings[0]);  // the default
    TEST_ASSERT_EQUAL_DOUBLE(0.0002, plan.settings[1]);

    TEST_ASSERT_EQUAL_STRING("", read(R"({"target": 45, "controller": "bang_bang"})", plan).c_str());
    TEST_ASSERT_TRUE(plan.recipe.is_constant());
    TEST_ASSERT_EQUAL_DOUBLE(45, plan.recipe.target_C(0));
}

static void test_mistakes_in_json_are_explained() {
    for (const char* text :
         {"{}", "[]", "5", R"({"target": 81})", R"({"target": "45"})", R"({"segments": []})",
          R"({"segments": [{"kind": "hold", "duration_h": 1}]})",
          R"({"segments": [{"kind": "step", "to_C": 40}]})",
          R"({"segments": [{"kind": "jump", "to_C": 40, "duration_h": 1}]})",
          R"({"points": {"t_h": [0, 1], "T_C": [40]}})", R"({"points": {"t_h": [1, 0], "T_C": [40, 40]}})",
          R"({"target": 45, "controller": "magic"})", R"({"target": 45, "settings": {"Kq": 1}})",
          R"({"target": 45, "settings": {"Kp": 2}})", R"({"target": 45, "settings": {"Kp": null}})"}) {
        RunPlan plan;
        TEST_ASSERT_TRUE_MESSAGE(!read(text, plan).empty(), text);
    }
}

static void test_a_written_plan_reads_back_the_same() {
    for (int i = 0; i < 5; ++i) {
        RunPlan plan;
        plan.number = 7;
        plan.recipe = i < 4 ? recipe(i) : Recipe::constant(45);
        plan.controller = find_controller("firmware_pid");
        for (int j = 0; j < 6; ++j) plan.settings[j] = default_setting(*plan.controller, j);
        plan.settings[1] = 0.000023;
        plan.hold_below_C = 0.3;
        JsonDocument json;
        write_plan(plan, json.to<JsonObject>());
        std::string text;
        serializeJson(json, text);
        RunPlan again;
        TEST_ASSERT_EQUAL_STRING("", read(text.c_str(), again).c_str());
        TEST_ASSERT_EQUAL_INT(plan.recipe.is_constant(), again.recipe.is_constant());
        TEST_ASSERT_DOUBLE_WITHIN(0.001, plan.recipe.end_s(), again.recipe.end_s());
        for (int k = 0; k <= 97; ++k) {
            const double t = plan.recipe.end_s() * 1.1 * k / 97;
            TEST_ASSERT_DOUBLE_WITHIN(1e-5, plan.recipe.target_C(t), again.recipe.target_C(t));
        }
        TEST_ASSERT_DOUBLE_WITHIN(1e-9, plan.settings[1], again.settings[1]);
        TEST_ASSERT_EQUAL_DOUBLE(0.3, again.hold_below_C);
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_targets_are_the_same_as_in_the_simulator);
    RUN_TEST(test_controllers_do_the_same_as_in_the_simulator);
    RUN_TEST(test_rate);
    RUN_TEST(test_mistakes_are_refused);
    RUN_TEST(test_it_can_hold_64_segments);
    RUN_TEST(test_reading_a_run_from_json);
    RUN_TEST(test_mistakes_in_json_are_explained);
    RUN_TEST(test_a_written_plan_reads_back_the_same);
    return UNITY_END();
}
