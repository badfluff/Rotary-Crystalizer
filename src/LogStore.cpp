#include "LogStore.hpp"

#include <ArduinoJson.h>
#include <Preferences.h>
#include <bathcore/run_json.hpp>
#include <esp_random.h>
#include <esp_timer.h>
#include <time.h>

using bath::EntryType;
using bath::LogEntry;

static const char *STORE = "log"; // area in the ESP32's settings flash
static const char *NAME_KEY = "name";
static const char *PLAN_KEY = "plan"; // the last run as JSON

static constexpr uint32_t SAVE_STATE_EVERY_S = 60;

// --- The flash ---

void LogStore::Partition::read(uint32_t address, void *to, uint32_t n) {
  if (esp_partition_read(partition, address, to, n) != ESP_OK) {
    memset(to, 0, n); // not a valid entry
  }
}

// If writing or erasing fails, the entry's checksum shows it later.
void LogStore::Partition::write(uint32_t address, const void *from, uint32_t n) {
  if (esp_partition_write(partition, address, from, n) != ESP_OK) {
    Serial.println("Could not write to the log");
  }
}

void LogStore::Partition::erase(uint32_t address) {
  if (esp_partition_erase_range(partition, address, partition->erase_size) != ESP_OK) {
    Serial.println("Could not erase a part of the log");
  }
}

// --- Called by other tasks ---

static uint32_t uptimeSeconds() { return esp_timer_get_time() / 1000000; }

// The time since 1970, or since the start if the clock isn't set yet.
static void stamp(LogEntry &entry) {
  const time_t now = time(nullptr);
  const bool clockSet = now > 1700000000;
  entry.time = clockSet ? now : uptimeSeconds();
  if (clockSet) {
    entry.flags |= LogEntry::kClockSet;
  }
}

void LogStore::begin(const RestartLog &restarts, Restore restore) {
  _restore = restore;
  _partition.partition = esp_partition_find_first(static_cast<esp_partition_type_t>(0x40),
                                                  ESP_PARTITION_SUBTYPE_ANY, "log");
  if (!_partition.partition) {
    Serial.println("The flash has no place for the log. Upload the firmware over USB once.");
    return;
  }
  _boot = restarts.starts();
  const bath::Restart &last = restarts.latest();
  _start.type = static_cast<uint8_t>(EntryType::start);
  _start.set(bath::StartData{last.reason, last.before.uptime_s, last.before.lowest_memory,
                             last.before.clock});
  stamp(_start);

  _queue = xQueueCreate(32, sizeof(Item)); // half a minute
  // Core 1 like the control task, but far below it.
  xTaskCreatePinnedToCore([](void *self) { static_cast<LogStore *>(self)->loop(); }, "log", 8192,
                          this, 1, nullptr, 1);
}

void LogStore::collected() { _collectedAt_s = uptimeSeconds(); }

