#include "Updates.hpp"

#include <ArduinoOTA.h>
#include <LittleFS.h>
#include <esp_app_desc.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>

#ifndef CONFIG_APP_ROLLBACK_ENABLE
#error "This Arduino version can't go back to the previous firmware"
#endif

// Arduino asks this at the start. Without it, every update would count as good right away.
extern "C" bool verifyRollbackLater() { return true; }

void Updates::begin(const char *password) {
  esp_app_get_elf_sha256(_version, sizeof(_version));
  esp_ota_img_states_t state;
  _onTrial = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
             state == ESP_OTA_IMG_PENDING_VERIFY;
  _wentBack = esp_ota_get_last_invalid_partition() != nullptr;

  ArduinoOTA.setMdnsEnabled(false); // WiFiLink takes care of bath.local
  ArduinoOTA.setPassword(password);
  ArduinoOTA.onStart([this] {
    _busy = true;
    if (ArduinoOTA.getCommand() == U_SPIFFS) {
      LittleFS.end(); // the page is about to be replaced
    }
    Serial.println("Receiving an update");
  });
  ArduinoOTA.onError([this](ota_error_t error) {
    if (_busy && ArduinoOTA.getCommand() == U_SPIFFS) {
      LittleFS.begin();
    }
    _busy = false;
    Serial.printf("The update failed, error %u\n", error);
  });
}

void Updates::update(bool wifi, bool allowed, bool works) {
  if (_onTrial) {
    judge(works);
  }
  // Closing the port means that a request during a run isn't answered later.
  const bool listen = wifi && allowed && !_onTrial;
  if (listen != _listening) {
    _listening = listen;
    if (listen) {
      ArduinoOTA.begin();
    } else {
      ArduinoOTA.end();
    }
  }
  if (_listening) {
    ArduinoOTA.handle(); // restarts the board after a successful upload
    _busy = false;
  }
}

void Updates::judge(bool works) {
  switch (_trial.check(esp_timer_get_time() / 1e6, works)) {
  case bath::UpdateTrial::Verdict::wait:
    break;
  case bath::UpdateTrial::Verdict::keep:
    esp_ota_mark_app_valid_cancel_rollback();
    _onTrial = false;
    Serial.println("The new firmware works");
    break;
  case bath::UpdateTrial::Verdict::go_back:
    Serial.println("The new firmware doesn't work. Back to the previous one");
    esp_ota_mark_app_invalid_rollback_and_reboot();
    _onTrial = false; // only gets here if there is no previous one
    break;
  }
}
