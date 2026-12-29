#include <Arduino.h>

#include "ControlTask.hpp"
#include "LED.hpp"
#include "LogStore.hpp"
#include "ProbeBus.hpp"
#include "RestartLog.hpp"
#include "Secrets.hpp"
#include "SmartPlug.hpp"
#include "WebApi.hpp"
#include "WiFiLink.hpp"

#ifndef COMMAND_PASSWORD
#error "Add this line to src/Secrets.hpp, with your own password: #define COMMAND_PASSWORD \"...\""
#endif
static_assert(sizeof(COMMAND_PASSWORD) > 8, "COMMAND_PASSWORD needs at least 8 characters");

// --- Hardware pins ---
static const int RELAY_PIN = 19;   // Solid-state relay driving the hot plate
static const int ONEWIRE_PIN = 25; // DS18B20 data line
static const int DEBUG_LED_PIN = 2;

// If your SSR switches the heater ON when the control pin is LOW, set false.
static const bool RELAY_ACTIVE_HIGH = true;

LED debugLED(DEBUG_LED_PIN);
ProbeBus probes(ONEWIRE_PIN);
ControlTask control(RELAY_PIN, RELAY_ACTIVE_HIGH, probes);
RestartLog restarts;
LogStore logStore;
SmartPlug plug;
WiFiLink wifi;

// What the smart plug should do. A stuck relay heats in every mode, so the power is only cut in a
// fault. In idle mode it stays on for the stirrer.
bath::PlugOrder plugOrder() {
  const ControlTask::Status status = control.status();
  if (status.mode == bath::Mode::fault) {
    return bath::PlugOrder::off;
  }
  // Without the water probe nobody would notice overheating, so let the countdown run out.
  return status.waterValid ? bath::PlugOrder::on : bath::PlugOrder::none;
}

// Called once after a start, with what the board was doing before.
void goOn(bath::SavedState saved, const bath::Plan &plan) {
  if (saved.fault == bath::Fault::none && restarts.keepsCrashing()) {
    saved.fault = bath::Fault::crashes; // going on wouldn't help
  }
  while (!control.restore(saved, plan)) {
    delay(100);
  }
}

void setup() {
  Serial.begin(115200);
  control.onStatus([](const ControlTask::Status &status) { logStore.add(status); });
  control.platePower([] { return plug.powered(); });
  control.begin(); // turns the relay off, then controls the bath in its own task
  debugLED.begin();

  restarts.begin();
  logStore.begin(restarts, goOn);
  wifi.begin(WIFI_SSID_STR, WIFI_PASSWORD_STR); // doesn't wait for a connection
  plug.begin(plugOrder);
  startWebApi(control, probes, restarts, logStore, plug, COMMAND_PASSWORD);
}

// Only Wi-Fi and the light. The bath doesn't depend on this.
void loop() {
  wifi.update();
  restarts.update();
  debugLED.flash(wifi.connected() ? 1500 : 100); // blinks fast while there is no Wi-Fi
  delay(10);
}
