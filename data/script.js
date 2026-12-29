// The page asks the ESP32 for its state every 2 seconds and sends commands. It stores nothing but
// the password, and needs no other files, so it also works without internet.

const STATUS_REFRESH_MS = 2000;
const SENSOR_REFRESH_MS = 2000;
const RESTART_REFRESH_MS = 60000;
const NO_ANSWER_MS = 5000;

const MODES = { idle: 'Off', running: 'Running', manual: 'Manual', fault: 'Locked' };
const FAULTS = {
  too_hot: 'The water was hotter than 85 °C.',
  not_warming: 'The heater ran at 50% or more for 10 minutes and the water warmed by less than 1 °C. Check that the water probe is in the water and the hot plate is on.',
  bad_controller: 'The controller returned an invalid number.',
  crashes: 'The ESP32 crashed 3 times within 10 minutes, so the run was not continued. The ESP32 panel lists the restarts.',
};
const RESTART_REASONS = {
  power_on: 'Power on, reset button or upload',
  software: 'Restarted by the firmware',
  crash: 'Crash',
  watchdog: 'Got stuck, restarted by the watchdog',
  low_voltage: 'Supply voltage too low',
  unknown: 'Unknown reason',
};
const PROBE_ROLES = { none: 'No role', water: 'Water', tote: 'Tote air', room: 'Room' };

const byId = (id) => document.getElementById(id);

function setStatus(message, error = false) {
  byId('updateStatus').textContent = message;
  byId('updateStatus').classList.toggle('error', error);
}

// A new element with a class and a text.
function element(tag, className, text = '') {
  const created = document.createElement(tag);
  created.className = className;
  created.textContent = text;
  return created;
}

// --- Talking to the ESP32 ---

async function get(path) {
  const response = await fetch(path, { signal: AbortSignal.timeout(NO_ANSWER_MS) });
  if (!response.ok) {
    throw new Error(await response.text());
  }
  return response.json();
}

const passwordInput = byId('password');
passwordInput.value = localStorage.getItem('bathPassword') ?? '';
passwordInput.addEventListener('change', () => localStorage.setItem('bathPassword', passwordInput.value));

// Asks the ESP32 to change something. Fails with its reason if it refuses.
async function post(path, content = {}) {
  const response = await fetch(path, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      'X-Password': encodeURIComponent(passwordInput.value),
    },
    body: JSON.stringify(content),
  });
  if (!response.ok) {
    throw new Error(await response.text());
  }
}

function sendCommand(path, content) {
  post(path, content)
    .then(refreshStatus)
    .catch((error) => alert(`Not done: ${error.message}`));
}

// Calls a function again and again, each time after it has finished.
async function repeat(work, pause_ms) {
  for (;;) {
    await work();
    await new Promise((resolve) => setTimeout(resolve, pause_ms));
  }
}

// --- Live values ---

const formatTemperature = (value) => (value === null ? '–' : `${value.toFixed(2)} °C`);
const formatPercent = (value) => `${Math.round(value * 100)} %`;

// The controller's internal values get a card each. Which ones there are depends on the controller.
function showTerms(terms) {
  Object.entries(terms).forEach(([name, value]) => {
    let card = byId(`term-${name}`);
    if (!card) {
      card = element('div', 'metric-card term');
      card.id = `term-${name}`;
      card.append(element('span', 'metric-label', name.replaceAll('_', ' ')), element('span', 'metric-value'));
      byId('metrics').append(card);
    }
    card.lastChild.textContent = value.toFixed(3);
  });
  document.querySelectorAll('.term').forEach((card) => {
    if (!(card.id.slice('term-'.length) in terms)) card.remove();
  });
}

