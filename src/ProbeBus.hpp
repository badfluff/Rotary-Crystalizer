#pragma once

#include <Arduino.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <bathcore/probes.hpp>

#include <functional>
#include <mutex>

/**
 * All DS18B20 probes on one data wire, read together once per second.
 *
 * begin() and update() belong to the control task. The functions for the web
 * page may be called from the web server's task; a mutex guards what they share.
 */
class ProbeBus {
public:
  struct Reading {
    bool valid = false;
    float tempC = 0; // with the offset
    float offsetC = 0;
  };

  explicit ProbeBus(int pin) : _wire(pin), _dallas(&_wire) {}

  void begin();

  /** Non-blocking. Returns true once per second, when new readings are in. */
  bool update(uint32_t nowMs);

  /** Called between two probes, for work that can't wait until all are read. */
  void onPause(std::function<void()> work) { _pause = work; }

  /** How long ago the latest readings were taken. */
  uint32_t readingAgeMs() const { return millis() - _requestedMs; }

  /** The latest reading of a role. Only valid if that probe just answered. */
  const Reading &reading(bath::Role role) const { return _readings[static_cast<int>(role)]; }

  /** True once after the water role went to a different probe (or to none). */
  bool waterProbeChanged();

  // --- For the web page ---
  String json();
  bool assign(const bath::ProbeAddress &address, bath::Role role, float offsetC);
  void unassign(const bath::ProbeAddress &address);

private:
  static constexpr uint32_t PERIOD_MS = 1000;
  static constexpr uint32_t CONVERSION_MS = 750; // 12 bits
  static constexpr uint32_t SEARCH_EVERY = 10;   // readings
  static constexpr int MAX_FOUND = 8;

  struct Found {
    bath::ProbeAddress address{};
    float rawC = NAN; // NAN if it didn't answer
  };

  void readAll();
  void search();
  void saveIfChanged();

  OneWire _wire;
  DallasTemperature _dallas;

  // Used by the control task only.
  std::function<void()> _pause = [] {};
  uint32_t _startedMs = 0;   // when this one-second period began
  uint32_t _requestedMs = 0; // when the probes were told to measure
  bool _started = false;
  bool _converting = false;
  uint32_t _readCount = 0;
  Reading _readings[bath::kRoles];
  bath::ProbeFilter _filters[bath::kRoles];
  bath::ProbeAddress _filterAddress[bath::kRoles]{};

  // Shared with the web server; hold _mutex.
  std::mutex _mutex;
  bath::ProbeRoles _roles;
  bool _rolesChanged = false;
  bool _waterChanged = false;
  Found _found[MAX_FOUND]; // probes on the wire
  int _foundCount = 0;
};
