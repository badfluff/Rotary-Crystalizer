// Runs on the PC: pio test -e native
#include <bathcore/controller_data.hpp>
#include <bathcore/flash_log.hpp>
#include <bathcore/log_pace.hpp>
#include <unity.h>

#include <cstdio>
#include <random>
#include <vector>

using namespace bath;

void setUp() {}
void tearDown() {}

struct PowerCut {};

// Behaves like flash memory: erasing sets all bits, and writing can only clear them. The power can
// fail after any number of bytes, and an interrupted erase leaves random bits.
struct FakeFlash {
    std::vector<std::uint8_t> bytes;
    long left = -1;  // bytes until the power fails, -1 for never
    std::mt19937 random{1};
    int erases = 0;

    explicit FakeFlash(int blocks) : bytes(blocks * 4096, 0xFF) {}

    std::uint32_t size() const { return static_cast<std::uint32_t>(bytes.size()); }
    void read(std::uint32_t address, void* to, std::uint32_t n) const {
        std::memcpy(to, &bytes.at(address), n);
        (void)bytes.at(address + n - 1);
    }
    void write(std::uint32_t address, const void* from, std::uint32_t n) {
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint8_t value = static_cast<const std::uint8_t*>(from)[i];
            if (left == 0) {
                bytes.at(address + i) &= value | static_cast<std::uint8_t>(random());  // half done
                throw PowerCut();
            }
            if (left > 0) --left;
            bytes.at(address + i) &= value;
        }
    }
    void erase(std::uint32_t address) {
        TEST_ASSERT_EQUAL_UINT32(0, address % 4096);
        ++erases;
        for (std::uint32_t i = 0; i < 4096; ++i) {
            if (left == 0) {
                for (std::uint32_t j = i; j < 4096; ++j) {
                    bytes[address + j] |= static_cast<std::uint8_t>(random());
                }
                throw PowerCut();
            }
            // An erase takes about as long as writing 50 entries.
            if (left > 0 && i % 3 == 0) --left;
            bytes[address + i] = 0xFF;
        }
    }
};
using Log = FlashLog<FakeFlash>;

static LogEntry entry_with(std::uint32_t value) {
    LogEntry entry;
    entry.type = static_cast<std::uint8_t>(EntryType::reading);
    entry.time = value;
    return entry;
}

static void append(Log& log, std::uint32_t value) {
    LogEntry entry = entry_with(value);
    log.append(entry);
}

static void test_empty_log() {
    FakeFlash flash(4);
    Log log(flash);
    log.begin();
    LogEntry entry;
    TEST_ASSERT_EQUAL_UINT32(512, log.capacity());
    TEST_ASSERT_EQUAL_UINT32(0, log.newest());
    TEST_ASSERT_FALSE(log.read(0, entry));
    TEST_ASSERT_FALSE(log.read(1, entry));
}

static void test_entries_come_back() {
    FakeFlash flash(4);
    Log log(flash);
    log.begin();
    for (std::uint32_t i = 1; i <= 200; ++i) append(log, 1000 + i);
    Log again(flash);
    again.begin();
    TEST_ASSERT_EQUAL_UINT32(200, again.newest());
    TEST_ASSERT_EQUAL_UINT32(1, again.oldest(again.newest()));
    for (std::uint32_t i = 1; i <= 200; ++i) {
        LogEntry entry;
        TEST_ASSERT_TRUE(again.read(i, entry));
        TEST_ASSERT_EQUAL_UINT32(1000 + i, entry.time);
    }
}

static void test_the_oldest_entries_are_overwritten() {
    FakeFlash flash(4);
    Log log(flash);
    log.begin();
    for (std::uint32_t i = 1; i <= 5000; ++i) {
        append(log, i);
        // Everything it promises is there, and at least 3 of the 4 blocks are kept.
        const std::uint32_t oldest = log.oldest(log.newest());
        LogEntry entry;
        TEST_ASSERT_TRUE(log.read(oldest, entry));
        TEST_ASSERT_TRUE(oldest == 1 || !log.read(oldest - 1, entry));
        if (i > 512) TEST_ASSERT_TRUE(log.newest() - oldest + 1 > 3 * 128);
    }
    TEST_ASSERT_EQUAL_INT(5000 / 128 + 1, flash.erases);  // spread evenly
}

static void test_old_data_in_the_flash_is_not_an_entry() {
    FakeFlash flash(4);
    for (auto& byte : flash.bytes) byte = static_cast<std::uint8_t>(flash.random());
    Log log(flash);
    log.begin();
    TEST_ASSERT_EQUAL_UINT32(0, log.newest());
    append(log, 7);
    LogEntry entry;
    TEST_ASSERT_TRUE(log.read(1, entry));
    TEST_ASSERT_EQUAL_UINT32(7, entry.time);
}

static void test_a_full_block_is_continued_in_the_next() {
    for (std::uint32_t count : {127u, 128u, 129u, 512u, 513u}) {
        FakeFlash flash(4);
        Log log(flash);
        log.begin();
        for (std::uint32_t i = 1; i <= count; ++i) append(log, i);
        Log again(flash);
        again.begin();
        TEST_ASSERT_EQUAL_UINT32(count, again.newest());
    }
}

