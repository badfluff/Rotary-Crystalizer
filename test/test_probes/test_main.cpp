// Runs on the PC: pio test -e native
#include <bathcore/probes.hpp>
#include <unity.h>

#include <cmath>
#include <cstdint>

using namespace bath;

void setUp() {}
void tearDown() {}

static ProbeAddress probe(std::uint8_t number) {
    ProbeAddress a = {0x28, number, 2, 3, 4, 5, 6, 0};
    a[7] = crc8(a.data(), 7);
    return a;
}
static const ProbeAddress A = probe(1), B = probe(2), C = probe(3), D = probe(4);

static ProbeRoles three_probes() {
    ProbeRoles roles;
    roles.assign(A, Role::water, 0.1f);
    roles.assign(B, Role::tote, 0.2f);
    roles.assign(C, Role::room, 0.3f);
    return roles;
}

static void test_crc_matches_the_data_sheet_example() {
    const std::uint8_t rom[] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00};  // Maxim note 27
    TEST_ASSERT_EQUAL_HEX8(0xA2, crc8(rom, 7));
}

static void test_address_text_round_trip() {
    ProbeAddress back{};
    TEST_ASSERT_TRUE(parse_address(to_text(A).text, back));
    TEST_ASSERT_TRUE(back == A);
}

static void test_bad_addresses_are_refused() {
    ProbeAddress out{};
    TEST_ASSERT_FALSE(parse_address("", out));
    TEST_ASSERT_FALSE(parse_address("28", out));
    TEST_ASSERT_FALSE(parse_address("zz01020304050607", out));
    AddressText typo = to_text(A);
    typo.text[5] = typo.text[5] == '0' ? '1' : '0';
    TEST_ASSERT_FALSE(parse_address(typo.text, out));
    TEST_ASSERT_FALSE(parse_address("0000000000000000", out));  // checksum fits, family doesn't
}

static void test_roles_follow_the_address() {
    const ProbeRoles roles = three_probes();
    TEST_ASSERT_TRUE(roles[Role::water].address == A);
    TEST_ASSERT_EQUAL_INT(1, roles.role_of(B));
    TEST_ASSERT_EQUAL_INT(-1, roles.role_of(D));
    TEST_ASSERT_EQUAL_FLOAT(0.3f, roles[Role::room].offset_C);
}

static void test_moving_a_probe_empties_its_old_role() {
    ProbeRoles roles = three_probes();
    TEST_ASSERT_TRUE(roles.assign(B, Role::water, 0.2f));
    TEST_ASSERT_TRUE(roles[Role::water].address == B);
    TEST_ASSERT_FALSE(roles[Role::tote].assigned);
    TEST_ASSERT_EQUAL_INT(-1, roles.role_of(A));  // replaced
    TEST_ASSERT_TRUE(roles.is_valid());
}

static void test_bad_assignments_change_nothing() {
    ProbeRoles roles = three_probes();
    ProbeAddress broken = D;
    broken[3] ^= 1;
    TEST_ASSERT_FALSE(roles.assign(broken, Role::water, 0));
    TEST_ASSERT_FALSE(roles.assign(D, Role::water, 5.1f));
    TEST_ASSERT_FALSE(roles.assign(D, Role::water, NAN));
    TEST_ASSERT_TRUE(roles[Role::water].address == A);
}

static void test_role_names() {
    Role role = Role::water;
    TEST_ASSERT_TRUE(parse_role("room", role));
    TEST_ASSERT_TRUE(role == Role::room);
    TEST_ASSERT_FALSE(parse_role("bath", role));
}

static void test_missing_probe_is_not_a_temperature() {
    ProbeFilter filter;
    TEST_ASSERT_FALSE(filter.accept(-127));
    TEST_ASSERT_FALSE(filter.accept(NAN));
    TEST_ASSERT_TRUE(filter.accept(20));
}

static void test_85_right_after_power_up_is_ignored() {
    ProbeFilter filter;
    TEST_ASSERT_FALSE(filter.accept(85));
    TEST_ASSERT_TRUE(filter.accept(40));
    TEST_ASSERT_FALSE(filter.accept(85));
    TEST_ASSERT_TRUE(filter.accept(84.9375f));  // really getting there
    TEST_ASSERT_TRUE(filter.accept(85));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_crc_matches_the_data_sheet_example);
    RUN_TEST(test_address_text_round_trip);
    RUN_TEST(test_bad_addresses_are_refused);
    RUN_TEST(test_roles_follow_the_address);
    RUN_TEST(test_moving_a_probe_empties_its_old_role);
    RUN_TEST(test_bad_assignments_change_nothing);
    RUN_TEST(test_role_names);
    RUN_TEST(test_missing_probe_is_not_a_temperature);
    RUN_TEST(test_85_right_after_power_up_is_ignored);
    return UNITY_END();
}
