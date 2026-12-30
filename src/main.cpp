#include <Arduino.h>
#include <controller_list.hpp>

#include "ControlTask.hpp"
#include "LED.hpp"
#include "LogStore.hpp"
#include "ProbeBus.hpp"
#include "RestartLog.hpp"
#include "Secrets.hpp"
#include "WebPage.hpp"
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

// --- PID settings, in the order that firmware_pid.cpp lists them ---
static const double PID_SETTINGS[] = {
    0.1,    // Kp: power per °C of error
    0.0001, // Ki: how fast to learn the power that holds the bath, per °C and second
    30.0,   // Kd while the water warms: a strong brake against overshoot
    10.0,   // Kd while it cools: a gentle push, because it cools slowly on its own
    30.0,   // seconds of history for the slope
    3.0,    // the integral only learns within this many °C of the target
};

LED debugLED(DEBUG_LED_PIN);
ProbeBus probes(ONEWIRE_PIN);
ControlTask control(RELAY_PIN, RELAY_ACTIVE_HIGH, probes, *find_controller("firmware_pid"),
                    PID_SETTINGS);
RestartLog restarts;
LogStore logStore;
WiFiLink wifi;

void setup() {
  Serial.begin(115200);
  control.onStatus([](const ControlTask::Status &status) { logStore.add(status); });
  control.begin(); // turns the relay off, then controls the bath in its own task
  debugLED.begin();

  restarts.begin();
  logStore.begin(restarts);
  wifi.begin(WIFI_SSID_STR, WIFI_PASSWORD_STR); // doesn't wait for a connection
  startWebPage(control, probes, restarts, logStore, COMMAND_PASSWORD);
}

// Only Wi-Fi, the page and the light. The bath doesn't depend on this.
void loop() {
  wifi.update();
  restarts.update();

  static uint32_t lastCount = 0;
  const uint32_t count = control.status().count;
  if (count != lastCount) {
    lastCount = count;
    broadcastState();
  }
  debugLED.flash(wifi.connected() ? 1500 : 100); // blinks fast while there is no Wi-Fi
  delay(10);
}
