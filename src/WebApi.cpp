#include "WebApi.hpp"

#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <bathcore/controller_data.hpp>
#include <bathcore/run_json.hpp>
#include <esp_timer.h>
#include <time.h>

static AsyncWebServer server(80);
static ControlTask *control;
static ProbeBus *probes;
static const RestartLog *restarts;
static LogStore *logStore;
static RunStore *runs;
static SmartPlug *plug;
static Alerts *alerts;
static const Updates *updates;
static const char *password;

// --- Answers ---

static void sendJson(AsyncWebServerRequest *request, const JsonDocument &json) {
  String text;
  serializeJson(json, text);
  request->send(200, "application/json", text);
}

static void refuse(AsyncWebServerRequest *request, int code, const char *reason) {
  request->send(code, "text/plain", reason);
}

// Fewer decimals, so the text stays short. NaN becomes null in JSON.
static double rounded(double value) { return round(value * 10000) / 10000; }

// GET /api/status: the names are the same as in the CSV files.
static void onStatus(AsyncWebServerRequest *request) {
  const ControlTask::Status s = control->status();
  JsonDocument json;
  json["temperature"] = rounded(s.waterC);
  json["target"] = rounded(s.targetC);
  json["heating_power"] = rounded(s.duty);
  json["T_tote"] = rounded(s.toteC);
  json["T_room"] = rounded(s.roomC);
  json["relay_on"] = s.relayOn;
  json["sensor_valid"] = s.waterValid;
  json["control_mode"] = bath::kModeNames[static_cast<int>(s.mode)];
  json["fault"] = bath::kFaultNames[static_cast<int>(s.fault)];
  json["manual_left_s"] = round(s.manualLeft_s);

  const JsonObject terms = json["terms"].to<JsonObject>();
  if (s.plan) {
    const bathsim::ControllerApi &controller = *s.plan->controller;
    const DataTable table = data_table(controller); // the same values as in the log
    for (int i = 0; i < table.count; ++i) {
      const int at = bath::telemetry_index(controller, table.fields[i]);
      if (at >= 0 && at < bath::BathControl::kMaxTelemetry) {
        terms[table.fields[i].name] = rounded(s.telemetry[at]);
      }
    }
    const JsonObject run = json["run"].to<JsonObject>();
    run["number"] = s.plan->number;
    run["controller"] = controller.name;
    run["time_s"] = round(s.runTime_s);
    run["hold"] = bath::kHoldNames[static_cast<int>(s.hold)];
    run["recipe_C"] = rounded(s.recipeC);
    run["waiting_for_clock"] = s.waitingForClock; // after a restart
    run["end_s"] = round(s.plan->recipe.end_s()); // 0 for a single target
  }

  const JsonObject log = json["log"].to<JsonObject>();
  log["ready"] = logStore->ready();
  if (logStore->ready()) {
    log["name"] = logStore->name();
    log["oldest"] = logStore->oldest();
    log["newest"] = logStore->newest();
  }

  const JsonObject firmware = json["firmware"].to<JsonObject>();
  firmware["version"] = updates->version();
  firmware["on_trial"] = updates->onTrial();
  firmware["went_back"] = updates->wentBack();

  const Alerts::State a = alerts->state();
  const JsonObject alertState = json["alerts"].to<JsonObject>();
  alertState["configured"] = a.configured;
  alertState["waiting"] = a.waiting;
  alertState["problem"] = a.problem;

  const SmartPlug::State p = plug->state();
  if (!p.address.isEmpty()) {
    const JsonObject entry = json["plug"].to<JsonObject>();
    entry["address"] = p.address;
    entry["powered"] = p.powered;
    entry["watts"] = rounded(p.watts);
    entry["since_answer_s"] = isfinite(p.sinceAnswer_s) ? round(p.sinceAnswer_s) : NAN;
    entry["problem"] = p.problem;
  }

  const time_t now = time(nullptr);
  json["time"] = now > 1700000000 ? now : 0; // 0 while the clock isn't set
  json["uptime_s"] = esp_timer_get_time() / 1000000;
  json["starts"] = restarts->starts();
  json["free_memory"] = esp_get_free_heap_size();
  json["lowest_memory"] = esp_get_minimum_free_heap_size();
  json["wifi_signal"] = WiFi.RSSI();
  sendJson(request, json);
}

