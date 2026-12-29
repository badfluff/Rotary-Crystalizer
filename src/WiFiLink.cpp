#include "WiFiLink.hpp"

#include <ESPmDNS.h>
#include <WiFi.h>

static const char *NAME = "bath"; // http://bath.local

void WiFiLink::begin(const char *ssid, const char *password) {
  _ssid = ssid;
  _password = password;
  WiFi.setHostname(NAME);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(_ssid, _password);
  _triedAtMs = millis();
  configTime(0, 0, "pool.ntp.org", "time.nist.gov"); // UTC, as soon as there is internet
}

void WiFiLink::update() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != _connected) {
    _connected = connected;
    if (connected) {
      Serial.printf("Wi-Fi connected: http://%s.local or http://%s\n", NAME,
                    WiFi.localIP().toString().c_str());
      if (!_nameStarted && MDNS.begin(NAME)) {
        MDNS.addService("http", "tcp", 80);
        _nameStarted = true;
      }
    } else {
      Serial.println("Wi-Fi lost. The bath goes on without it.");
      _triedAtMs = millis();
    }
  }
  // The Wi-Fi library reconnects by itself. If that doesn't work, start over now and then.
  if (!connected && millis() - _triedAtMs > RETRY_MS) {
    _triedAtMs = millis();
    WiFi.disconnect();
    WiFi.begin(_ssid, _password);
  }
}
