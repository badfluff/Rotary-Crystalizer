#pragma once

#include <Arduino.h>
#include <bathcore/bath_control.hpp>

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
    // run and change take the plan from _nextPlan
    enum Type { run, change, manual, stop, resetFault } type;
    bath::ManualSettings limits; // manual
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
    float terms[bath::BathControl::kTerms] = {}; // P, I and D for the PID
    bool relayOn = false;
    float manualLeft_s = 0;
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

  Status status();

private:
  static constexpr uint32_t PERIOD_MS = 2000; // the heater's on/off period

  bool sendPlan(Command::Type type, const bath::Plan &plan);
  void loop();
  void handle(const Command &command);
  void onReadings();
  void switchRelay();

  ProbeBus &_probes;
  SlowPWM _heater;
  bath::BathControl _bath{PERIOD_MS / 1000.0};
  QueueHandle_t _commands = nullptr;
  float _waterC = NAN;
  std::function<void(const Status &)> _onStatus = [](const Status &) {};
  std::function<bool()> _platePower = [] { return true; };

  std::mutex _mutex; // guards these two
  Status _status;
  bath::Plan _nextPlan;
};
