#pragma once

#include <Arduino.h>
#include <bathcore/flash_log.hpp>
#include <bathcore/log_pace.hpp>
#include <esp_partition.h>

#include <atomic>
#include <functional>
#include <mutex>

#include "ControlTask.hpp"
#include "RestartLog.hpp"
#include "RunStore.hpp"

/**
 * Keeps every reading in the flash, about 9 hours of them, even without power.
 *
 * Writing happens in a task of its own, because the flash is sometimes busy for
 * a while. The control task only puts its readings in a queue.
 */
class LogStore {
public:
  explicit LogStore(RunStore &runs) : _runs(runs) {}

  using Restore = std::function<void(const bath::SavedState &, const bath::Plan &)>;

  /**
   * Starts the task. Call in setup(), after restarts.begin(). Once the log is
   * found, restore() gets what the board was doing before the restart, with a
   * plan if that was a run.
   */
  void begin(const RestartLog &restarts, Restore restore);

  /** Called by the control task once per second. Never waits. */
  void add(const ControlTask::Status &status);

  // --- For the web server's task ---

  /** False while the log is being searched after a start, or if it has no place in the flash. */
  bool ready() const { return _ready; }
  /** False if it has no place in the flash. Then nothing can be restored after a restart. */
  bool available() const { return _queue; }
  uint32_t newest() const { return _newest; }
  uint32_t oldest() const { return _log.oldest(_newest); }
  bool read(uint32_t number, bath::LogEntry &entry) { return _log.read(number, entry); }

  /** Someone fetches the log. Without this, logging slows down after 3 hours. */
  void collected();

  /** A random name that changes when the log starts again at number 1. */
  const char *name() const { return _name; }

private:
  // The place in the flash, as bath::FlashLog wants it.
  struct Partition {
    const esp_partition_t *partition = nullptr;
    uint32_t size() const { return partition->size; }
    void read(uint32_t address, void *to, uint32_t n);
    void write(uint32_t address, const void *from, uint32_t n);
    void erase(uint32_t address);
  };

  // What the queue carries. The task fills in the rest.
  struct Item {
    bath::LogEntry entry;
    int16_t offsets[bath::kRoles];
    uint32_t uptime_s;
    bool keep;
    bool newPlan; // take it from _plan
    bool saveState;
    bath::StateData state;
  };

  void loop();
  void loadName();
  bath::SavedState findState();
  void write(bath::LogEntry &entry);
  void write(const Item &item);
  void writeChanges(const bath::LogEntry &reading);

  RunStore &_runs;
  Partition _partition;
  bath::FlashLog<Partition> _log{_partition};
  QueueHandle_t _queue = nullptr;
  bath::LogEntry _start;
  Restore _restore;
  uint16_t _boot = 0;
  char _name[9] = "";
  std::atomic<bool> _ready{false};
  std::atomic<uint32_t> _newest{0};
  std::atomic<uint32_t> _collectedAt_s{0};

  // Used by the control task only.
  bath::LogPace _pace;
  bath::Plan _lastPlan;
  bath::StateData _lastState{};
  uint32_t _stateAt_s = 0; // 0: not yet

  // From the control task to the log task.
  std::mutex _mutex;
  bath::Plan _plan;

  // Used by the log task only.
  bath::Plan _loggedPlan;
  bool _clockLogged = false;
  bool _offsetsLogged = false;
  int16_t _offsets[bath::kRoles]{};
};
