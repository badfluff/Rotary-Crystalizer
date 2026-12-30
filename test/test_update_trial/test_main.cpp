// Runs on the PC: pio test -e native
#include <bathcore/update_trial.hpp>
#include <unity.h>

using bath::UpdateTrial;
using Verdict = bath::UpdateTrial::Verdict;

void setUp() {}
void tearDown() {}

// The first second in which it is decided. `works` says when everything is fine.
template <class Works>
static int decided_at(Works works, Verdict& verdict) {
    UpdateTrial trial;
    for (int t = 0; t < 1000; ++t) {
        verdict = trial.check(t, works(t));
        if (verdict != Verdict::wait) return t;
    }
    return -1;
}

static void test_working_firmware_is_kept() {
    Verdict verdict;
    TEST_ASSERT_EQUAL_INT(38, decided_at([](int t) { return t >= 8; }, verdict));
    TEST_ASSERT_TRUE(verdict == Verdict::keep);
}

static void test_it_must_work_without_a_break() {
    Verdict verdict;
    TEST_ASSERT_EQUAL_INT(51, decided_at([](int t) { return t != 20; }, verdict));
    TEST_ASSERT_TRUE(verdict == Verdict::keep);
}

static void test_firmware_without_wifi_goes_back() {
    Verdict verdict;
    TEST_ASSERT_EQUAL_INT(300, decided_at([](int) { return false; }, verdict));
    TEST_ASSERT_TRUE(verdict == Verdict::go_back);
    TEST_ASSERT_EQUAL_INT(300, decided_at([](int t) { return t % 20 != 0; }, verdict));
    TEST_ASSERT_TRUE(verdict == Verdict::go_back);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_working_firmware_is_kept);
    RUN_TEST(test_it_must_work_without_a_break);
    RUN_TEST(test_firmware_without_wifi_goes_back);
    return UNITY_END();
}
