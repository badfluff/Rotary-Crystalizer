#include "RunStore.hpp"

#include <Preferences.h>
#include <time.h>

static const char *STORE = "runs"; // area in the settings flash
static const char *NUMBER_KEY = "last";

static String key(int slot) { return "run" + String(slot); }

bool RunStore::Flash::save(int slot, const std::vector<uint8_t> &bytes) {
  Preferences store;
  if (!store.begin(STORE, false)) {
    return false;
  }
  // Writes the new one before it removes the old one, so a power cut can't leave half of it.
  const bool saved = store.putBytes(key(slot).c_str(), bytes.data(), bytes.size()) == bytes.size();
  store.end();
  return saved;
}

std::vector<uint8_t> RunStore::Flash::load(int slot) {
  std::vector<uint8_t> bytes;
  Preferences store;
  if (store.begin(STORE, true)) {
    if (store.isKey(key(slot).c_str())) {
      bytes.resize(store.getBytesLength(key(slot).c_str()));
      bytes.resize(store.getBytes(key(slot).c_str(), bytes.data(), bytes.size()));
    }
    store.end();
  }
  return bytes;
}

void RunStore::Flash::remove(int slot) {
  Preferences store;
  if (store.begin(STORE, false)) {
    if (store.isKey(key(slot).c_str())) {
      store.remove(key(slot).c_str());
    }
    store.end();
  }
}

uint16_t RunStore::newNumber() {
  Preferences store;
  store.begin(STORE, false);
  uint16_t number = store.getUShort(NUMBER_KEY, 0) + 1;
  number = number == 0 ? 1 : number; // 0 means no run
  store.putUShort(NUMBER_KEY, number);
  store.end();
  return number;
}

bool RunStore::save(const bath::RunPlan &plan, uint32_t nextEntry) {
  const time_t now = time(nullptr);
  return _records.save(bath::RunRecord(plan, now > 1700000000 ? now : 0, nextEntry));
}

bool RunStore::update(const bath::RunPlan &plan) {
  bath::RunRecord old;
  if (!_records.load(plan.number, old)) {
    return false;
  }
  return _records.save(bath::RunRecord(plan, old.head.start_time, old.head.first_entry));
}

bath::Plan RunStore::plan(uint16_t number) const {
  bath::RunRecord record;
  return _records.load(number, record) ? record.plan() : nullptr;
}
