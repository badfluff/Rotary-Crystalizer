#include "ControlTask.hpp"

#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <time.h>

using bath::Role;

// Seconds since start. 64 bits, so it doesn't start again at 0 like millis().
static double seconds() { return esp_timer_get_time() / 1e6; }

// Restarts the board if this task hangs for 10 s. A restart switches the relay off.
static void startWatchdog() {
  const esp_task_wdt_config_t config = {
      .timeout_ms = 10000,
      .idle_core_mask = 1 << 0, // as before: also if core 0 never rests
      .trigger_panic = true,
  };
  if (esp_task_wdt_reconfigure(&config) != ESP_OK) {
    esp_task_wdt_init(&config);
  }
  esp_task_wdt_add(nullptr); // this task
}

ControlTask::ControlTask(int relayPin, bool relayActiveHigh, ProbeBus &probes)
    : _probes(probes), _heater(relayPin, PERIOD_MS, relayActiveHigh) {}

void ControlTask::begin() {
  _heater.begin();
  _commands = xQueueCreate(8, sizeof(Command));
  // Core 1, above Arduino's loop(). Wi-Fi and the web server use core 0.
  const BaseType_t started = xTaskCreatePinnedToCore(
      [](void *self) { static_cast<ControlTask *>(self)->loop(); }, "control", 8192, this, 5,
      nullptr, 1);
  if (!_commands || started != pdPASS) {
    Serial.println("Could not start the control task. The heater stays off.");
  }
}

bool ControlTask::send(const Command &command) {
  return _commands && xQueueSend(_commands, &command, 0) == pdTRUE;
}

bool ControlTask::sendPlan(Command::Type type, const bath::Plan &plan,
                           const bath::SavedState &saved) {
  {
    std::lock_guard<std::mutex> lock(_mutex);
    _nextPlan = plan;
  }
  return send({type, {}, saved});
}

ControlTask::Status ControlTask::status() {
  std::lock_guard<std::mutex> lock(_mutex);
  return _status;
}

void ControlTask::loop() {
  _probes.begin();
  // Fetching the readings takes a few dozen ms. Keep the relay on time meanwhile.
  _probes.onPause([this] { switchRelay(); });

  startWatchdog();
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    esp_task_wdt_reset();
    Command command;
    while (xQueueReceive(_commands, &command, 0) == pdTRUE) {
      handle(command);
    }
    if (_probes.update(millis())) {
      onReadings();
    }
    if (_heater.newPeriod()) {
      _bath.choose_duty(seconds());
    }
    switchRelay();
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(5));
  }
}

void ControlTask::switchRelay() {
  _bath.set_plate_power(_platePower());
  _bath.heater_allowed(seconds()); // sets the power to 0 when a limit is reached
  _heater.setDuty(_bath.duty());
  _heater.update();
}

void ControlTask::handle(const Command &command) {
  bath::Plan plan;
  if (command.type == Command::run || command.type == Command::change ||
      command.type == Command::restore) {
    std::lock_guard<std::mutex> lock(_mutex);
    plan = _nextPlan;
  }
  switch (command.type) {
  case Command::run:
    _resume.cancel();
    _bath.run(plan, seconds());
    break;
  case Command::change:
    _bath.change(plan);
    break;
  case Command::manual:
    _bath.manual(command.limits, seconds());
    break;
  case Command::stop:
    _bath.stop();
    break;
  case Command::resetFault:
    _bath.reset_fault();
    break;
  case Command::hold:
    _bath.hold(seconds());
    break;
  case Command::goOn:
    _bath.go_on(seconds());
    break;
  case Command::reheat:
    _bath.reheat(command.rate_C_per_h, seconds());
    break;
  case Command::restore:
    restoreState(command.saved, plan);
    break;
  }
}

void ControlTask::restoreState(const bath::SavedState &saved, const bath::Plan &plan) {
  _restored = true;
  if (saved.fault != bath::Fault::none) {
    _bath.restore_fault(saved.fault);
  } else if (plan && _bath.resume(plan, saved.state, seconds())) {
    _resume.start(saved, seconds());
  }
}

void ControlTask::onReadings() {
  if (_probes.waterProbeChanged()) {
    _bath.water_probe_changed();
    _waterC = NAN;
  }
  const double now = seconds();
  const time_t clock = time(nullptr);
  double recipe_s;
  if (_bath.mode() != bath::Mode::running) {
    _resume.cancel();
  } else if (_resume.ready(now, clock > 1700000000 ? clock : 0, recipe_s)) {
    _bath.continue_recipe(recipe_s, now);
  }
  const ProbeBus::Reading &water = _probes.reading(Role::water);
  const ProbeBus::Reading &tote = _probes.reading(Role::tote);
  const ProbeBus::Reading &room = _probes.reading(Role::room);
  if (water.valid) {
    _waterC = water.tempC;
    _bath.on_reading(now - _probes.readingAgeMs() / 1000.0, now, water.tempC);
  }

  Status status;
  status.mode = _bath.mode();
  status.fault = _bath.fault();
  status.waterValid = water.valid;
  status.waterC = _waterC;
  status.toteC = tote.valid ? tote.tempC : NAN;
  status.roomC = room.valid ? room.tempC : NAN;
  status.offsetsC[0] = water.offsetC;
  status.offsetsC[1] = tote.offsetC;
  status.offsetsC[2] = room.offsetC;
  status.targetC = _bath.target_C(now);
  status.plan = _bath.plan();
  status.runTime_s = status.plan ? _bath.recipe_time_s(now) : 0;
  status.duty = _bath.duty();
  for (int i = 0; i < bath::BathControl::kMaxTelemetry; ++i) {
    status.telemetry[i] = _bath.telemetry(i);
  }
  status.relayOn = _heater.isOn();
  status.manualLeft_s = _bath.manual_time_left_s(now);
  status.hold = _bath.hold();
  status.recipeC = _bath.recipe_C(now);
  status.state = _bath.state(now);
  status.restored = _restored;
  status.waitingForClock = _resume.waiting();

  {
    std::lock_guard<std::mutex> lock(_mutex);
    status.count = _status.count + 1;
    _status = status;
  }
  _onStatus(status);
}