void LogStore::add(const ControlTask::Status &s) {
  if (!_queue) {
    return;
  }
  Item item;
  item.entry.type = static_cast<uint8_t>(EntryType::reading);
  item.entry.flags = bath::reading_flags(s.mode, s.fault, s.relayOn);
  item.entry.run = s.plan ? s.plan->number : 0;
  stamp(item.entry);
  item.uptime_s = uptimeSeconds();

  bath::ReadingData data;
  data.water = bath::to_int16(s.waterValid ? s.waterC : NAN, 256);
  data.tote = bath::to_int16(s.toteC, 256);
  data.room = bath::to_int16(s.roomC, 256);
  data.target = bath::to_int16(s.targetC, 256);
  data.duty = bath::to_int16(s.duty, 10000);
  for (int i = 0; i < 3; ++i) {
    data.terms[i] = bath::to_int16(s.terms[i], 1000);
  }
  item.entry.set(data);
  // Signed, because someone may have fetched the log just now.
  const int32_t uncollected = item.uptime_s - _collectedAt_s;
  item.keep = _pace.keep(uncollected, s.mode, s.fault, s.waterValid, s.targetC);
  for (int i = 0; i < bath::kRoles; ++i) {
    item.offsets[i] = bath::to_int16(s.offsetsC[i], 256);
  }
  item.newPlan = s.plan && s.plan != _lastPlan;
  if (item.newPlan) {
    std::lock_guard<std::mutex> lock(_mutex);
    _plan = s.plan;
  }

  item.state = bath::StateData{static_cast<uint32_t>(lround(s.state.recipe_s)),
                               static_cast<float>(s.state.duty),
                               static_cast<uint8_t>(s.mode == bath::Mode::running),
                               static_cast<uint8_t>(s.fault),
                               static_cast<uint8_t>(s.state.hold),
                               static_cast<uint8_t>(s.state.cooling),
                               static_cast<float>(s.state.held_C)};
  const bool stateChanged = item.newPlan || item.state.running != _lastState.running ||
                            item.state.fault != _lastState.fault ||
                            item.state.hold != _lastState.hold ||
                            item.state.cooling != _lastState.cooling;
  // Not before the old state has been read and restored, or it would be lost.
  item.saveState = s.restored && (_stateAt_s == 0 || stateChanged ||
                                  item.uptime_s - _stateAt_s >= SAVE_STATE_EVERY_S);

  if (xQueueSend(_queue, &item, 0) == pdTRUE) {
    _lastPlan = s.plan; // otherwise it tries again with the next reading
    if (item.saveState) {
      _lastState = item.state;
      _stateAt_s = item.uptime_s;
    }
  }
}

// --- The log task ---

void LogStore::loop() {
  _log.begin();
  loadName();
  _newest = _log.newest();
  const bath::SavedState saved = findState();
  _restore(saved, saved.run ? loadPlan(saved.run) : nullptr);
  write(_start);
  _ready = true;
  for (;;) {
    Item item;
    if (xQueueReceive(_queue, &item, portMAX_DELAY) == pdTRUE) {
      write(item);
    }
  }
}

// The log server tells two logs apart by their names. So an empty log always gets a new one.
void LogStore::loadName() {
  Preferences store;
  store.begin(STORE, false);
  if (_log.newest() == 0 || store.getString(NAME_KEY, _name, sizeof(_name)) == 0) {
    snprintf(_name, sizeof(_name), "%08lx", (unsigned long)esp_random());
    store.putString(NAME_KEY, _name);
  }
  store.end();
}

// The newest saved state. There is one every minute, so it can't be far back.
bath::SavedState LogStore::findState() {
  const uint32_t newest = _log.newest();
  const uint32_t oldest = max(_log.oldest(newest), newest > 1000 ? newest - 1000 : 1);
  bath::SavedState saved;
  LogEntry entry;
  for (uint32_t number = newest; number >= oldest && number > 0; --number) {
    if (!_log.read(number, entry) || entry.type != static_cast<uint8_t>(EntryType::state)) {
      continue;
    }
    const auto data = entry.get<bath::StateData>();
    saved.run = data.running ? entry.run : 0;
    saved.fault = static_cast<bath::Fault>(data.fault);
    saved.state = {static_cast<double>(data.recipe_s), data.duty, data.cooling != 0,
                   static_cast<bath::Hold>(data.hold), data.held_C};
    saved.clock = entry.flags & LogEntry::kClockSet ? entry.time : 0;
    break;
  }
  return saved;
}

// The plan is in the settings flash, because a run can be longer than the log. Null if the saved
// one belongs to another run.
bath::Plan LogStore::loadPlan(uint16_t number) {
  Preferences store;
  store.begin(STORE, true);
  std::string text(store.getBytesLength(PLAN_KEY), '\0');
  store.getBytes(PLAN_KEY, text.data(), text.size());
  store.end();
  JsonDocument json;
  auto plan = std::make_shared<bath::RunPlan>();
  if (deserializeJson(json, text) || json["number"] != number ||
      !bath::read_plan(json.as<JsonVariantConst>(), *plan).empty()) {
    Serial.println("Could not read the plan of the last run, so it doesn't go on");
    return nullptr;
  }
  plan->number = number;
  return plan;
}

