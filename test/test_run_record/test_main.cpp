// Runs on the PC: pio test -e native
#include <bathcore/run_record.hpp>
#include <unity.h>

#include <map>

using namespace bath;

void setUp() {}
void tearDown() {}

// Like the settings flash: it keeps the old value until the new one is written, so it needs room
// for both.
struct FakeNvs {
    std::map<int, std::vector<std::uint8_t>> slots;
    std::size_t room = 16000;
    bool broken = false;

    bool save(int slot, const std::vector<std::uint8_t>& bytes) {
        std::size_t used = bytes.size();
        for (const auto& [other, content] : slots) used += content.size();
        if (broken || used > room) return false;
        slots[slot] = bytes;
        return true;
    }
    std::vector<std::uint8_t> load(int slot) const {
        const auto found = slots.find(slot);
        return found == slots.end() ? std::vector<std::uint8_t>() : found->second;
    }
    void remove(int slot) { slots.erase(slot); }
};

static RunPlan make_plan(std::uint16_t number, const char* controller = "firmware_pid") {
    RunPlan plan;
    plan.number = number;
    plan.controller = find_controller(controller);
    for (int i = 0; i < plan.controller->n_params; ++i) {
        plan.settings[i] = default_setting(*plan.controller, i);
    }
    TEST_ASSERT_TRUE(plan.recipe.step(55, 4) && plan.recipe.ramp(47.3, 0.3) && plan.recipe.hold(2));
    return plan;
}

static RunPlan largest_plan(std::uint16_t number) {
    RunPlan plan = make_plan(number);
    plan.recipe = Recipe();
    for (int i = 0; i < 64; ++i) TEST_ASSERT_TRUE(plan.recipe.step(20 + i % 2 * 0.1, 31.1));
    return plan;
}

static void check_there_and_back(const RunPlan& plan) {
    RunRecord read;
    TEST_ASSERT_TRUE(read.read(RunRecord(plan, 1798500000, 7).bytes()));
    TEST_ASSERT_EQUAL_UINT32(1798500000, read.head.start_time);
    TEST_ASSERT_EQUAL_UINT32(7, read.head.first_entry);
    const Plan again = read.plan();
    TEST_ASSERT_NOT_NULL(again.get());
    TEST_ASSERT_EQUAL_INT(plan.number, again->number);
    TEST_ASSERT_TRUE(plan.same_controller(*again));  // exactly the same numbers
    TEST_ASSERT_EQUAL_DOUBLE(plan.hold_below_C, again->hold_below_C);
    TEST_ASSERT_EQUAL_INT(plan.recipe.size(), again->recipe.size());
    TEST_ASSERT_DOUBLE_WITHIN(0.01, plan.recipe.end_s(), again->recipe.end_s());
    for (int k = 0; k <= 97; ++k) {
        const double t = plan.recipe.end_s() * 1.1 * k / 97;
        TEST_ASSERT_DOUBLE_WITHIN(1e-4, plan.recipe.target_C(t), again->recipe.target_C(t));
    }
}

static void test_a_plan_comes_back_the_same() {
    RunPlan plan = make_plan(300);
    plan.settings[0] = 1;  // both at their limits
    plan.settings[1] = 0.01;
    plan.hold_below_C = 0.2;
    check_there_and_back(plan);
    check_there_and_back(make_plan(1, "bang_bang"));
    check_there_and_back(largest_plan(65535));
    plan.recipe = Recipe::constant(45);
    check_there_and_back(plan);
    RunRecord record;
    TEST_ASSERT_TRUE(record.read(RunRecord(plan, 0, 1).bytes()));
    TEST_ASSERT_TRUE(record.plan()->recipe.is_constant());
}

static void test_sizes() {
    TEST_ASSERT_EQUAL_INT(1136, RunRecord::kMaxSize);
    TEST_ASSERT_EQUAL_INT(36 + 6 * 20 + 65 * 12, RunRecord(largest_plan(1), 0, 1).bytes().size());
    // Names must fit, or they would be cut off.
    for (int i = 0; i < controller_count(); ++i) {
        const bathsim::ControllerApi& controller = controller_at(i);
        TEST_ASSERT_TRUE(std::strlen(controller.name) <= 16);
        TEST_ASSERT_TRUE(controller.n_params <= RunPlan::kMaxSettings);
        for (int j = 0; j < controller.n_params; ++j) {
            TEST_ASSERT_TRUE(std::strlen(controller.params[j].name) <= 16);
        }
    }
}

