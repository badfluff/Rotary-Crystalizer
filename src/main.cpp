#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <FS.h>
#include <LittleFS.h>

#include "LED.hpp"
#include "PWMController.hpp"
#include "PIDController.hpp"
#include "ProbeBus.hpp"
#include "TemperatureController.hpp"
#include "Secrets.hpp"

// ===========================================================================
//  Configuration
// ===========================================================================

// --- Hardware pins ---
static const int RELAY_PIN = 19;   // Solid-state relay driving the hot plate
static const int ONEWIRE_PIN = 25; // DS18B20 data line
static const int DEBUG_LED_PIN = 2;

// If your SSR switches the heater ON when the control pin is LOW, set false.
static const bool RELAY_ACTIVE_HIGH = true;

// --- Network ---
static const char *WIFI_SSID = WIFI_SSID_STR;
static const char *WIFI_PASSWORD = WIFI_PASSWORD_STR;

// --- Temperature sensing ---
// The probes are read once per second; see ProbeBus. Without a good water reading
// for this long, the heater goes off until readings return.
static const unsigned long WATER_TIMEOUT_MS = 10000;

// --- Heater output (slow PWM) ---
static const unsigned long HEATER_PWM_PERIOD_MS = 2000;

// --- Control tuning -------------------------------------------------------
// Gains are expressed as fractions of full heater power (output range 0..1).
//   Kp : how hard to push per degree of error. With the leadband removed the
//        PID now sees the full error to the target, so this is much smaller
//        than before. At 0.04, a 25 C error already commands full power, and
//        the P term falls below the ~15% steady-state hold well before the
//        setpoint (0.04 * 5 C = 20%, 0.04 * 3 C = 12%), which - together with
//        the derivative brake - lets power taper off ahead of arrival.
//   Ki : how fast to learn the steady-state hold power (per degree-second).
//        Only active within PID_INTEGRAL_BAND_C of the setpoint, so it no
//        longer winds up during the long heat-up.
//   Kd : brake against the tank's own rate of rise (per degree-per-second),
//        split into rising/falling gains for the plant's push/coast asymmetry.
static const float PID_KP = 0.05f;
static const float PID_KI = 0.0003f;
// Rising temperature needs a strong brake to kill overshoot; a falling
// temperature only needs a gentle nudge (the plant cools slowly on its own).
static const float PID_KD_RISING = 15.0f;
static const float PID_KD_FALLING = 5.0f;
// Rolling-window rate-of-change estimate (least-squares slope over this span).
static const float PID_DERIV_WINDOW_S = 30.0f;
// Degrees around the setpoint within which the integrator is allowed to learn.
static const float PID_INTEGRAL_BAND_C = 3.0f;



static const float DEFAULT_TARGET_C = 0.0f;

// Guard against absurd dt if the loop ever stalls.
static const float DT_MIN_S = 0.05f;
static const float DT_MAX_S = 5.0f;

// ===========================================================================
//  Globals
// ===========================================================================

LED debugLED(DEBUG_LED_PIN);
ProbeBus probes(ONEWIRE_PIN);
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

SlowPWM heater(RELAY_PIN, HEATER_PWM_PERIOD_MS, RELAY_ACTIVE_HIGH);
PIDController pid(PID_KP, PID_KI, PID_KD_RISING, 0.0f, 1.0f,
                 PID_DERIV_WINDOW_S, PID_INTEGRAL_BAND_C);
TemperatureController controller(pid);

// Shared state (single-threaded loop; web handlers only read/set scalars).
volatile float g_currentTempC = NAN; // last good water reading; NAN before the first
volatile bool g_waterValid = false;  // did the water probe answer this time?
volatile float g_toteTempC = NAN;    // NAN if the probe is missing or has no role
volatile float g_roomTempC = NAN;
volatile float g_targetTempC = DEFAULT_TARGET_C;
volatile float g_heatingPower = 0.0f; // 0..1
volatile float g_pTerm = 0.0f; // proportional contribution to power
volatile float g_dTerm = 0.0f; // derivative contribution to power
volatile float g_iTerm = 0.0f; // integral contribution to power

unsigned long g_lastSampleMillis = 0;
bool g_haveFirstSample = false;

// ===========================================================================
//  Network + web server
// ===========================================================================

String jsonNumber(float value, int decimals) {
  return isnan(value) ? String("null") : String(value, decimals);
}

String stateJson() {
  return String("{\"temperature\":") + jsonNumber(g_currentTempC, 4) +
         String(",\"target\":") + String(g_targetTempC, 2) +
         String(",\"heatingPower\":") + String(g_heatingPower, 4) +
         String(",\"pTerm\":") + String(g_pTerm, 4) +
         String(",\"dTerm\":") + String(g_dTerm, 4) +
         String(",\"iTerm\":") + String(g_iTerm, 4) +
         String(",\"toteTemp\":") + jsonNumber(g_toteTempC, 4) +
         String(",\"roomTemp\":") + jsonNumber(g_roomTempC, 4) +
         String(",\"relayOn\":") + (heater.isOn() ? "1" : "0") +
         String(",\"sensorValid\":") + (g_waterValid ? "1" : "0") +
         String("}");
}

void broadcastState() { ws.textAll(stateJson()); }

