#pragma once

#include <Arduino.h>
#include <bathcore/run_record.hpp>

/**
 * Keeps what describes the last 8 runs in the ESP32's settings flash (NVS):
 * their controller, settings and recipe. The log only has what happened during
 * them. Any task can use it.
 */
class RunStore {
public:
  /** Call when a new, empty log begins: its numbers don't fit the old records. */
  void clear() { _records.clear(); }

  /** The next number for a run. It is never used again, also after a restart. */
  uint16_t newNumber();

  /** Saves a run that is about to start. `nextEntry` is the number the log's next entry gets. */
  bool save(const bath::RunPlan &plan, uint32_t nextEntry);
  /** Saves it again with other settings or another target. If that fails, the old one stays. */
  bool update(const bath::RunPlan &plan);

  /** The plan of a run, or null if it isn't there or this firmware can't carry it out. */
  bath::Plan plan(uint16_t number) const;

  /** The runs that entries of the log from this number on can belong to. */
  std::vector<bath::RunRecord> since(uint32_t entry) const { return _records.since(entry); }

private:
  // The settings flash, as bath::RunRecords wants it.
  struct Flash {
    bool save(int slot, const std::vector<uint8_t> &bytes);
    std::vector<uint8_t> load(int slot);
    void remove(int slot);
  };
  Flash _flash;
  bath::RunRecords<Flash> _records{_flash};
};
