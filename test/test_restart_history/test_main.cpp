// Runs on the PC: pio test -e native
#include <bathcore/restart_history.hpp>
#include <unity.h>

#include <initializer_list>

using namespace bath;

void setUp() {}
void tearDown() {}

static void test_note_is_only_valid_after_closing() {
    AliveNote note;
    TEST_ASSERT_FALSE(note.is_valid());
    note.uptime_s = 3600;
    note.close();
    TEST_ASSERT_TRUE(note.is_valid());
    note.uptime_s = 3601;
    TEST_ASSERT_FALSE(note.is_valid());
}

static void test_random_memory_is_not_a_note() {
    AliveNote note;
    note.uptime_s = 0x5A5A5A5A;
    note.lowest_memory = 0x12345678;
    note.clock = 0xFFFFFFFF;
    note.seal = 0xDEADBEEF;
    TEST_ASSERT_FALSE(note.is_valid());
}

static void test_newest_restart_comes_first() {
    RestartHistory history;
    TEST_ASSERT_EQUAL_INT(0, history.count());
    for (int reason = 1; reason <= 3; ++reason) {
        Restart restart;
        restart.reason = static_cast<std::uint8_t>(reason);
        history.add(restart);
    }
    TEST_ASSERT_EQUAL_INT(3, history.count());
    TEST_ASSERT_EQUAL_INT(3, history.newest(0).reason);
    TEST_ASSERT_EQUAL_INT(1, history.newest(2).reason);
}

static void test_only_the_last_ten_are_kept() {
    RestartHistory history;
    for (int reason = 1; reason <= 25; ++reason) {
        Restart restart;
        restart.reason = static_cast<std::uint8_t>(reason);
        history.add(restart);
    }
    TEST_ASSERT_EQUAL_INT(25, static_cast<int>(history.total()));
    TEST_ASSERT_EQUAL_INT(10, history.count());
    TEST_ASSERT_EQUAL_INT(25, history.newest(0).reason);
    TEST_ASSERT_EQUAL_INT(16, history.newest(9).reason);
}

static RestartHistory after(std::initializer_list<Restart> restarts) {
    RestartHistory history;
    for (const Restart& restart : restarts) history.add(restart);
    return history;
}

static Restart ended_by(int reason, std::uint32_t uptime_s, bool exact = true) {
    Restart restart;
    restart.reason = static_cast<std::uint8_t>(reason);
    restart.exact = exact;
    restart.before.uptime_s = uptime_s;
    return restart;
}

static void test_three_quick_crashes_are_noticed() {
    const int panic = 4, watchdog = 6, power_on = 1;
    // The time before the first crash doesn't matter.
    TEST_ASSERT_TRUE(after({ended_by(panic, 90000), ended_by(watchdog, 300), ended_by(panic, 300)})
                         .keeps_crashing());
    TEST_ASSERT_FALSE(after({ended_by(panic, 5), ended_by(panic, 301), ended_by(panic, 300)})
                          .keeps_crashing());
    TEST_ASSERT_FALSE(after({ended_by(panic, 5), ended_by(panic, 5)}).keeps_crashing());
    // Someone unplugged it and plugged it in again.
    TEST_ASSERT_FALSE(after({ended_by(panic, 5), ended_by(panic, 5), ended_by(panic, 5),
                             ended_by(power_on, 5)})
                          .keeps_crashing());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_note_is_only_valid_after_closing);
    RUN_TEST(test_random_memory_is_not_a_note);
    RUN_TEST(test_newest_restart_comes_first);
    RUN_TEST(test_only_the_last_ten_are_kept);
    RUN_TEST(test_three_quick_crashes_are_noticed);
    return UNITY_END();
}
