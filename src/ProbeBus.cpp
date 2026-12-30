#include "ProbeBus.hpp"

#include <Preferences.h>

#include <algorithm>

using bath::ProbeAddress;
using bath::ProbeRoles;
using bath::Role;

static const char *STORE = "probes"; // area in the ESP32's settings flash
static const char *STORE_KEY = "roles1"; // raise the number if ProbeRoles changes

void ProbeBus::begin() {
  Preferences store;
  ProbeRoles saved;
  if (store.begin(STORE, true)) {
    if (store.getBytes(STORE_KEY, &saved, sizeof(saved)) == sizeof(saved) && saved.is_valid()) {
      _roles = saved;
    }
    store.end();
  }

  _dallas.begin();
  _dallas.setResolution(12);
  _dallas.setWaitForConversion(false);
  search();
}

bool ProbeBus::update(uint32_t nowMs) {
  if (!_converting) {
    const uint32_t elapsed = nowMs - _startedMs;
    if (_started && elapsed < PERIOD_MS) {
      return false;
    }
    // Step by whole periods, so small delays don't add up. After a long one, start afresh.
    _startedMs = _started && elapsed < 2 * PERIOD_MS ? _startedMs + PERIOD_MS : nowMs;
    _started = true;
    _requestedMs = nowMs;
    _dallas.requestTemperatures(); // all probes at once
    _converting = true;
    return false;
  }
  if (nowMs - _requestedMs < CONVERSION_MS) {
    return false;
  }
  _converting = false;
  readAll();
  if (++_readCount % SEARCH_EVERY == 0) {
    search();
  }
  saveIfChanged();
  return true;
}

void ProbeBus::readAll() {
  ProbeRoles roles;
  Found found[MAX_FOUND];
  int foundCount;
  {
    std::lock_guard<std::mutex> lock(_mutex);
    roles = _roles;
    foundCount = _foundCount;
    for (int i = 0; i < foundCount; ++i) {
      found[i].address = _found[i].address;
    }
  }

  // Water comes first, so its reading is the freshest.
  for (int i = 0; i < bath::kRoles; ++i) {
    _readings[i] = {};
    const ProbeRoles::Entry &entry = roles[static_cast<Role>(i)];
    if (!entry.assigned) {
      continue;
    }
    _readings[i].offsetC = entry.offset_C;
    if (_filterAddress[i] != entry.address) {
      _filterAddress[i] = entry.address;
      _filters[i] = {};
    }
    const float raw = _dallas.getTempC(entry.address.data(), 1); // asks once more on an error
    _pause();
    if (!_filters[i].accept(raw)) {
      continue;
    }
    _readings[i].valid = true;
    _readings[i].tempC = raw + entry.offset_C;
    for (int j = 0; j < foundCount; ++j) {
      if (found[j].address == entry.address) {
        found[j].rawC = raw;
      }
    }
  }

  // Probes without a role are only read for the setup page.
  for (int j = 0; j < foundCount; ++j) {
    if (roles.role_of(found[j].address) < 0) {
      const float raw = _dallas.getTempC(found[j].address.data());
      _pause();
      if (raw > DEVICE_DISCONNECTED_C) {
        found[j].rawC = raw;
      }
    }
  }

  std::lock_guard<std::mutex> lock(_mutex);
  for (int j = 0; j < foundCount; ++j) {
    _found[j].rawC = found[j].rawC;
  }
}

void ProbeBus::search() {
  Found found[MAX_FOUND];
  int count = 0;
  ProbeAddress address;
  _wire.reset_search();
  while (count < MAX_FOUND && _wire.search(address.data())) {
    _pause();
    if (bath::is_ds18b20(address)) {
      found[count++].address = address;
    }
  }

  std::lock_guard<std::mutex> lock(_mutex);
  for (int i = 0; i < count; ++i) { // keep the readings of probes that are still there
    for (int j = 0; j < _foundCount; ++j) {
      if (found[i].address == _found[j].address) {
        found[i].rawC = _found[j].rawC;
      }
    }
  }
  std::copy(found, found + count, _found);
  _foundCount = count;
}

void ProbeBus::saveIfChanged() {
  ProbeRoles roles;
  {
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_rolesChanged) {
      return;
    }
    _rolesChanged = false;
    roles = _roles;
  }
  Preferences store;
  bool saved = false;
  if (store.begin(STORE, false)) {
    saved = store.putBytes(STORE_KEY, &roles, sizeof(roles)) == sizeof(roles);
    store.end();
  }
  Serial.println(saved ? "Probe roles saved" : "Could not save the probe roles");
}

bool ProbeBus::waterProbeChanged() {
  std::lock_guard<std::mutex> lock(_mutex);
  const bool changed = _waterChanged;
  _waterChanged = false;
  return changed;
}

bool ProbeBus::assign(const ProbeAddress &address, Role role, float offsetC) {
  std::lock_guard<std::mutex> lock(_mutex);
  const ProbeRoles::Entry before = _roles[Role::water];
  if (!_roles.assign(address, role, offsetC)) {
    return false;
  }
  const ProbeRoles::Entry &after = _roles[Role::water];
  _waterChanged |= before.assigned != after.assigned || before.address != after.address;
  _rolesChanged = true;
  return true;
}

void ProbeBus::unassign(const ProbeAddress &address) {
  std::lock_guard<std::mutex> lock(_mutex);
  _waterChanged |= _roles.role_of(address) == static_cast<int>(Role::water);
  _roles.unassign(address);
  _rolesChanged = true;
}

static String probeJson(const ProbeAddress &address, const ProbeRoles &roles, float rawC) {
  const int role = roles.role_of(address);
  String out = String("{\"address\":\"") + bath::to_text(address).text + "\"";
  if (role >= 0) {
    out += String(",\"role\":\"") + bath::kRoleNames[role] + "\"";
    out += String(",\"offset\":") + String(roles[static_cast<Role>(role)].offset_C, 3);
  } else {
    out += ",\"role\":null,\"offset\":0";
  }
  out += String(",\"raw\":") + (isnan(rawC) ? String("null") : String(rawC, 4)) + "}";
  return out;
}

String ProbeBus::json() {
  std::lock_guard<std::mutex> lock(_mutex);
  String out = "{\"probes\":[";
  bool first = true;
  auto add = [&](const ProbeAddress &address, float rawC) {
    if (!first) {
      out += ",";
    }
    first = false;
    out += probeJson(address, _roles, rawC);
  };
  for (int i = 0; i < _foundCount; ++i) {
    add(_found[i].address, _found[i].rawC);
  }
  // Also list probes that have a role but are missing from the wire.
  for (int i = 0; i < bath::kRoles; ++i) {
    const ProbeRoles::Entry &entry = _roles[static_cast<Role>(i)];
    if (!entry.assigned) {
      continue;
    }
    bool present = false;
    for (int j = 0; j < _foundCount; ++j) {
      present |= _found[j].address == entry.address;
    }
    if (!present) {
      add(entry.address, NAN);
    }
  }
  return out + "]}";
}
