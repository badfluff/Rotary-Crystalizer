#include "SmartPlug.hpp"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_timer.h>

using bath::PlugOrder;
using bath::PlugTimer;

static const char *STORE = "plug"; // area in the ESP32's settings flash
static const char *ADDRESS_KEY = "address";

static double seconds() { return esp_timer_get_time() / 1e6; }

void SmartPlug::begin(std::function<PlugOrder()> wanted) {
  _wanted = wanted;
  Preferences store;
  if (store.begin(STORE, true)) {
    _address = store.getString(ADDRESS_KEY, "");
    store.end();
  }
  _powered = _address.isEmpty();
  // Core 0, like Wi-Fi and the web server.
  xTaskCreatePinnedToCore([](void *self) { static_cast<SmartPlug *>(self)->loop(); }, "plug", 8192,
                          this, 1, nullptr, 0);
}

SmartPlug::State SmartPlug::state() {
  std::lock_guard<std::mutex> lock(_mutex);
  return {_address, _powered, _watts, static_cast<float>(_timer.since_answer_s(seconds())),
          _problem};
}

bool SmartPlug::setAddress(const String &address) {
  if (address.length() > 63) {
    return false;
  }
  for (char c : address) {
    if (!isalnum(c) && c != '.' && c != '-') {
      return false;
    }
  }
  Preferences store;
  store.begin(STORE, false);
  store.putString(ADDRESS_KEY, address);
  store.end();

  std::lock_guard<std::mutex> lock(_mutex);
  _address = address;
  _timer = PlugTimer();
  _watts = NAN;
  _countdownStart = 0;
  _problem = address.isEmpty() ? "" : "No answer yet";
  _powered = address.isEmpty();
  return true;
}

void SmartPlug::loop() {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(200));
    const PlugOrder wanted = _wanted();
    String address;
    PlugOrder order = PlugOrder::none;
    {
      std::lock_guard<std::mutex> lock(_mutex);
      address = _address;
      if (!address.isEmpty()) {
        order = _timer.next(seconds(), wanted);
        _powered = _timer.powered(seconds());
      }
    }
    if (order == PlugOrder::none) {
      continue;
    }
    const double asked = seconds(); // the countdown can't have started earlier
    String problem;
    const bool done = carryOut(address, order, problem);
    std::lock_guard<std::mutex> lock(_mutex);
    if (address != _address) {
      continue; // changed meanwhile
    }
    if (done) {
      _timer.confirm(asked, order);
      _powered = _timer.powered(seconds());
    }
    _problem = problem;
  }
}

// One call to the plug. Returns its answer, or null.
static JsonDocument ask(const String &address, const String &method) {
  JsonDocument answer;
  if (WiFi.status() != WL_CONNECTED) {
    return answer;
  }
  HTTPClient http;
  http.setConnectTimeout(2000);
  http.setTimeout(3000);
  if (http.begin("http://" + address + "/rpc/" + method)) {
    if (http.GET() == HTTP_CODE_OK) {
      deserializeJson(answer, http.getString());
    }
    http.end();
  }
  return answer;
}

// Everything that depends on the brand of the plug is here.
bool SmartPlug::carryOut(const String &address, PlugOrder order, String &problem) {
  const bool on = order == PlugOrder::on;
  String method = String("Switch.Set?id=0&on=") + (on ? "true" : "false");
  if (on) {
    method += "&toggle_after=" + String(static_cast<int>(PlugTimer::kCountdown_s));
  }
  if (ask(address, method).isNull()) {
    problem = "The plug doesn't answer";
    return false;
  }
  // Don't trust the order alone, look at what the plug does now.
  const JsonDocument status = ask(address, "Switch.GetStatus?id=0");
  if (!status["output"].is<bool>() || status["output"].as<bool>() != on) {
    problem = on ? "The plug didn't switch on" : "The plug didn't switch off";
    return false;
  }
  const double started = status["timer_started_at"] | 0.0;
  std::lock_guard<std::mutex> lock(_mutex);
  _watts = status["apower"] | NAN;
  if (on && status["timer_duration"].isNull()) {
    problem = "The plug is on, but without its countdown";
    return false;
  }
  if (on && started > 0 && started == _countdownStart) {
    problem = "The plug didn't start its countdown again";
    return false;
  }
  _countdownStart = started;
  return true;
}
