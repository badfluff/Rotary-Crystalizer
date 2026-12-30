#include "Alerts.hpp"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_timer.h>
#include <time.h>

#include "NtfyRoots.hpp"

static double seconds() { return esp_timer_get_time() / 1e6; }

void Alerts::begin(const char *channel, std::function<ControlTask::Status()> status,
                   std::function<bool()> platePower) {
  _channel = channel;
  _status = status;
  _platePower = platePower;
  if (_channel.isEmpty()) {
    return;
  }
  // Core 0, like Wi-Fi. The encryption needs a large stack.
  xTaskCreatePinnedToCore([](void *self) { static_cast<Alerts *>(self)->loop(); }, "alerts", 12288,
                          this, 1, nullptr, 0);
}

void Alerts::add(const char *title, const std::string &text, bool urgent) {
  if (_channel.isEmpty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(_mutex);
  _queue.add({title, text, seconds(), urgent});
}

Alerts::State Alerts::state() {
  std::lock_guard<std::mutex> lock(_mutex);
  return {!_channel.isEmpty(), _queue.size(), _problem};
}

void Alerts::loop() {
  static constexpr double RETRY_S = 60;
  double nextTry_s = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    const ControlTask::Status s = _status();
    bath::AlertWatch::Now now;
    now.mode = s.mode;
    now.fault = s.fault;
    now.hold = s.hold;
    now.water_valid = s.waterValid;
    now.water_C = s.waterC;
    now.recipe_C = s.recipeC;
    now.plate_power = _platePower();

    bath::Alert alert;
    unsigned id;
    {
      std::lock_guard<std::mutex> lock(_mutex);
      _watch.check(seconds(), now, _queue);
      // The certificate can only be checked when the time is known.
      if (_queue.empty() || seconds() < nextTry_s || WiFi.status() != WL_CONNECTED ||
          time(nullptr) < 1700000000) {
        continue;
      }
      alert = _queue.oldest(id);
    }
    String problem;
    const bool sent = send(alert, problem);
    std::lock_guard<std::mutex> lock(_mutex);
    _problem = problem;
    if (sent) {
      _queue.sent(id);
    } else {
      nextTry_s = seconds() + RETRY_S;
    }
  }
}

bool Alerts::send(const bath::Alert &alert, String &problem) {
  String text = alert.text.c_str();
  const int minutes = (seconds() - alert.t_s) / 60;
  if (minutes >= 2) {
    text += String(" (This was ") + minutes + " minutes ago.)";
  }
  NetworkClientSecure client;
  client.setCACert(NTFY_ROOTS);
  HTTPClient http;
  http.setConnectTimeout(10000);
  http.setTimeout(10000);
  if (!http.begin(client, "https://ntfy.sh/" + _channel)) {
    problem = "The channel's name isn't possible";
    return false;
  }
  http.addHeader("Title", alert.title.c_str());
  http.addHeader("Priority", alert.urgent ? "urgent" : "default");
  const int code = http.POST(text);
  http.end();
  if (code == HTTP_CODE_OK) {
    return true;
  }
  problem = code > 0 ? "ntfy.sh refused it with code " + String(code) : "No answer from ntfy.sh";
  return false;
}