function showStatus(status) {
  byId('temperature').textContent = formatTemperature(status.temperature);
  byId('targetTemp').textContent = formatTemperature(status.target);
  byId('toteTemp').textContent = formatTemperature(status.T_tote);
  byId('roomTemp').textContent = formatTemperature(status.T_room);
  byId('heatingPower').textContent = formatPercent(status.heating_power);
  byId('relayState').textContent = status.relay_on ? 'On' : 'Off';
  showTerms(status.terms);

  let mode = MODES[status.control_mode] ?? status.control_mode;
  if (status.control_mode === 'manual') mode += `, ${Math.ceil(status.manual_left_s / 60)} min left`;
  if (status.run) {
    const { number, controller, time_s: time, end_s: end } = status.run;
    mode += `, run ${number} with ${controller}`;
    if (end > 0) mode += time < end ? `, ${formatDuration(time)} of ${formatDuration(end)}` : ', recipe finished';
    if (status.run.waiting_for_clock) mode += '. Went on after a restart, the target waits until the ESP32 knows the time';
  }
  byId('mode').textContent = mode;
  showHold(status);
  byId('faultPanel').hidden = status.fault === 'none';
  byId('faultText').textContent = FAULTS[status.fault] ?? '';

  // Without an answer from the water probe, the temperature is the last good one.
  if (status.sensor_valid) setStatus('Live');
  else setStatus('No water reading. Check the sensors', true);

  showPlug(status.plug);
  showAlerts(status.alerts);

  const { log, firmware } = status;
  byId('systemState').textContent = [
    `Running for ${formatDuration(status.uptime_s)}.`,
    `Free memory ${kilobytes(status.free_memory)}, lowest ${kilobytes(status.lowest_memory)}.`,
    `Wi-Fi signal ${status.wifi_signal} dBm.`,
    status.time ? '' : 'The clock isn\'t set yet.',
    log.ready ? `The log holds the entries ${log.oldest} to ${log.newest}.` : 'The log isn\'t ready.',
    `Started ${status.starts} times in all.`,
    `Firmware ${firmware.version}${firmware.on_trial ? ', on trial after an update' : ''}.`,
    firmware.went_back ? 'The last update didn\'t work, so this is the version before it.' : '',
  ].filter(Boolean).join(' ');
}

function showHold(status) {
  const hold = status.run?.hold ?? 'none';
  const held = hold === 'by_hand' || hold === 'too_cold';
  byId('holdPanel').hidden = !held;
  byId('holdRun').hidden = held || !status.run?.end_s; // a single target has nothing to hold
  if (hold === 'none') return;
  const recipe = formatTemperature(status.run.recipe_C);
  if (hold === 'reheating') {
    byId('mode').textContent += `, reheating to ${recipe}`;
    return;
  }
  const reason = hold === 'too_cold' ? 'The bath fell too far below the recipe. ' : '';
  byId('holdText').textContent = `${reason}The bath stays at ${formatTemperature(status.target)}, the recipe stands at ${recipe}. `
    + 'Continue goes on cooling from here. Reheat first warms up to the recipe, which dissolves a part of the crystal.';
}

function showAlerts(alerts) {
  let text = 'On';
  if (!alerts.configured) text = 'Off. Enter a channel in Secrets.hpp';
  else if (alerts.waiting > 0) text += `, ${alerts.waiting} not sent yet`;
  if (alerts.problem) text += `. ${alerts.problem}`;
  byId('alertState').textContent = text;
}

let plugShown = false; // the field is filled in once, so nothing changes while you type

function showPlug(plug) {
  if (!plugShown) byId('plugAddress').value = plug?.address ?? '';
  plugShown = true;
  let text = 'No plug';
  if (plug) {
    text = plug.powered ? 'The hot plate has power' : 'The hot plate has no power';
    if (plug.watts !== null) text += `, ${plug.watts.toFixed(1)} W`;
    if (plug.since_answer_s !== null) text += `. Last confirmed ${formatDuration(plug.since_answer_s)} ago`;
    if (plug.problem) text += `. ${plug.problem}`;
  }
  byId('plugState').textContent = text;
}

const refreshStatus = () => get('/api/status')
  .then(showStatus)
  .catch(() => setStatus('The ESP32 doesn\'t answer', true));

// --- Sensors ---

const probeRows = new Map(); // address -> the elements of its row

function createProbeRow(probe) {
  const row = element('div', 'list-row');
  const info = element('div', 'list-info');
  const reading = element('div', 'list-name');
  info.append(reading, element('div', 'list-meta', probe.address));

  const controls = element('div', 'probe-controls');
  const role = document.createElement('select');
  role.setAttribute('aria-label', 'Role');
  Object.entries(PROBE_ROLES).forEach(([value, label]) => role.add(new Option(label, value)));
  role.value = probe.role ?? 'none';
  const offset = document.createElement('input');
  Object.assign(offset, { type: 'number', step: '0.01', min: '-5', max: '5', value: probe.offset });
  offset.setAttribute('aria-label', 'Offset in °C');
  const save = element('button', '', 'Save');
  save.addEventListener('click', () => saveProbe(probe.address, role.value, offset.value));
  controls.append(role, offset, save);

  row.append(info, controls);
  return { row, reading, role, offset };
}

