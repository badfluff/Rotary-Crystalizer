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

  /** Set the requested heater power as a fraction in [0, 1]. */
  void setDuty(float duty) { _window.set_duty(duty); }
  float duty() const { return _window.duty(); }
  bool isOn() const { return _isOn; }

  /** Call frequently from loop(). Non-blocking. */
  void update() { writeRelay(_window.on_at(millis())); }

  /** Force the heater off immediately. */
  void off() {
    _window.set_duty(0.0f);
    writeRelay(false);
  }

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
