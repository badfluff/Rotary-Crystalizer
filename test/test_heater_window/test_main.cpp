// Runs on the PC: pio test -e native
#include <bathcore/heater_window.hpp>
#include <unity.h>

#include <cmath>
#include <cstdint>
#include <initializer_list>

using bath::HeaterWindow;

void setUp() {}
void tearDown() {}

// Milliseconds the relay is on between two times, checked every millisecond.
static int on_time_ms(HeaterWindow& window, std::uint32_t from, int duration) {
    int on = 0;
    for (int i = 0; i < duration; ++i) {
        const std::uint32_t now = from + static_cast<std::uint32_t>(i);
        window.advance(now);
        on += window.on_at(now);
    }
    return on;
}

static void test_on_time_matches_power() {
    for (float duty : {0.0f, 0.25f, 0.5f, 1.0f}) {
        HeaterWindow window(2000);
        window.start(0);
        window.set_duty(duty);
        TEST_ASSERT_EQUAL_INT(static_cast<int>(duty * 10000), on_time_ms(window, 0, 10000));
    }
}

static void test_on_part_comes_first() {
    HeaterWindow window(2000);
    window.start(100);
    window.set_duty(0.25f);
    TEST_ASSERT_TRUE(window.on_at(100));
    TEST_ASSERT_TRUE(window.on_at(599));
    TEST_ASSERT_FALSE(window.on_at(600));
    TEST_ASSERT_FALSE(window.advance(2099));
    TEST_ASSERT_FALSE(window.on_at(2099));
    TEST_ASSERT_TRUE(window.advance(2100));
    TEST_ASSERT_TRUE(window.on_at(2100));
}

static void test_starts_off() {
    HeaterWindow window(2000);
    TEST_ASSERT_EQUAL_INT(0, on_time_ms(window, 0, 4000));
}

static void test_power_is_limited() {
    HeaterWindow window(2000);
    window.set_duty(1.5f);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, window.duty());
    window.set_duty(-0.5f);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, window.duty());
}

static void test_invalid_number_means_off() {
    HeaterWindow window(2000);
    window.set_duty(1.0f);
    window.set_duty(NAN);
    TEST_ASSERT_EQUAL_INT(0, on_time_ms(window, 0, 4000));
}

static void test_keeps_its_rhythm_after_a_delay() {
    HeaterWindow window(2000);
    window.start(0);
    window.set_duty(0.5f);
    TEST_ASSERT_TRUE(window.on_at(0));
    TEST_ASSERT_TRUE(window.advance(6500));  // 3 periods missed; the 4th began at 6000
    TEST_ASSERT_TRUE(window.on_at(6500));
    TEST_ASSERT_FALSE(window.on_at(7000));
    TEST_ASSERT_FALSE(window.on_at(8500));  // late: off until the next advance()
    TEST_ASSERT_TRUE(window.advance(8000));
}

static void test_millisecond_counter_overflow() {
    const std::uint32_t start = UINT32_MAX - 2999;  // the counter passes 0 after 3 s
    HeaterWindow window(2000);
    window.start(start);
    window.set_duty(0.5f);
    TEST_ASSERT_EQUAL_INT(5000, on_time_ms(window, start, 10000));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_on_time_matches_power);
    RUN_TEST(test_on_part_comes_first);
    RUN_TEST(test_starts_off);
    RUN_TEST(test_power_is_limited);
    RUN_TEST(test_invalid_number_means_off);
    RUN_TEST(test_keeps_its_rhythm_after_a_delay);
    RUN_TEST(test_millisecond_counter_overflow);
    return UNITY_END();
}
