#pragma once

#include <Arduino.h>
#include <bathcore/plug_timer.hpp>

#include <atomic>
#include <functional>
#include <mutex>

/**
 * The smart plug that the hot plate is plugged into: a Shelly of generation 2
 * or later, asked directly over the home network. bath::PlugTimer decides what
 * to ask, in a task of its own, because an answer can take seconds.
 *
 * Without an address there is no plug, and the hot plate counts as powered.
 */
class SmartPlug {
public:
  struct State {
    String address; // empty if there is no plug
    bool powered;   // as far as the ESP32 can know
    float watts;    // NAN before the first answer
    float sinceAnswer_s;
    String problem; // empty if all is well
  };

  /** wanted() is called often and says what the plug should do now. */
  void begin(std::function<bath::PlugOrder()> wanted);

  /** Quick; for the control task. */
  bool powered() const { return _powered; }

  State state();

  /** An IP address or a name; empty for no plug. False if it can't be one. */
  bool setAddress(const String &address);

private:
  void loop();
  bool carryOut(const String &address, bath::PlugOrder order, String &problem);

  std::function<bath::PlugOrder()> _wanted;
  std::atomic<bool> _powered{false};

  std::mutex _mutex; // guards what follows
  String _address;
  bath::PlugTimer _timer;
  float _watts = NAN;
  String _problem;
  double _countdownStart = 0; // by the plug's own clock
};