// The promise of this file: a power cut costs at most the entry that was being written.
static void test_1000_power_cuts() {
    FakeFlash flash(4);
    std::mt19937 random(2);
    std::vector<std::uint32_t> written(1, 0);  // by number: the value, or 0 if it was cut off
    std::uint32_t value = 0;
    int damaged = 0;
    for (int cut = 0; cut < 1000; ++cut) {
        Log log(flash);
        log.begin();
        TEST_ASSERT_TRUE(log.newest() + 1 >= written.size());      // no number is used twice
        TEST_ASSERT_TRUE(log.newest() + 1 <= written.size() + 1);  // and at most one is lost
        if (log.newest() + 1 > written.size()) {
            written.push_back(0);
            ++damaged;
        }
        for (std::uint32_t n = log.oldest(log.newest()); n <= log.newest(); ++n) {
            LogEntry entry;
            const bool there = log.read(n, entry);
            if (written[n] == 0) continue;
            // A cut during an erase can take the oldest block, which was about to go anyway.
            if (!there) TEST_ASSERT_TRUE(log.newest() % 128 == 0 && n + 512 <= log.newest() + 128);
            else TEST_ASSERT_EQUAL_UINT32(written[n], entry.time);
        }
        flash.left = static_cast<long>(random() % 12000);
        try {
            for (;;) {
                append(log, ++value);
                written.push_back(value);
            }
        } catch (const PowerCut&) {
            flash.left = -1;
        }
    }
    TEST_ASSERT_TRUE(written.size() > 50000);  // it went round about 100 times
    TEST_ASSERT_TRUE(damaged > 300);
}

static void test_numbers_are_scaled_and_limited() {
    TEST_ASSERT_EQUAL_INT(40 * 256 + 16, to_int16(40.0625, 256));
    TEST_ASSERT_EQUAL_INT(-3, to_int16(-0.01, 256));
    TEST_ASSERT_EQUAL_INT(32767, to_int16(100, 1000));
    TEST_ASSERT_EQUAL_INT(-32767, to_int16(-100, 1000));
    TEST_ASSERT_EQUAL_INT(ReadingData::kMissing, to_int16(NAN, 256));
}

// tools/test_bath_log.py decodes the same bytes. If this test fails, the format has changed:
// change both, and the start value of the checksum.
static void test_format_is_the_same_as_in_python() {
    LogEntry entry;
    entry.number = 48210;
    entry.time = 1798500000;
    entry.boot = 14;
    entry.run = 3;
    entry.type = static_cast<std::uint8_t>(EntryType::reading);
    entry.flags = reading_flags(Mode::running, Fault::none, true) | LogEntry::kClockSet;
    ReadingData data{to_int16(40.0625, 256), to_int16(25.5, 256),       to_int16(NAN, 256),
                     to_int16(45, 256),      to_int16(0.4321, 10000), {}};
    const bathsim::ControllerApi& pid = *find_controller("firmware_pid");
    const double telemetry[] = {0.494, -0.05, 0.01, 7};
    pack_controller_data(pid, data_table(pid), telemetry, data.controller_data);
    entry.set(data);
    entry.close();
    char hex[65];
    std::uint8_t bytes[32];
    std::memcpy(bytes, &entry, 32);
    for (int i = 0; i < 32; ++i) std::snprintf(hex + 2 * i, 3, "%02x", bytes[i]);
    TEST_ASSERT_EQUAL_STRING("52bc0000a0ee326b0e0003000107f7a4102880190080002de110ee01ceff0a00", hex);
}

// Counts what is kept of `seconds` readings.
static int kept(LogPace& pace, double uncollected_s, int seconds, Mode mode = Mode::running) {
    int n = 0;
    for (int i = 0; i < seconds; ++i) n += pace.keep(uncollected_s, mode, Fault::none, true, 45);
    return n;
}

static void test_logging_slows_down_when_nobody_collects() {
    LogPace pace;
    TEST_ASSERT_EQUAL_INT(1000, kept(pace, 0, 1000));
    TEST_ASSERT_EQUAL_INT(1000, kept(pace, 3 * 3600 - 1, 1000));
    TEST_ASSERT_EQUAL_INT(100, kept(pace, 3 * 3600, 1000));
    TEST_ASSERT_EQUAL_INT(1000, kept(pace, 5, 1000));  // the server is back
}

static void test_changes_are_kept_even_when_logging_is_slow() {
    LogPace pace;
    kept(pace, 1e5, 13);
    TEST_ASSERT_TRUE(pace.keep(1e5, Mode::fault, Fault::too_hot, true, 0));
    TEST_ASSERT_FALSE(pace.keep(1e5, Mode::fault, Fault::too_hot, true, 0));
    TEST_ASSERT_TRUE(pace.keep(1e5, Mode::fault, Fault::too_hot, false, 0));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_empty_log);
    RUN_TEST(test_entries_come_back);
    RUN_TEST(test_the_oldest_entries_are_overwritten);
    RUN_TEST(test_old_data_in_the_flash_is_not_an_entry);
    RUN_TEST(test_a_full_block_is_continued_in_the_next);
    RUN_TEST(test_1000_power_cuts);
    RUN_TEST(test_numbers_are_scaled_and_limited);
    RUN_TEST(test_format_is_the_same_as_in_python);
    RUN_TEST(test_logging_slows_down_when_nobody_collects);
    RUN_TEST(test_changes_are_kept_even_when_logging_is_slow);
    return UNITY_END();
}