// --- Requests that change something ---

// Handles a request only if it carries the password. A header, unlike a form field or a cookie,
// can't be sent by some other web page that is open in the same browser.
static bool hasPassword(AsyncWebServerRequest *request) {
  // The senders write special characters as %xx, because a header can't carry all of them.
  return request->hasHeader("X-Password") &&
         request->urlDecode(request->header("X-Password")) == password;
}

using JsonHandler = void (*)(AsyncWebServerRequest *request, JsonDocument &body);

// Registers an address that takes JSON and needs the password. An empty body is allowed.
static void onPost(const char *path, JsonHandler handler) {
  static constexpr size_t MAX_BODY = 8192;
  server.on(
      path, HTTP_POST,
      [handler](AsyncWebServerRequest *request) {
        if (!hasPassword(request)) {
          refuse(request, 401, "Wrong or missing password");
          return;
        }
        if (request->contentLength() > MAX_BODY) {
          refuse(request, 413, "Too long");
          return;
        }
        JsonDocument body;
        const char *text = static_cast<const char *>(request->_tempObject);
        if (text && deserializeJson(body, text)) {
          refuse(request, 400, "This isn't valid JSON");
          return;
        }
        handler(request, body);
      },
      nullptr,
      // The body arrives in pieces. The request frees _tempObject when it is done.
      [](AsyncWebServerRequest *request, uint8_t *data, size_t size, size_t index, size_t total) {
        if (total > MAX_BODY || !hasPassword(request)) {
          return;
        }
        if (index == 0 && !request->_tempObject) {
          request->_tempObject = calloc(total + 1, 1); // zeros, so the text always has an end
        }
        if (request->_tempObject && index + size <= total) {
          memcpy(static_cast<char *>(request->_tempObject) + index, data, size);
        }
      });
}

static void send(AsyncWebServerRequest *request, const ControlTask::Command &command) {
  if (control->send(command)) {
    request->send(200, "text/plain", "OK");
  } else {
    refuse(request, 503, "Busy, try again");
  }
}

// Heating can't start in a fault or without a water reading. Answers the request if so.
static bool refusedToHeat(AsyncWebServerRequest *request) {
  const ControlTask::Status s = control->status();
  if (updates->busy()) {
    refuse(request, 503, "An update is being received");
    return true;
  }
  if (!s.restored && logStore->available()) {
    refuse(request, 503, "Still starting, try again in a few seconds");
    return true;
  }
  if (s.mode == bath::Mode::fault) {
    refuse(request, 409, "The heater is locked. Reset the fault first");
    return true;
  }
  if (!plug->powered()) {
    refuse(request, 409, "The smart plug doesn't answer or is off");
    return true;
  }
  if (!s.waterValid) {
    refuse(request, 409, "The water probe doesn't answer, or no probe has that role");
    return true;
  }
  return false;
}

static void sendPlan(AsyncWebServerRequest *request, bool sent) {
  if (sent) {
    request->send(200, "text/plain", "OK");
  } else {
    refuse(request, 503, "Busy, try again");
  }
}

// Another target or other settings for the run that is going on.
static void sendChange(AsyncWebServerRequest *request, const bath::Plan &plan) {
  if (runs->update(*plan)) {
    sendPlan(request, control->change(plan));
  } else {
    refuse(request, 500, "Could not save the change, so the run goes on without it");
  }
}

