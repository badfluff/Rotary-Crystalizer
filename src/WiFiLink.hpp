#pragma once

#include <Arduino.h>

/**
 * Keeps the board on the Wi-Fi, without ever waiting for it. Also sets the
 * clock and answers to http://bath.local.
 */
class WiFiLink {
public:
  void begin(const char *ssid, const char *password);

  /** Call often from loop(). */
  void update();

  bool connected() const { return _connected; }

private:
  static constexpr uint32_t RETRY_MS = 30000;

  const char *_ssid = nullptr;
  const char *_password = nullptr;
  bool _connected = false;
  bool _nameStarted = false;
  uint32_t _triedAtMs = 0;
};
