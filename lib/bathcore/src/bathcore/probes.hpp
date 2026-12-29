// Which DS18B20 measures what. Every probe has a fixed 8-byte address, so a probe keeps its role
// and offset however the wires are plugged in and whichever other probes are missing.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace bath {

using ProbeAddress = std::array<std::uint8_t, 8>;

enum class Role { water, tote, room };
constexpr int kRoles = 3;
constexpr const char* kRoleNames[kRoles] = {"water", "tote", "room"};

inline bool parse_role(const char* text, Role& role) {
    for (int i = 0; i < kRoles; ++i) {
        if (std::strcmp(text, kRoleNames[i]) == 0) {
            role = static_cast<Role>(i);
            return true;
        }
    }
    return false;
}

// The checksum of the 1-Wire bus (CRC-8 of Dallas/Maxim). The last byte of an address is the
// checksum of the other seven.
inline std::uint8_t crc8(const std::uint8_t* data, int size) {
    std::uint8_t crc = 0;
    for (int i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = crc & 1 ? (crc >> 1) ^ 0x8C : crc >> 1;
    }
    return crc;
}

// A DS18B20 address: the family number 0x28 first, and a matching checksum.
inline bool is_ds18b20(const ProbeAddress& a) { return a[0] == 0x28 && crc8(a.data(), 7) == a[7]; }

// The address as 16 hexadecimal digits.
struct AddressText {
    char text[17];
};
inline AddressText to_text(const ProbeAddress& address) {
    constexpr char digits[] = "0123456789abcdef";
    AddressText out{};
    for (int i = 0; i < 8; ++i) {
        out.text[2 * i] = digits[address[i] >> 4];
        out.text[2 * i + 1] = digits[address[i] & 15];
    }
    return out;
}

// Reads such a text back. Refuses anything that isn't a DS18B20 address.
inline bool parse_address(const char* text, ProbeAddress& address) {
    if (std::strlen(text) != 16) return false;
    ProbeAddress result{};
    for (int i = 0; i < 16; ++i) {
        const char c = text[i];
        int digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return false;
        result[i / 2] = static_cast<std::uint8_t>(result[i / 2] << 4 | digit);
    }
    if (!is_ds18b20(result)) return false;
    address = result;
    return true;
}

// The probe in each role, and its offset. Plain data, so it can be saved as it is.
class ProbeRoles {
public:
    struct Entry {
        ProbeAddress address{};
        float offset_C = 0;  // added to the raw reading
        bool assigned = false;
    };
    static constexpr float kMaxOffset_C = 5;

    const Entry& operator[](Role role) const { return entries_[static_cast<int>(role)]; }

    // Gives a probe a role. It leaves its previous role, and replaces the probe that had this one.
    // Returns false and changes nothing if the address or offset can't be right.
    bool assign(const ProbeAddress& address, Role role, float offset_C) {
        if (!is_ds18b20(address) || !(std::fabs(offset_C) <= kMaxOffset_C)) return false;
        unassign(address);
        entries_[static_cast<int>(role)] = {address, offset_C, true};
        return true;
    }

    void unassign(const ProbeAddress& address) {
        for (Entry& e : entries_) {
            if (e.assigned && e.address == address) e = {};
        }
    }

    // The role of a probe, or -1 if it has none.
    int role_of(const ProbeAddress& address) const {
        for (int i = 0; i < kRoles; ++i) {
            if (entries_[i].assigned && entries_[i].address == address) return i;
        }
        return -1;
    }

    // For settings that were read from storage.
    bool is_valid() const {
        for (int i = 0; i < kRoles; ++i) {
            const Entry& e = entries_[i];
            if (!e.assigned) continue;
            if (!is_ds18b20(e.address) || !(std::fabs(e.offset_C) <= kMaxOffset_C)) return false;
            if (role_of(e.address) != i) return false;  // one probe in two roles
        }
        return true;
    }

private:
    std::array<Entry, kRoles> entries_{};
};

// Decides whether to believe a raw reading. Use one for each probe.
class ProbeFilter {
public:
    bool accept(float raw_C) {
        if (!(raw_C >= -55 && raw_C <= 125)) return false;  // -127 means "no answer"
        // A DS18B20 reports exactly 85 °C when it has just been powered up and hasn't measured yet.
        if (raw_C == 85 && !(have_last_ && std::fabs(raw_C - last_C_) < 5)) return false;
        last_C_ = raw_C;
        have_last_ = true;
        return true;
    }

private:
    float last_C_ = 0;
    bool have_last_ = false;
};

}  // namespace bath