void onWsEvent(AsyncWebSocket *server, AsyncWebSocketClient *client,
               AwsEventType type, void *arg, uint8_t *data, size_t len) {
  if (type == WS_EVT_CONNECT) {
    Serial.printf("WebSocket connected: client #%lu\n", (unsigned long)client->id());
    client->text(stateJson());
  }
}

void setupNetwork() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    debugLED.flash(50);
    delay(10);
  }
  debugLED.low();

  Serial.println();
  Serial.print("WiFi connected. IP address: ");
  Serial.println(WiFi.localIP());
}

void setupServer() {
  if (!LittleFS.begin(true)) {
    Serial.println("Error mounting LittleFS");
    return;
  }

  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/index.html", "text/html");
  });
  server.on("/style.css", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/style.css", "text/css");
  });
  server.on("/script.js", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/script.js", "text/javascript");
  });

  server.on("/temperature", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(g_currentTempC));
  });

  server.on("/heatingPower", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(g_heatingPower));
  });

  server.on("/targetTemp", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "text/plain", String(g_targetTempC));
  });

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  server.on("/setTargetTemperature", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (request->hasParam("target", true)) {
      const float target = request->getParam("target", true)->value().toFloat();
      g_targetTempC = target;
      controller.setTarget(target); // ramp handles the transition smoothly
      request->send(200, "text/plain", String(target));
    } else {
      request->send(400, "text/plain", "Missing 'target' parameter");
    }
  });

  server.on("/probes", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", probes.json());
  });

  // address: 16 hex digits, role: water, tote, room or none, offset: in °C
  server.on("/probes", HTTP_POST, [](AsyncWebServerRequest *request) {
    bath::ProbeAddress address;
    if (!request->hasParam("address", true) || !request->hasParam("role", true) ||
        !bath::parse_address(request->getParam("address", true)->value().c_str(), address)) {
      request->send(400, "text/plain", "Missing or wrong 'address' or 'role'");
      return;
    }
    const String roleName = request->getParam("role", true)->value();
    if (roleName == "none") {
      probes.unassign(address);
      request->send(200, "text/plain", "OK");
      return;
    }
    bath::Role role;
    const float offset = request->hasParam("offset", true)
                             ? request->getParam("offset", true)->value().toFloat()
                             : 0.0f;
    if (!bath::parse_role(roleName.c_str(), role) || !probes.assign(address, role, offset)) {
      request->send(400, "text/plain", "Unknown role, or offset beyond 5 C");
      return;
    }
    request->send(200, "text/plain", "OK");
  });

  server.begin();
}

// ===========================================================================
//  Control
// ===========================================================================

void runControlStep(unsigned long now, float tempC) {
  float dt;
  if (!g_haveFirstSample) {
    controller.reset(tempC);
    g_haveFirstSample = true;
    dt = 0.0f;
  } else {
    dt = (now - g_lastSampleMillis) / 1000.0f;
    dt = constrain(dt, DT_MIN_S, DT_MAX_S);
  }
  g_lastSampleMillis = now;

  const float power = controller.update(tempC, dt);

  g_currentTempC = tempC;
  g_heatingPower = power;
  g_pTerm = controller.pid().pTerm();
  g_dTerm = controller.pid().dTerm();
  g_iTerm = controller.pid().iTerm();
  heater.setDuty(power);
}

void heaterOff() {
  heater.off();
  g_heatingPower = 0.0f;
}

// Once per second, when the probes have been read.
void onReadings(unsigned long now) {
  const ProbeBus::Reading &tote = probes.reading(bath::Role::tote);
  const ProbeBus::Reading &room = probes.reading(bath::Role::room);
  g_toteTempC = tote.valid ? tote.tempC : NAN;
  g_roomTempC = room.valid ? room.tempC : NAN;

  // A different water probe means the old target can't be trusted, so start again from zero.
  if (probes.waterProbeChanged()) {
    heaterOff();
    controller.setTarget(DEFAULT_TARGET_C);
    g_targetTempC = DEFAULT_TARGET_C;
    g_currentTempC = NAN;
    g_haveFirstSample = false;
  }

  const ProbeBus::Reading &water = probes.reading(bath::Role::water);
  g_waterValid = water.valid;
  if (water.valid) {
    runControlStep(now, water.tempC);
  } else if (!g_haveFirstSample || now - g_lastSampleMillis > WATER_TIMEOUT_MS) {
    heaterOff();
  }
  broadcastState();
}

// ===========================================================================
//  Arduino entry points
// ===========================================================================

void setup() {
  heater.begin(); // first, so the relay is off as early as possible
  debugLED.begin();
  Serial.begin(115200);

  controller.setTarget(DEFAULT_TARGET_C);
  g_targetTempC = DEFAULT_TARGET_C;

  // Asymmetric derivative braking: strong on the way up, gentle on the way down.
  controller.pid().setDerivativeGains(PID_KD_RISING, PID_KD_FALLING);

  setupNetwork();
  probes.begin();
  setupServer();
}

void loop() {
  const unsigned long now = millis();

  debugLED.flash(1500);

  if (probes.update(now)) {
    onReadings(now);
  }

  // Realise the requested heater power via slow PWM every loop.
  heater.update();

  yield();
}
