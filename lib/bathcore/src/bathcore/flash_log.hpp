// A log in flash memory that overwrites its oldest entries and survives a power cut at any moment.
//
// Flash can only be erased in blocks of 4096 bytes, which hold 128 entries. Entry number n always
// has the same place, so any entry can be found without searching. A block is erased just before
// its first entry is written.
//
// After a power cut, the entry that was being written can be damaged. Its checksum shows that, and
// its number stays unused.
#pragma once

#include <bathcore/log_entry.hpp>

namespace bath {

// `Flash` needs: std::uint32_t size(); void read(address, void*, size);
// void write(address, const void*, size); void erase(address), for the block that starts there.
template <class Flash>
class FlashLog {
public:
    static constexpr std::uint32_t kBlock = 4096;
    static constexpr std::uint32_t kPerBlock = kBlock / sizeof(LogEntry);

    explicit FlashLog(Flash& flash) : flash_(flash) {}

    // Finds the newest entry. Call once, before everything else.
    void begin() {
        capacity_ = flash_.size() / kBlock * kPerBlock;
        std::uint32_t newest = 0;
        for (std::uint32_t slot = 0; slot < capacity_; slot += kPerBlock) {
            // Any valid entry of a block tells how new the block is. Usually that is the first.
            LogEntry entry;
            for (std::uint32_t i = 0; i < kPerBlock; ++i) {
                if (read_slot(slot + i, entry)) {
                    if (entry.number > newest) newest = entry.number;
                    break;
                }
            }
        }
        if (newest == 0) {
            next_ = 1;
            return;
        }
        // Go on after the last place in this block that has ever been written, damaged or not.
        const std::uint32_t block_first = (newest - 1) / kPerBlock * kPerBlock + 1;
        next_ = block_first + kPerBlock;
        while (next_ > block_first && is_blank(slot_of(next_ - 1))) --next_;
    }

    // Gives the entry its number and writes it.
    void append(LogEntry& entry) {
        const std::uint32_t slot = slot_of(next_);
        if (slot % kPerBlock == 0) flash_.erase(slot * sizeof(LogEntry));
        entry.number = next_;
        entry.close();
        flash_.write(slot * sizeof(LogEntry), &entry, sizeof(entry));
        ++next_;
    }

    // False if the entry was never written, is damaged, or has been overwritten.
    bool read(std::uint32_t number, LogEntry& entry) {
        return number > 0 && read_slot(slot_of(number), entry) && entry.number == number;
    }

    std::uint32_t capacity() const { return capacity_; }
    std::uint32_t newest() const { return next_ - 1; }  // 0 if the log is empty

    // The first number that can still be there, when `newest` is the last.
    std::uint32_t oldest(std::uint32_t newest) const {
        const std::uint32_t after_block = (newest + kPerBlock - 1) / kPerBlock * kPerBlock;
        return after_block > capacity_ ? after_block - capacity_ + 1 : 1;
    }

private:
    std::uint32_t slot_of(std::uint32_t number) const { return (number - 1) % capacity_; }

    bool read_slot(std::uint32_t slot, LogEntry& entry) {
        flash_.read(slot * sizeof(LogEntry), &entry, sizeof(entry));
        return entry.is_valid() && entry.number > 0 && slot_of(entry.number) == slot;
    }

    bool is_blank(std::uint32_t slot) {
        std::uint8_t bytes[sizeof(LogEntry)];
        flash_.read(slot * sizeof(LogEntry), bytes, sizeof(bytes));
        for (std::uint8_t byte : bytes) {
            if (byte != 0xFF) return false;
        }
        return true;
    }

    Flash& flash_;
    std::uint32_t capacity_ = 0;
    std::uint32_t next_ = 1;
};

}  // namespace bath
