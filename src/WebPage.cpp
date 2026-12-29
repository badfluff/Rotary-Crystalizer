#include "WebPage.hpp"

#include <ESPAsyncWebServer.h>
#include <LittleFS.h>

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static ControlTask *control;
static ProbeBus *probes;
static const RestartLog *restarts;
static const char *password;

static String jsonNumber(float value, int decimals) {
  return isnan(value) ? String("null") : String(value, decimals);
}

static String stateJson() {
  const ControlTask::Status s = control->status();
  return String("{\"temperature\":") + jsonNumber(s.waterC, 4) +
         ",\"target\":" + String(s.targetC, 2) +
         ",\"heatingPower\":" + String(s.duty, 4) +
         ",\"pTerm\":" + String(s.terms[0], 4) +
         ",\"iTerm\":" + String(s.terms[1], 4) +
         ",\"dTerm\":" + String(s.terms[2], 4) +
         ",\"toteTemp\":" + jsonNumber(s.toteC, 4) +
         ",\"roomTemp\":" + jsonNumber(s.roomC, 4) +
         ",\"relayOn\":" + (s.relayOn ? "1" : "0") +
         ",\"sensorValid\":" + (s.waterValid ? "1" : "0") +
         ",\"mode\":\"" + bath::kModeNames[static_cast<int>(s.mode)] +
         "\",\"fault\":\"" + bath::kFaultNames[static_cast<int>(s.fault)] +
         "\",\"manualLeft\":" + String(s.manualLeft_s, 0) + "}";
}

void broadcastState() {
  ws.cleanupClients(); // forget browsers that went away without saying so
  if (ws.count() > 0) {
    ws.textAll(stateJson());
  }
}

// Handles a request only if it carries the password. A header, unlike a form field or a cookie,
// can't be sent by some other web page that is open in the same browser.
static ArRequestHandlerFunction withPassword(ArRequestHandlerFunction handler) {
  return [handler](AsyncWebServerRequest *request) {
    // The senders write special characters as %xx, because a header can't carry all of them.
    if (request->hasHeader("X-Password") &&
        request->urlDecode(request->header("X-Password")) == password) {
      handler(request);
    } else {
      request->send(401, "text/plain", "Wrong or missing password");
    }
  };
}

// A number from a form field. False if it is missing or isn't a number.
static bool readNumber(AsyncWebServerRequest *request, const char *name, double &value) {
  if (!request->hasParam(name, true)) {
    return false;
  }
  const String text = request->getParam(name, true)->value();
  char *end = nullptr;
  value = strtod(text.c_str(), &end);
  return end != text.c_str() && *end == '\0' && isfinite(value);
}

static void send(AsyncWebServerRequest *request, const ControlTask::Command &command) {
  if (control->send(command)) {
    request->send(200, "text/plain", "OK");
  } else {
    request->send(503, "text/plain", "Busy, try again");
  }
}

// Heating can't start in a fault or without a water reading. Answers the request if so.
static bool refusedToHeat(AsyncWebServerRequest *request) {
  const ControlTask::Status s = control->status();
  if (s.mode == bath::Mode::fault) {
    request->send(409, "text/plain", "The heater is locked. Reset the fault first");
    return true;
  }
  if (!s.waterValid) {
    request->send(409, "text/plain", "The water probe doesn't answer, or no probe has that role");
    return true;
  }
  return false;
}

static void onSetTarget(AsyncWebServerRequest *request) {
  ControlTask::Command command{ControlTask::Command::run, 0, {}};
  if (!readNumber(request, "target", command.target_C) ||
      !bath::BathControl::target_ok(command.target_C)) {
    request->send(400, "text/plain", "The target must be a number from 0 to 80 C");
    return;
  }
  if (!refusedToHeat(request)) {
    send(request, command);
  }
}

// power in %, maxTemp in °C, minutes
static void onManual(AsyncWebServerRequest *request) {
  ControlTask::Command command{ControlTask::Command::manual, 0, {}};
  double power, minutes;
  if (!readNumber(request, "power", power) || !readNumber(request, "minutes", minutes) ||
      !readNumber(request, "maxTemp", command.limits.max_C)) {
    request->send(400, "text/plain", "Fill in power, highest temperature and minutes");
    return;
  }
  command.limits.duty = power / 100;
  command.limits.time_s = minutes * 60;
  if (!bath::BathControl::manual_ok(command.limits)) {
    request->send(400, "text/plain", "Allowed: 0 to 100 %, 0 to 80 C, up to 1440 minutes");
    return;
  }
  if (!refusedToHeat(request)) {
    send(request, command);
  }
}

// address: 16 hex digits, role: water, tote, room or none, offset in °C
static void onSetProbe(AsyncWebServerRequest *request) {
  bath::ProbeAddress address;
  if (!request->hasParam("address", true) || !request->hasParam("role", true) ||
      !bath::parse_address(request->getParam("address", true)->value().c_str(), address)) {
    request->send(400, "text/plain", "Missing or wrong 'address' or 'role'");
    return;
  }
  const String roleName = request->getParam("role", true)->value();
  if (roleName == "none") {
    probes->unassign(address);
    request->send(200, "text/plain", "OK");
    return;
  }
  bath::Role role;
  double offset = 0;
  if ((request->hasParam("offset", true) && !readNumber(request, "offset", offset)) ||
      !bath::parse_role(roleName.c_str(), role) || !probes->assign(address, role, offset)) {
    request->send(400, "text/plain", "Unknown role, or offset beyond 5 C");
    return;
  }
  request->send(200, "text/plain", "OK");
}

void startWebPage(ControlTask &controlTask, ProbeBus &probeBus, const RestartLog &restartLog,
                  const char *commandPassword) {
  control = &controlTask;
  probes = &probeBus;
  restarts = &restartLog;
  password = commandPassword;

  if (!LittleFS.begin(true)) {
    Serial.println("Error mounting LittleFS: the page is missing, but commands work");
  }
  server.on("/setTargetTemperature", HTTP_POST, withPassword(onSetTarget));
  server.on("/manual", HTTP_POST, withPassword(onManual));
  server.on("/stop", HTTP_POST, withPassword([](AsyncWebServerRequest *request) {
    send(request, {ControlTask::Command::stop, 0, {}});
  }));
  server.on("/resetFault", HTTP_POST, withPassword([](AsyncWebServerRequest *request) {
    send(request, {ControlTask::Command::resetFault, 0, {}});
  }));
  server.on("/probes", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", probes->json());
  });
  server.on("/probes", HTTP_POST, withPassword(onSetProbe));
  server.on("/system", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", restarts->json());
  });

  ws.onEvent([](AsyncWebSocket *, AsyncWebSocketClient *client, AwsEventType type, void *,
                uint8_t *, size_t) {
    if (type == WS_EVT_CONNECT) {
      client->text(stateJson());
    }
  });
  server.addHandler(&ws);
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html"); // last: any other GET
  server.begin();
}