function showProbes(probes) {
  probes.forEach((probe) => {
    if (!probeRows.has(probe.address)) {
      const created = createProbeRow(probe);
      probeRows.set(probe.address, created);
      byId('probeList').append(created.row);
    }
    // Only the reading is refreshed, so nothing changes under your hands while you edit.
    probeRows.get(probe.address).reading.textContent = probe.raw === null ? 'Not answering' : formatTemperature(probe.raw);
  });
  const listed = new Set(probes.map((probe) => probe.address));
  probeRows.forEach((elements, address) => {
    if (!listed.has(address)) {
      elements.row.remove();
      probeRows.delete(address);
    }
  });
}

async function refreshProbes() {
  try {
    showProbes((await get('/api/probes')).probes);
  } catch (error) {
    console.error('Failed to load the sensors', error);
  }
}

async function saveProbe(address, role, offsetText) {
  try {
    const offset = offsetText === '' ? 0 : Number(offsetText);
    await post('/api/probes', { address, role: role === 'none' ? null : role, offset });
    // Another probe may have lost its role to this one.
    (await get('/api/probes')).probes.forEach((probe) => {
      const row = probeRows.get(probe.address);
      if (row) {
        row.role.value = probe.role ?? 'none';
        row.offset.value = probe.offset;
      }
    });
  } catch (error) {
    alert(`The sensor was not saved. ${error.message}`);
  }
}

// --- The board itself ---

const kilobytes = (bytes) => `${Math.round(bytes / 1024)} KB`;

function formatDuration(seconds) {
  const minutes = Math.floor(seconds / 60);
  if (minutes < 1) return `${seconds} s`;
  if (minutes < 60) return `${minutes} min`;
  const hours = Math.floor(minutes / 60);
  return hours < 48 ? `${hours} h ${minutes % 60} min` : `${Math.floor(hours / 24)} days ${hours % 24} h`;
}

function describeRestart(restart, saveInterval) {
  const { exact, ran_for_s: ranFor, last_seen: lastSeen, lowest_memory: lowestMemory } = restart;
  let ran = `after running for ${formatDuration(ranFor)}`;
  if (!exact && ranFor === 0) ran = `after running for less than ${formatDuration(saveInterval)}, or never before`;
  else if (!exact) ran += ` to ${formatDuration(ranFor + saveInterval)}`;
  return [
    ran,
    lastSeen && `last seen ${new Date(lastSeen * 1000).toLocaleString()}`,
    lowestMemory && `lowest memory ${kilobytes(lowestMemory)}`,
  ].filter(Boolean).join(', ');
}

async function refreshRestarts() {
  try {
    const { restarts, save_interval_s: saveInterval } = await get('/api/restarts');
    byId('restartList').replaceChildren(...restarts.map((restart) => {
      const row = element('div', 'list-row');
      const info = element('div', 'list-info');
      info.append(
        element('div', 'list-name', RESTART_REASONS[restart.reason] ?? restart.reason),
        element('div', 'list-meta', describeRestart(restart, saveInterval)),
      );
      row.append(info);
      return row;
    }));
  } catch (error) {
    console.error('Failed to load the restarts', error);
  }
}

// --- Buttons ---

// The number in a field, or null if it is empty. The ESP32 checks the limits.
const fieldNumber = (id) => (byId(id).value === '' ? null : Number(byId(id).value));

byId('setTarget').addEventListener('click', () => sendCommand('/api/run', { target: fieldNumber('targetInput') }));
byId('startManual').addEventListener('click', () => {
  const power = fieldNumber('manualPower');
  sendCommand('/api/manual', {
    power: power === null ? null : power / 100,
    max_temperature: fieldNumber('manualMaxTemp'),
    minutes: fieldNumber('manualMinutes'),
  });
});
byId('savePlug').addEventListener('click', () => sendCommand('/api/plug', { address: byId('plugAddress').value.trim() }));
byId('testAlert').addEventListener('click', () => sendCommand('/api/alerts/test'));
byId('holdRun').addEventListener('click', () => sendCommand('/api/run/hold'));
byId('continueRun').addEventListener('click', () => sendCommand('/api/run/continue'));
byId('reheatRun').addEventListener('click', () => sendCommand('/api/run/reheat', { rate_C_per_h: fieldNumber('reheatRate') }));
byId('endRun').addEventListener('click', () => sendCommand('/api/stop'));
byId('stopHeater').addEventListener('click', () => sendCommand('/api/stop'));
byId('resetFault').addEventListener('click', () => sendCommand('/api/fault/reset'));

repeat(refreshStatus, STATUS_REFRESH_MS);
repeat(refreshProbes, SENSOR_REFRESH_MS);
repeat(refreshRestarts, RESTART_REFRESH_MS);
