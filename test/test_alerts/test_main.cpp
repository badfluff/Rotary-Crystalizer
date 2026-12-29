// Runs on the PC: pio test -e native
#include <bathcore/alerts.hpp>
#include <unity.h>

using namespace bath;

void setUp() {}
void tearDown() {}

struct Rig {
    AlertWatch watch;
    AlertQueue queue;
    AlertWatch::Now now;
    double t = 0;

    // Returns how many alerts came in this time.
    int seconds(int n) {
        const int before = queue.size();
        for (int i = 0; i < n; ++i) watch.check(t += 1, now, queue);
        return queue.size() - before;
    }
};

static void test_a_hold_is_told_once() {
    Rig rig;
    rig.now.mode = Mode::running;
    TEST_ASSERT_EQUAL_INT(0, rig.seconds(100));
    rig.now.hold = Hold::by_hand;
    TEST_ASSERT_EQUAL_INT(0, rig.seconds(100));
    rig.now.hold = Hold::too_cold;
    rig.now.water_C = 37.4375;
    rig.now.recipe_C = 38;
    TEST_ASSERT_EQUAL_INT(1, rig.seconds(1000));
    unsigned id;
    TEST_ASSERT_EQUAL_STRING(
        "The water is at 37.44 °C, but the recipe is at 38.00 °C. It stays at this temperature "
        "until you choose how to go on.",
        rig.queue.oldest(id).text.c_str());
    rig.now.hold = Hold::none;
    rig.seconds(1);
    rig.now.hold = Hold::too_cold;
    TEST_ASSERT_EQUAL_INT(1, rig.seconds(1));
}

static void test_a_fault_is_told() {
    Rig rig;
    rig.now.mode = Mode::fault;
    rig.now.fault = Fault::crashes;
    rig.now.water_C = NAN;  // nothing was read yet
    TEST_ASSERT_EQUAL_INT(1, rig.seconds(1000));
}

static void test_short_problems_are_not_told() {
    Rig rig;
    rig.now.mode = Mode::running;
    rig.now.water_valid = false;
    TEST_ASSERT_EQUAL_INT(0, rig.seconds(60));
    rig.now.water_valid = true;
    rig.seconds(1);
    rig.now.water_valid = false;
    TEST_ASSERT_EQUAL_INT(0, rig.seconds(60));
    TEST_ASSERT_EQUAL_INT(1, rig.seconds(1000));
    rig.now.plate_power = false;
    TEST_ASSERT_EQUAL_INT(0, rig.seconds(300));
    TEST_ASSERT_EQUAL_INT(1, rig.seconds(1000));
}

static void test_nothing_is_told_while_nothing_runs() {
    Rig rig;
    rig.now.water_valid = false;
    rig.now.plate_power = false;
    TEST_ASSERT_EQUAL_INT(0, rig.seconds(1000));
}

static void test_messages_wait_in_order() {
    AlertQueue queue;
    unsigned id, old;
    queue.add({"a", "", 0});
    queue.add({"b", "", 0});
    TEST_ASSERT_EQUAL_STRING("a", queue.oldest(id).title.c_str());
    TEST_ASSERT_EQUAL_STRING("a", queue.oldest(id).title.c_str());  // not sent, so it stays
    queue.sent(id);
    TEST_ASSERT_EQUAL_STRING("b", queue.oldest(id).title.c_str());
    // While b is being sent, so many others come that it is dropped. The next one isn't lost.
    for (int i = 0; i < 10; ++i) queue.add({std::to_string(i), "", 0});
    TEST_ASSERT_EQUAL_INT(10, queue.size());
    queue.sent(id);
    TEST_ASSERT_EQUAL_STRING("0", queue.oldest(old).title.c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_a_hold_is_told_once);
    RUN_TEST(test_a_fault_is_told);
    RUN_TEST(test_short_problems_are_not_told);
    RUN_TEST(test_nothing_is_told_while_nothing_runs);
    RUN_TEST(test_messages_wait_in_order);
    return UNITY_END();
}
