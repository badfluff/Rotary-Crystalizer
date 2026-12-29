#pragma once

#include <Arduino.h>
#include <bathcore/heater_window.hpp>

/**
 * Time-proportioning ("slow PWM") driver for a solid-state relay.
 *
 * bath::HeaterWindow decides when the relay is on; this class switches the pin.
 *
 * `activeHigh` selects the electrical polarity: set it false if your SSR turns
 * the load ON when the control pin is driven LOW.
 */
class SlowPWM {
public:
  SlowPWM(int pin, uint32_t periodMs, bool activeHigh = true)
      : _pin(pin), _activeHigh(activeHigh), _window(periodMs) {}

  /** Set up the pin with the heater off. Call first in setup(). */
  void begin() {
    pinMode(_pin, OUTPUT);
    writeRelay(false);
    _window.start(millis());
  }

  /** True when a new period has begun: the moment to choose its power. */
  bool newPeriod() { return _window.advance(millis()); }

  /** Requested heater power as a fraction in [0, 1]. Takes effect at once. */
  void setDuty(float duty) { _window.set_duty(duty); }
  bool isOn() const { return _isOn; }

  /** Switch the relay as needed. Call often. */
  void update() { writeRelay(_window.on_at(millis())); }

private:
  void writeRelay(bool on) {
    _isOn = on;
    digitalWrite(_pin, (on == _activeHigh) ? HIGH : LOW);
  }

  int _pin;
  bool _activeHigh;
  bath::HeaterWindow _window;
  bool _isOn = false;
};
