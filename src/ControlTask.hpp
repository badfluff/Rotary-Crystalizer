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
    enum Type { run, manual, stop, resetFault } type;
    double target_C;             // run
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
    float duty = 0;
    float terms[bath::BathControl::kTerms] = {}; // P, I and D for the PID
    bool relayOn = false;
    float manualLeft_s = 0;
  };

  ControlTask(int relayPin, bool relayActiveHigh, ProbeBus &probes,
              const bathsim::ControllerApi &controller, const double *settings);

  /** Called in the control task after every reading, so it must be quick. Set it before begin(). */
  void onStatus(std::function<void(const Status &)> work) { _onStatus = work; }

  /** Heater off, then start the task. Call first in setup(). */
  void begin();

  /** False if the queue is full. */
  bool send(const Command &command);

  Status status();

  const bathsim::ControllerApi &controller() const { return _controller; }

private:
  static constexpr uint32_t PERIOD_MS = 2000; // the heater's on/off period

  void loop();
  void handle(const Command &command);
  void onReadings();
  void switchRelay();

  const bathsim::ControllerApi &_controller;
  ProbeBus &_probes;
  SlowPWM _heater;
  bath::BathControl _bath;
  QueueHandle_t _commands = nullptr;
  float _waterC = NAN;
  std::function<void(const Status &)> _onStatus = [](const Status &) {};

  std::mutex _mutex; // guards _status
  Status _status;
};