static void test_something_else_is_not_a_record() {
    std::vector<std::uint8_t> bytes = RunRecord(make_plan(3), 0, 1).bytes();
    RunRecord record;
    TEST_ASSERT_FALSE(record.read({}));
    TEST_ASSERT_FALSE(record.read(std::vector<std::uint8_t>(bytes.begin(), bytes.end() - 1)));
    std::vector<std::uint8_t> other = bytes;
    other[0] = 99;  // the version
    TEST_ASSERT_FALSE(record.read(other));
}

static void test_a_plan_for_another_firmware_is_refused() {
    RunRecord record(make_plan(3), 0, 1);
    record.head.controller[0] = 'x';
    TEST_ASSERT_NULL(record.plan().get());
    record = RunRecord(make_plan(3), 0, 1);
    record.settings[2].name[0] = 'x';
    TEST_ASSERT_NULL(record.plan().get());
    record = RunRecord(make_plan(3), 0, 1);
    record.settings[0].value = 2;  // above its limit
    TEST_ASSERT_NULL(record.plan().get());
    record = RunRecord(make_plan(3), 0, 1);
    record.pieces[2].start_cs = 1;  // back in time
    TEST_ASSERT_NULL(record.plan().get());
}

static void test_the_last_8_runs_are_kept() {
    FakeNvs nvs;
    RunRecords<FakeNvs> records(nvs);
    for (int n = 1; n <= 20; ++n) {
        TEST_ASSERT_TRUE(records.save(RunRecord(make_plan(n), 0, 1000 * n)));
    }
    RunRecord record;
    TEST_ASSERT_FALSE(records.load(12, record));
    for (int n = 13; n <= 20; ++n) {
        TEST_ASSERT_TRUE(records.load(n, record));
        TEST_ASSERT_EQUAL_INT(n, record.head.number);
    }
    records.clear();
    TEST_ASSERT_FALSE(records.load(20, record));
}

static void test_a_change_replaces_the_record() {
    FakeNvs nvs;
    RunRecords<FakeNvs> records(nvs);
    RunPlan plan = make_plan(5);
    TEST_ASSERT_TRUE(records.save(RunRecord(plan, 0, 1)));
    plan.settings[0] = 0.2;
    TEST_ASSERT_TRUE(records.save(RunRecord(plan, 0, 1)));
    RunRecord record;
    TEST_ASSERT_TRUE(records.load(5, record));
    TEST_ASSERT_EQUAL_DOUBLE(0.2, record.plan()->settings[0]);
    TEST_ASSERT_EQUAL_INT(1, nvs.slots.size());
    nvs.broken = true;
    plan.settings[0] = 0.3;
    TEST_ASSERT_FALSE(records.save(RunRecord(plan, 0, 1)));
    TEST_ASSERT_TRUE(records.load(5, record));  // the run goes on as it was
    TEST_ASSERT_EQUAL_DOUBLE(0.2, record.plan()->settings[0]);
}

static void test_old_records_make_room() {
    FakeNvs nvs;
    nvs.room = 4000;  // for 4 of the largest
    RunRecords<FakeNvs> records(nvs);
    for (int n = 1; n <= 30; ++n) {
        TEST_ASSERT_TRUE(records.save(RunRecord(largest_plan(n), 0, n)));
        RunRecord record;
        for (int i = std::max(1, n - 2); i <= n; ++i) TEST_ASSERT_TRUE(records.load(i, record));
    }
}

static void test_only_the_runs_of_a_download_are_sent() {
    FakeNvs nvs;
    RunRecords<FakeNvs> records(nvs);
    for (int n = 1; n <= 10; ++n) records.save(RunRecord(make_plan(n), 0, 1000 * n));
    TEST_ASSERT_EQUAL_INT(8, records.since(1).size());
    TEST_ASSERT_EQUAL_INT(3, records.since(1).front().head.number);
    TEST_ASSERT_EQUAL_INT(2, records.since(9900).size());   // 9 and 10
    TEST_ASSERT_EQUAL_INT(2, records.since(10005).size());  // 9 may just have ended
    TEST_ASSERT_EQUAL_INT(1, records.since(10500).size());
    TEST_ASSERT_EQUAL_INT(10, records.since(99999).front().head.number);
    records.clear();
    TEST_ASSERT_TRUE(records.since(1).empty());
}

static void test_tables_of_all_controllers() {
    for (int i = 0; i < controller_count(); ++i) {
        const DataTable table = data_table(controller_at(i));
        for (int j = 0; j < table.count; ++j) {
            const int at = telemetry_index(controller_at(i), table.fields[j]);
            TEST_ASSERT_TRUE_MESSAGE(at >= 0 && at < BathControl::kMaxTelemetry, table.fields[j].name);
        }
    }
    TEST_ASSERT_EQUAL_INT(3, data_table(*find_controller("firmware_pid")).count);
    TEST_ASSERT_EQUAL_INT(0, data_table(*find_controller("bang_bang")).count);
}