// POST /api/run: see run_json.hpp for what it takes.
static void onRun(AsyncWebServerRequest *request, JsonDocument &body) {
  auto plan = std::make_shared<bath::RunPlan>();
  const std::string error = bath::read_plan(body.as<JsonVariantConst>(), *plan);
  if (!error.empty()) {
    refuse(request, 400, error.c_str());
    return;
  }
  if (refusedToHeat(request)) {
    return;
  }
  const bath::Plan current = control->status().plan;
  if (!current) {
    plan->number = runs->newNumber();
    // Before it starts, because without its record a run can't go on after a restart.
    if (!runs->save(*plan, logStore->newest() + 1)) {
      refuse(request, 500, "Could not save the run, so it doesn't start. The flash may be damaged");
      return;
    }
    sendPlan(request, control->run(plan));
  } else if (current->recipe.is_constant() && plan->recipe.is_constant() &&
             body["controller"].isNull() && body["settings"].isNull()) {
    // Another target while it holds one: the same run goes on.
    auto changed = std::make_shared<bath::RunPlan>(*current);
    changed->recipe = plan->recipe;
    sendChange(request, changed);
  } else {
    refuse(request, 409, "A run is going on. Stop it first");
  }
}

// POST /api/run/settings {"Kp": 0.2}: for the run that is going on
static void onRunSettings(AsyncWebServerRequest *request, JsonDocument &body) {
  const bath::Plan current = control->status().plan;
  if (!current) {
    refuse(request, 409, "There is no run");
    return;
  }
  auto changed = std::make_shared<bath::RunPlan>(*current);
  const std::string error = bath::read_settings(body.as<JsonVariantConst>(), *changed);
  if (!error.empty()) {
    refuse(request, 400, error.c_str());
    return;
  }
  sendChange(request, changed);
}

// Checks what BathControl would refuse, to say why.
static bool refusedToChangeHold(AsyncWebServerRequest *request, bool wantHold) {
  const ControlTask::Status s = control->status();
  const bool held = s.hold == bath::Hold::by_hand || s.hold == bath::Hold::too_cold;
  if (!s.plan || s.plan->recipe.is_constant()) {
    refuse(request, 409, "No recipe is running");
  } else if (s.waitingForClock) {
    refuse(request, 409, "Still waiting for the time after a restart, try again soon");
  } else if (wantHold == held) {
    refuse(request, 409, held ? "The run is on hold already" : "The run isn't on hold");
  } else {
    return false;
  }
  return true;
}

// POST /api/run/hold: the recipe stands still at the present target
static void onHold(AsyncWebServerRequest *request, JsonDocument &) {
  if (!refusedToChangeHold(request, true)) {
    send(request, {ControlTask::Command::hold, {}});
  }
}

// POST /api/run/continue: go on with the recipe from the present temperature
static void onContinue(AsyncWebServerRequest *request, JsonDocument &) {
  if (refusedToChangeHold(request, false)) {
    return;
  }
  const ControlTask::Status s = control->status();
  if (s.plan->recipe.time_at_or_below(s.state.held_C, s.state.recipe_s) < 0) {
    refuse(request, 409, "The rest of the recipe is warmer than the bath. Reheat or stop");
    return;
  }
  send(request, {ControlTask::Command::goOn, {}});
}

// POST /api/run/reheat {"rate_C_per_h": 2}: warm up to where the recipe stopped, then go on
static void onReheat(AsyncWebServerRequest *request, JsonDocument &body) {
  const double rate = bath::json_number(body["rate_C_per_h"]);
  if (!(rate > 0 && rate <= bath::BathControl::kMaxReheat_C_per_h)) {
    refuse(request, 400, "rate_C_per_h must be above 0, up to 10");
  } else if (!refusedToChangeHold(request, false)) {
    send(request, {ControlTask::Command::reheat, {}, {}, rate});
  }
}

// POST /api/alerts/test
static void onTestAlert(AsyncWebServerRequest *request, JsonDocument &) {
  if (!alerts->state().configured) {
    refuse(request, 409, "Secrets.hpp has no NTFY_CHANNEL");
    return;
  }
  alerts->add("Test", "Alerts from the crystallizer arrive here.", false);
  request->send(200, "text/plain", "OK");
}

