#pragma once

#include <Arduino.h>
#include <bathcore/bath_control.hpp>
#include <bathcore/resume.hpp>

#include <functional>
#include <mutex>

#include "PWMController.hpp"
#include "ProbeBus.hpp"

/**
 * Reads the probes, chooses the heater power and switches the relay, in a task
 * of its own. It never waits for Wi-Fi or the web server.
 *
 * The other tasks reach it in two ways only: send() puts a command in a queue,
 * and status() returns a copy of the latest state.
 */
class ControlTask {
public:
  struct Command {
    // run, change and restore take the plan from _nextPlan
    enum Type { run, change, manual, stop, resetFault, restore, hold, goOn, reheat } type;
    bath::ManualSettings limits; // manual
    bath::SavedState saved;      // restore
    double rate_C_per_h = 0;     // reheat
  };

  struct Status {
    uint32_t count = 0; // goes up by one every second
    bath::Mode mode = bath::Mode::idle;
    bath::Fault fault = bath::Fault::none;
    bool waterValid = false; // did the water probe answer this time?
    float waterC = NAN;      // last good reading; NAN before the first
    float toteC = NAN;       // NAN if the probe is missing or has no role
    float roomC = NAN;
    float offsetsC[bath::kRoles] = {}; // already in the three temperatures
    float targetC = 0;
    bath::Plan plan;      // the run that is going on, or null
    double runTime_s = 0; // how far its recipe is
    float duty = 0;
    double telemetry[bath::BathControl::kMaxTelemetry] = {}; // internal values of the controller
    bool relayOn = false;
    float manualLeft_s = 0;
    bath::Hold hold = bath::Hold::none;
    float recipeC = 0;            // differs from the target during a hold
    bath::RunState state;         // for going on after a restart
    bool restored = false;        // restore() has been carried out
    bool waitingForClock = false; // the recipe stands still until the time is known
  };

  ControlTask(int relayPin, bool relayActiveHigh, ProbeBus &probes);

  /** Called in the control task after every reading, so it must be quick. Set it before begin(). */
  void onStatus(std::function<void(const Status &)> work) { _onStatus = work; }

  /** Says whether the hot plate has power. Called very often. Set it before begin(). */
  void platePower(std::function<bool()> powered) { _platePower = powered; }

  /** Heater off, then start the task. Call first in setup(). */
  void begin();

  /** These return false if the queue is full. */
  bool send(const Command &command);
  bool run(const bath::Plan &plan) { return sendPlan(Command::run, plan); }
  bool change(const bath::Plan &plan) { return sendPlan(Command::change, plan); }

  /** Goes on where the board was before a restart. Call once, also if there is nothing to do. */
  bool restore(const bath::SavedState &saved, const bath::Plan &plan) {
    return sendPlan(Command::restore, plan, saved);
  }

  Status status();

private:
  static constexpr uint32_t PERIOD_MS = 2000; // the heater's on/off period

  bool sendPlan(Command::Type type, const bath::Plan &plan, const bath::SavedState &saved = {});
  void loop();
  void handle(const Command &command);
  void restoreState(const bath::SavedState &saved, const bath::Plan &plan);
  void onReadings();
  void switchRelay();

  ProbeBus &_probes;
  SlowPWM _heater;
  bath::BathControl _bath{PERIOD_MS / 1000.0};
  QueueHandle_t _commands = nullptr;
  bath::ResumeClock _resume;
  bool _restored = false;
  float _waterC = NAN;
  std::function<void(const Status &)> _onStatus = [](const Status &) {};
  std::function<bool()> _platePower = [] { return true; };

  std::mutex _mutex; // guards these two
  Status _status;
  bath::Plan _nextPlan;
};