static void test_packing_all_types() {
    const bathsim::ControllerApi& pid = *find_controller("firmware_pid");
    const DataField fields[] = {{"slope_C_per_s", DataType::float32, 1}, {"p_term", DataType::int8, 100},
                                {"i_term", DataType::int8, 100}};
    const double telemetry[] = {-5, NAN, 0, 0.25};
    std::uint8_t bytes[kControllerDataSize];
    pack_controller_data(pid, {fields, 3}, telemetry, bytes);
    float slope;
    std::memcpy(&slope, bytes, 4);
    TEST_ASSERT_EQUAL_FLOAT(0.25, slope);
    TEST_ASSERT_EQUAL_INT(-127, static_cast<std::int8_t>(bytes[4]));  // at its limit
    TEST_ASSERT_EQUAL_INT(-128, static_cast<std::int8_t>(bytes[5]));  // no number

    const DataField large[] = {{"i_term", DataType::int32, 1e6}};
    const double values[] = {0, -1.5, 0, 0};
    pack_controller_data(pid, {large, 1}, values, bytes);
    std::int32_t integral;
    std::memcpy(&integral, bytes, 4);
    TEST_ASSERT_EQUAL_INT(-1500000, integral);
    TEST_ASSERT_EQUAL_INT(0, bytes[4]);
}

static void test_the_code_changes_with_the_table() {
    const DataField a[] = {{"x", DataType::int16, 1000}, {"y", DataType::int16, 1000}};
    const DataField swapped[] = {{"y", DataType::int16, 1000}, {"x", DataType::int16, 1000}};
    const DataField type[] = {{"x", DataType::int16, 1000}, {"y", DataType::int8, 1000}};
    const DataField scale[] = {{"x", DataType::int16, 100}, {"y", DataType::int16, 1000}};
    const int code = layout_code({a, 2});
    TEST_ASSERT_TRUE(code != 0 && code != layout_code({a, 1}) && code != layout_code({swapped, 2}) &&
                     code != layout_code({type, 2}) && code != layout_code({scale, 2}));
    TEST_ASSERT_EQUAL_INT(0, layout_code({}));
}

// tools/test_bath_log.py reads the same text. If this test fails, change both.
static void test_json_is_the_same_as_in_python() {
    JsonDocument json;
    write_data_tables(json["controllers"].to<JsonArray>());
    RunRecord(make_plan(3), 1798500000, 1).write(json["runs"].to<JsonArray>().add<JsonObject>());
    std::string text;
    serializeJson(json, text);
    TEST_ASSERT_EQUAL_STRING(
        R"({"controllers":[{"name":"firmware_pid","layout":22681,)"
        R"("controller_data":[{"name":"p_term","type":"int16","scale":1000},{"name":"i_term",)"
        R"("type":"int16","scale":1000},{"name":"d_term","type":"int16","scale":1000}]},)"
        R"({"name":"bang_bang","layout":0,"controller_data":[]}],"runs":[{"number":3,)"
        R"("start_time":1798500000,"controller":"firmware_pid","layout":22681,)"
        R"("hold_below_C":0.5,"settings":{"Kp":0.1,"Ki":0.0001,"Kd_rising":30,"Kd_falling":10,)"
        R"("deriv_window_s":30,"integral_band_C":3},"pieces":[{"start_s":0,"T_C":55,)"
        R"("rate_C_per_h":0},{"start_s":14400,"T_C":55,"rate_C_per_h":-0.3},{"start_s":106800,)"
        R"("T_C":47.3,"rate_C_per_h":0},{"start_s":114000,"T_C":47.3,"rate_C_per_h":0}]}]})",
        text.c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_a_plan_comes_back_the_same);
    RUN_TEST(test_sizes);
    RUN_TEST(test_something_else_is_not_a_record);
    RUN_TEST(test_a_plan_for_another_firmware_is_refused);
    RUN_TEST(test_the_last_8_runs_are_kept);
    RUN_TEST(test_a_change_replaces_the_record);
    RUN_TEST(test_old_records_make_room);
    RUN_TEST(test_only_the_runs_of_a_download_are_sent);
    RUN_TEST(test_tables_of_all_controllers);
    RUN_TEST(test_packing_all_types);
    RUN_TEST(test_the_code_changes_with_the_table);
    RUN_TEST(test_json_is_the_same_as_in_python);
    return UNITY_END();
}