// GET /api/run: the whole run that is going on, or null
static void onGetRun(AsyncWebServerRequest *request) {
  JsonDocument json;
  if (const bath::Plan plan = control->status().plan) {
    bath::write_plan(*plan, json.to<JsonObject>());
  }
  sendJson(request, json);
}

// GET /api/controllers: every controller with its settings
static void onControllers(AsyncWebServerRequest *request) {
  JsonDocument json;
  for (int i = 0; i < controller_count(); ++i) {
    const bathsim::ControllerApi &controller = controller_at(i);
    const JsonObject entry = json.add<JsonObject>();
    entry["name"] = controller.name;
    entry["doc"] = controller.doc;
    const JsonArray settings = entry["settings"].to<JsonArray>();
    for (int j = 0; j < controller.n_params; ++j) {
      const bathsim::ParamInfo &info = controller.params[j];
      const JsonObject setting = settings.add<JsonObject>();
      setting["name"] = info.name;
      setting["default"] = default_setting(controller, j);
      setting["min"] = info.min;
      setting["max"] = info.max;
      setting["unit"] = info.unit;
      setting["doc"] = info.doc;
    }
  }
  sendJson(request, json);
}

// POST /api/manual {"power": 0.5, "max_temperature": 60, "minutes": 30}
static void onManual(AsyncWebServerRequest *request, JsonDocument &body) {
  bath::ManualSettings limits;
  limits.duty = bath::json_number(body["power"]);
  limits.max_C = bath::json_number(body["max_temperature"]);
  limits.time_s = bath::json_number(body["minutes"]) * 60;
  if (!bath::BathControl::manual_ok(limits)) {
    refuse(request, 400, "Allowed: power 0 to 100 %, up to 80 C, up to 1440 minutes. All are needed");
  } else if (!refusedToHeat(request)) {
    send(request, {ControlTask::Command::manual, limits});
  }
}

// POST /api/probes {"address": 16 hex digits, "role": "water", "tote", "room" or null, "offset": 0.1}
static void onSetProbe(AsyncWebServerRequest *request, JsonDocument &body) {
  bath::ProbeAddress address;
  if (!bath::parse_address(body["address"] | "", address)) {
    refuse(request, 400, "Missing or wrong address");
    return;
  }
  if (body["role"].isNull()) {
    probes->unassign(address);
    request->send(200, "text/plain", "OK");
    return;
  }
  bath::Role role;
  if (!bath::parse_role(body["role"] | "", role) ||
      !probes->assign(address, role, bath::json_number(body["offset"]))) {
    refuse(request, 400, "Unknown role, or the offset isn't a number from -5 to 5 C");
    return;
  }
  request->send(200, "text/plain", "OK");
}

// POST /api/plug {"address": "192.168.1.50"}, or "" for no plug
static void onSetPlug(AsyncWebServerRequest *request, JsonDocument &body) {
  if (!body["address"].is<const char *>() || !plug->setAddress(body["address"].as<String>())) {
    refuse(request, 400, "The address must be an IP address or a name, without http://");
    return;
  }
  request->send(200, "text/plain", "OK");
}

// --- The log ---

// One line of JSON with everything that is needed to understand the entries from `next` on.
static std::string logHead(uint32_t oldest, uint32_t newest, uint32_t next) {
  JsonDocument json;
  json["name"] = logStore->name();
  json["oldest"] = oldest;
  json["newest"] = newest;
  bath::write_data_tables(json["controllers"].to<JsonArray>());
  const JsonArray list = json["runs"].to<JsonArray>();
  for (const bath::RunRecord &record : runs->since(next)) {
    record.write(list.add<JsonObject>());
  }
  std::string text;
  serializeJson(json, text);
  text += '\n';
  return text;
}

