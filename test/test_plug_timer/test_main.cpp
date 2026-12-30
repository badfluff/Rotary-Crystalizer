// Runs on the PC: pio test -e native
#include <bathcore/plug_timer.hpp>
#include <unity.h>

using namespace bath;

void setUp() {}
void tearDown() {}

// A plug with a countdown, asked every second like in the firmware.
struct Rig {
    PlugTimer timer;
    double t = 0;
    bool reachable = true;
    bool on = false;
    double off_at = 0;
    int orders = 0;

    void seconds(int n, PlugOrder wanted) {
        for (int i = 0; i < n; ++i, ++t) {
            if (on && t >= off_at) on = false;
            const PlugOrder order = timer.next(t, wanted);
            if (order == PlugOrder::none) continue;
            ++orders;
            if (!reachable) continue;
            on = order == PlugOrder::on;
            off_at = t + PlugTimer::kCountdown_s;
            timer.confirm(t, order);
        }
    }
};

static void test_renews_once_a_minute() {
    Rig rig;
    TEST_ASSERT_FALSE(rig.timer.powered(0));
    rig.seconds(3600, PlugOrder::on);
    TEST_ASSERT_TRUE(rig.on);
    TEST_ASSERT_TRUE(rig.timer.powered(rig.t));
    TEST_ASSERT_EQUAL_INT(60, rig.orders);
}

static void test_a_fault_switches_off_at_once() {
    Rig rig;
    rig.seconds(100, PlugOrder::on);
    rig.seconds(1, PlugOrder::off);
    TEST_ASSERT_FALSE(rig.on);
    TEST_ASSERT_FALSE(rig.timer.powered(rig.t));
    rig.seconds(1, PlugOrder::on);  // after the reset
    TEST_ASSERT_TRUE(rig.on);
}

static void test_a_fault_is_sent_until_the_plug_answers() {
    Rig rig;
    rig.seconds(100, PlugOrder::on);
    rig.reachable = false;
    rig.orders = 0;
    rig.seconds(60, PlugOrder::off);
    TEST_ASSERT_EQUAL_INT(12, rig.orders);
    rig.reachable = true;
    rig.seconds(5, PlugOrder::off);
    TEST_ASSERT_FALSE(rig.on);
}

static void test_no_wifi_means_no_power_after_15_minutes() {
    Rig rig;
    rig.seconds(90, PlugOrder::on);  // the last answer comes at 60 s
    rig.reachable = false;
    rig.seconds(60 + 899 - 90, PlugOrder::on);
    TEST_ASSERT_TRUE(rig.on);
    TEST_ASSERT_TRUE(rig.timer.powered(rig.t));
    rig.seconds(2, PlugOrder::on);
    TEST_ASSERT_FALSE(rig.on);
    TEST_ASSERT_FALSE(rig.timer.powered(rig.t));
    rig.reachable = true;
    rig.seconds(6, PlugOrder::on);
    TEST_ASSERT_TRUE(rig.on);
}

static void test_silence_lets_the_countdown_run_out() {
    Rig rig;
    rig.seconds(61, PlugOrder::on);
    rig.seconds(1000, PlugOrder::none);
    TEST_ASSERT_FALSE(rig.on);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_renews_once_a_minute);
    RUN_TEST(test_a_fault_switches_off_at_once);
    RUN_TEST(test_a_fault_is_sent_until_the_plug_answers);
    RUN_TEST(test_no_wifi_means_no_power_after_15_minutes);
    RUN_TEST(test_silence_lets_the_countdown_run_out);
    return UNITY_END();
}