void LogStore::savePlan(const bath::RunPlan &plan) {
  JsonDocument json;
  bath::write_plan(plan, json.to<JsonObject>());
  std::string text;
  serializeJson(json, text);
  Preferences store;
  store.begin(STORE, false);
  std::string old(store.getBytesLength(PLAN_KEY), '\0');
  store.getBytes(PLAN_KEY, old.data(), old.size());
  if (text != old && store.putBytes(PLAN_KEY, text.data(), text.size()) != text.size()) {
    Serial.println("Could not save the plan of the run");
  }
  store.end();
}

void LogStore::write(LogEntry &entry) {
  entry.boot = _boot;
  _log.append(entry);
  _newest = _log.newest(); // only now may the web server read it
}

void LogStore::write(const Item &item) {
  LogEntry entry = item.entry;
  if (!_clockLogged && (entry.flags & LogEntry::kClockSet)) {
    // With this, the times of the entries before it can be worked out.
    _clockLogged = true;
    LogEntry clock;
    clock.type = static_cast<uint8_t>(EntryType::clock);
    clock.time = entry.time;
    clock.flags = LogEntry::kClockSet;
    clock.set(bath::ClockData{item.uptime_s});
    write(clock);
  }
  if (!_offsetsLogged || memcmp(_offsets, item.offsets, sizeof(_offsets)) != 0) {
    _offsetsLogged = true;
    memcpy(_offsets, item.offsets, sizeof(_offsets));
    LogEntry offsets;
    offsets.type = static_cast<uint8_t>(EntryType::offsets);
    offsets.time = entry.time;
    offsets.flags = entry.flags & LogEntry::kClockSet;
    offsets.set(bath::OffsetsData{_offsets[0], _offsets[1], _offsets[2]});
    write(offsets);
  }
  if (item.newPlan) {
    writePlan(entry);
  }
  if (item.keep) {
    write(entry);
  }
  if (item.saveState) { // after the plan, so there is always one that belongs to it
    LogEntry state;
    state.type = static_cast<uint8_t>(EntryType::state);
    state.time = entry.time;
    state.flags = entry.flags & LogEntry::kClockSet;
    state.run = entry.run;
    state.set(item.state);
    write(state);
  }
}

// Writes down everything about the run that the reading belongs to.
void LogStore::writePlan(const LogEntry &reading) {
  bath::Plan plan;
  {
    std::lock_guard<std::mutex> lock(_mutex);
    plan = _plan;
  }
  savePlan(*plan);
  auto add = [&](EntryType type, const auto &data) {
    LogEntry entry;
    entry.type = static_cast<uint8_t>(type);
    entry.time = reading.time;
    entry.flags = reading.flags & LogEntry::kClockSet;
    entry.run = plan->number;
    entry.set(data);
    write(entry);
  };
  bath::RunData run{};
  strncpy(run.controller, plan->controller->name, sizeof(run.controller));
  add(EntryType::run, run);
  for (int i = 0; i < plan->controller->n_params; ++i) {
    bath::SettingData setting{};
    setting.value = plan->settings[i];
    strncpy(setting.name, plan->controller->params[i].name, sizeof(setting.name));
    add(EntryType::setting, setting);
  }
  bath::SettingData limit{};
  limit.value = plan->hold_below_C;
  memcpy(limit.name, "hold_below_C", sizeof(limit.name)); // exactly 12 letters
  add(EntryType::setting, limit);
  const uint16_t count = plan->recipe.size();
  for (uint16_t i = 0; i < count; ++i) {
    const bath::Piece &p = plan->recipe[i];
    add(EntryType::piece,
        bath::PieceData{i, count, static_cast<float>(p.T_C), static_cast<float>(p.rate_C_per_h),
                        static_cast<uint32_t>(lround(p.start_s))});
  }
}