// GET /api/log?after=N: a line of JSON, see above, then all entries after number N as they are in
// the flash, 32 bytes each.
static void onLog(AsyncWebServerRequest *request) {
  if (!logStore->ready()) {
    request->send(503, "text/plain", "The log isn't ready");
    return;
  }
  logStore->collected();
  // The answer is made piece by piece while it is sent, because 1 MB doesn't fit in memory.
  struct Progress {
    uint32_t next, newest;
    bath::LogEntry entry;
    size_t sent = sizeof(bath::LogEntry); // bytes of `entry` that are done
    std::shared_ptr<const std::string> head;
    size_t headSent = 0;
  };
  Progress progress;
  const uint32_t oldest = logStore->oldest();
  progress.newest = logStore->newest();
  const uint32_t after =
      request->hasParam("after") ? strtoul(request->getParam("after")->value().c_str(), nullptr, 10)
                                 : 0;
  progress.next = after >= progress.newest ? progress.newest + 1 : max(after + 1, oldest);
  progress.head = std::make_shared<const std::string>(logHead(oldest, progress.newest, progress.next));

  AsyncWebServerResponse *response = request->beginChunkedResponse(
      "application/octet-stream", [progress](uint8_t *buffer, size_t size, size_t) mutable {
        size_t used = min(size, progress.head->size() - progress.headSent);
        memcpy(buffer, progress.head->data() + progress.headSent, used);
        progress.headSent += used;
        while (used < size) {
          if (progress.sent == sizeof(progress.entry)) {
            // Skip numbers that a power cut left unused.
            while (progress.next <= progress.newest &&
                   !logStore->read(progress.next, progress.entry)) {
              ++progress.next;
            }
            if (progress.next > progress.newest) {
              break; // 0 bytes mean the end
            }
            ++progress.next;
            progress.sent = 0;
          }
          const size_t n = min(size - used, sizeof(progress.entry) - progress.sent);
          memcpy(buffer + used, reinterpret_cast<uint8_t *>(&progress.entry) + progress.sent, n);
          progress.sent += n;
          used += n;
        }
        return used;
      });
  request->send(response);
}

// --- Everything together ---

void startWebApi(ControlTask &controlTask, ProbeBus &probeBus, const RestartLog &restartLog,
                 LogStore &log, RunStore &runStore, SmartPlug &smartPlug, Alerts &alertSender,
                 const Updates &updater, const char *commandPassword) {
  control = &controlTask;
  probes = &probeBus;
  restarts = &restartLog;
  logStore = &log;
  runs = &runStore;
  plug = &smartPlug;
  alerts = &alertSender;
  updates = &updater;
  password = commandPassword;

  if (!LittleFS.begin(true)) {
    Serial.println("Error mounting LittleFS: the page is missing, but commands work");
  }
  server.on("/api/status", HTTP_GET, onStatus);
  server.on("/api/log", HTTP_GET, onLog);
  server.on("/api/probes", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", probes->json());
  });
  server.on("/api/restarts", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", restarts->json());
  });
  server.on("/api/controllers", HTTP_GET, onControllers);
  server.on("/api/run", HTTP_GET, onGetRun);
  onPost("/api/run/settings", onRunSettings); // before /api/run, which would take it too
  onPost("/api/run/hold", onHold);
  onPost("/api/run/continue", onContinue);
  onPost("/api/run/reheat", onReheat);
  onPost("/api/run", onRun);
  onPost("/api/alerts/test", onTestAlert);
  onPost("/api/manual", onManual);
  onPost("/api/stop", [](AsyncWebServerRequest *request, JsonDocument &) {
    send(request, {ControlTask::Command::stop, {}});
  });
  onPost("/api/fault/reset", [](AsyncWebServerRequest *request, JsonDocument &) {
    send(request, {ControlTask::Command::resetFault, {}});
  });
  onPost("/api/probes", onSetProbe);
  onPost("/api/plug", onSetPlug);

  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html"); // last: any other GET
  server.begin();
}
