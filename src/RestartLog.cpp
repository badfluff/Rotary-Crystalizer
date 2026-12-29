#include "RestartLog.hpp"

#include <Preferences.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <time.h>

using bath::AliveNote;

static const char *STORE = "restarts"; // area in the ESP32's settings flash
static const char *HISTORY_KEY = "history1"; // raise the number if the layout changes
static const char *NOTE_KEY = "note1";

// Keeps its content through every restart except a power cut.
RTC_NOINIT_ATTR static uint8_t rtcNote[sizeof(AliveNote)];

static uint32_t uptimeSeconds() { return esp_timer_get_time() / 1000000; }

static AliveNote noteNow() {
  AliveNote note;
  note.uptime_s = uptimeSeconds();
  note.lowest_memory = esp_get_minimum_free_heap_size();
  const time_t now = time(nullptr);
  note.clock = now > 1700000000 ? now : 0; // before that, the clock isn't set yet
  note.close();
  return note;
}

static const char *reasonName(uint8_t reason) {
  switch (reason) {
  case ESP_RST_POWERON:
    return "power_on"; // the reset button and an upload look the same
  case ESP_RST_SW:
    return "software";
  case ESP_RST_PANIC:
    return "crash";
  case ESP_RST_INT_WDT:
  case ESP_RST_TASK_WDT:
  case ESP_RST_WDT:
    return "watchdog";
  case ESP_RST_BROWNOUT:
    return "low_voltage";
  default:
    return "unknown";
  }
}

void RestartLog::begin() {
  bath::Restart restart;
  restart.reason = esp_reset_reason();

  Preferences store;
  store.begin(STORE, false);
  store.getBytes(HISTORY_KEY, &_history, sizeof(_history));

  memcpy(&restart.before, rtcNote, sizeof(rtcNote));
  restart.exact = restart.before.is_valid();
  if (!restart.exact) {
    AliveNote saved;
    store.getBytes(NOTE_KEY, &saved, sizeof(saved));
    restart.before = saved.is_valid() ? saved : AliveNote();
  }

  _history.add(restart);
  store.putBytes(HISTORY_KEY, &_history, sizeof(_history));
  const AliveNote fresh = noteNow();
  store.putBytes(NOTE_KEY, &fresh, sizeof(fresh));
  store.end();
  memcpy(rtcNote, &fresh, sizeof(rtcNote));

  Serial.printf("Start number %lu, reason: %s\n", (unsigned long)_history.total(),
                reasonName(restart.reason));
}

void RestartLog::update() {
  const uint32_t now = uptimeSeconds();
  if (now == _notedAt_s) {
    return;
  }
  _notedAt_s = now;
  const AliveNote note = noteNow();
  memcpy(rtcNote, &note, sizeof(rtcNote));

  if (now - _savedAt_s >= SAVE_EVERY_S) {
    _savedAt_s = now;
    Preferences store;
    if (store.begin(STORE, false)) {
      store.putBytes(NOTE_KEY, &note, sizeof(note));
      store.end();
    }
  }
}

String RestartLog::json() const {
  String out = String("{\"uptime\":") + uptimeSeconds() + ",\"starts\":" + _history.total() +
               ",\"freeMemory\":" + esp_get_free_heap_size() +
               ",\"lowestMemory\":" + esp_get_minimum_free_heap_size() +
               ",\"wifiSignal\":" + WiFi.RSSI() + ",\"saveInterval\":" + SAVE_EVERY_S +
               ",\"restarts\":[";
  for (int i = 0; i < _history.count(); ++i) {
    const bath::Restart &r = _history.newest(i);
    out += String(i ? "," : "") + "{\"reason\":\"" + reasonName(r.reason) +
           "\",\"ranFor\":" + r.before.uptime_s + ",\"exact\":" + (r.exact ? "true" : "false") +
           ",\"lowestMemory\":" + r.before.lowest_memory + ",\"lastSeen\":" + r.before.clock + "}";
  }
  return out + "]}";
}
