const temperatureElement = document.getElementById("temperature");
const targetElement = document.getElementById("targetTemp");
const powerElement = document.getElementById("heatingPower");
const pTermElement = document.getElementById("pTerm");
const dTermElement = document.getElementById("dTerm");
const iTermElement = document.getElementById("iTerm");
const toteElement = document.getElementById("toteTemp");
const roomElement = document.getElementById("roomTemp");
const relayElement = document.getElementById("relayState");
const modeElement = document.getElementById("mode");
const faultPanel = document.getElementById("faultPanel");
const faultText = document.getElementById("faultText");
const probeList = document.getElementById("probeList");
const statusElement = document.getElementById("updateStatus");
const setTargetButton = document.getElementById("setTarget");
const loggingButton = document.getElementById("beginLogging");
const logList = document.getElementById("logList");
const downloadAllButton = document.getElementById("downloadAllLogs");
const deleteAllButton = document.getElementById("deleteAllLogs");
let logging = false;
let db = null;
let tempChart = null;
let currentLogSessionId = null;
let selectedLogId = null;
const maxChartPoints = 60;
let socket = null;
let reconnectTimer = null;
const WS_RECONNECT_MS = 5000;
const PROBE_REFRESH_MS = 2000;
const MODES = { idle: 'Off', running: 'Holding the target', manual: 'Manual', fault: 'Locked' };
const FAULTS = {
  too_hot: 'The water was hotter than 85 °C.',
  not_warming: 'The heater ran at 50% or more for 10 minutes and the water warmed by less than 1 °C. Check that the water probe is in the water and the hot plate is on.',
  bad_controller: 'The controller returned an invalid number.',
};
const SYSTEM_REFRESH_MS = 30000;
const RESTART_REASONS = {
  power_on: 'Power on, reset button or upload',
  software: 'Restarted by the firmware',
  crash: 'Crash',
  watchdog: 'Got stuck, restarted by the watchdog',
  low_voltage: 'Supply voltage too low',
  unknown: 'Unknown reason',
};
const PROBE_ROLES = { none: 'No role', water: 'Water', tote: 'Tote air', room: 'Room' };

// One reading as the ESP32 sends it. These are also the names in the log and the CSV files.
const LOG_FIELDS = [
  'temperature', 'target', 'heatingPower', 'pTerm', 'dTerm', 'iTerm',
  'T_tote', 'T_room', 'relay_on', 'sensor_valid', 'control_mode',
];

const request = indexedDB.open("tempLoggerDB", 4);
request.onupgradeneeded = (event) => {
  const db = event.target.result;
  const transaction = event.target.transaction;

  if (!db.objectStoreNames.contains("temperatureLogs")) {
    const objectStore = db.createObjectStore("temperatureLogs", { keyPath: "id", autoIncrement: true });
    objectStore.createIndex("logId", "logId", { unique: false });
    objectStore.createIndex("timestamp", "timestamp", { unique: false });
    objectStore.createIndex("temperature", "temperature", { unique: false });
    objectStore.createIndex("target", "target", { unique: false });
    objectStore.createIndex("heatingPower", "heatingPower", { unique: false });
    objectStore.createIndex("pTerm", "pTerm", { unique: false });
    objectStore.createIndex("dTerm", "dTerm", { unique: false });
    objectStore.createIndex("iTerm", "iTerm", { unique: false });
  } else {
    const objectStore = transaction.objectStore("temperatureLogs");
    if (!objectStore.indexNames.contains("logId")) {
      objectStore.createIndex("logId", "logId", { unique: false });
    }
    if (!objectStore.indexNames.contains("timestamp")) {
      objectStore.createIndex("timestamp", "timestamp", { unique: false });
    }
    if (!objectStore.indexNames.contains("temperature")) {
      objectStore.createIndex("temperature", "temperature", { unique: false });
    }
    if (!objectStore.indexNames.contains("target")) {
      objectStore.createIndex("target", "target", { unique: false });
    }
    if (!objectStore.indexNames.contains("heatingPower")) {
      objectStore.createIndex("heatingPower", "heatingPower", { unique: false });
    }
    if (!objectStore.indexNames.contains("pTerm")) {
      objectStore.createIndex("pTerm", "pTerm", { unique: false });
    }
    if (!objectStore.indexNames.contains("dTerm")) {
      objectStore.createIndex("dTerm", "dTerm", { unique: false });
    }
    if (!objectStore.indexNames.contains("iTerm")) {
      objectStore.createIndex("iTerm", "iTerm", { unique: false });
    }
  }

  if (!db.objectStoreNames.contains("logSessions")) {
    const sessionStore = db.createObjectStore("logSessions", { keyPath: "id", autoIncrement: true });
    sessionStore.createIndex("createdAt", "createdAt", { unique: false });
  } else {
    const sessionStore = transaction.objectStore("logSessions");
    if (!sessionStore.indexNames.contains("createdAt")) {
      sessionStore.createIndex("createdAt", "createdAt", { unique: false });
    }
  }
};

request.onsuccess = (event) => {
  db = event.target.result;
  loadSessions();
};

request.onerror = (event) => {
  console.error("IndexedDB error:", event.target.errorCode);
  setStatus("Database unavailable", true);
};

function setStatus(message, error = false) {
  statusElement.textContent = message;
  statusElement.classList.toggle("error", error);
}

function formatTime(timestamp) {
  const date = new Date(timestamp);
  return date.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" });
}

function createNewLogSession() {
  if (!db) {
    alert('Database is not ready yet.');
    return;
  }

  const createdAt = new Date().toISOString();
  const sessionName = `Log ${createdAt.slice(0, 19).replace("T", " ").replace(/:/g, "-")}`;
  const session = {
    name: sessionName,
    createdAt,
    endedAt: null,
    status: "active",
  };

  const transaction = db.transaction(["logSessions"], "readwrite");
  const store = transaction.objectStore("logSessions");
  const request = store.add(session);

  request.onsuccess = (event) => {
    currentLogSessionId = event.target.result;
    setStatus(`Logging started: ${sessionName}`, false);
    loadSessions();
  };

  request.onerror = (event) => {
    console.error("Failed to create log session:", event.target.error);
    alert('Unable to start a new log session.');
  };
}

function closeCurrentLogSession() {
  if (!db || currentLogSessionId === null) {
    return;
  }

  const transaction = db.transaction(["logSessions"], "readwrite");
  const store = transaction.objectStore("logSessions");
  const getRequest = store.get(currentLogSessionId);

  getRequest.onsuccess = (event) => {
    const session = event.target.result;
    if (!session) {
      currentLogSessionId = null;
      return;
    }

    session.endedAt = new Date().toISOString();
    session.status = "complete";

    const updateRequest = store.put(session);
    updateRequest.onsuccess = () => {
      setStatus(`Logging stopped: ${session.name}`, false);
      currentLogSessionId = null;
      loadSessions();
    };

    updateRequest.onerror = (event) => {
      console.error("Failed to close log session:", event.target.error);
    };
  };

  getRequest.onerror = (event) => {
    console.error("Failed to get log session:", event.target.error);
  };
}

function logReading(reading) {
  if (!db || currentLogSessionId === null) {
    return;
  }

  const transaction = db.transaction(["temperatureLogs"], "readwrite");
  const objectStore = transaction.objectStore("temperatureLogs");
  const data = {
    timestamp: new Date().toISOString(),
    ...reading,
    logId: currentLogSessionId,
  };

  const request = objectStore.add(data);
  request.onsuccess = () => {
    console.debug("Temperature logged:", data);
  };
  request.onerror = (event) => {
    console.error("Error logging temperature:", event.target.error);
  };
}

function addChartPoint(label, value) {
  if (!tempChart) {
    return;
  }

  tempChart.data.labels.push(label);
  tempChart.data.datasets[0].data.push(value);

  if (tempChart.data.labels.length > maxChartPoints) {
    tempChart.data.labels.shift();
    tempChart.data.datasets[0].data.shift();
  }

  tempChart.update("none");
}

function formatTemperature(value) {
  return value === null || value === undefined ? '–' : `${value.toFixed(1)} °C`;
}

function updateDisplay(reading) {
  temperatureElement.textContent = formatTemperature(reading.temperature);
  targetElement.textContent = formatTemperature(reading.target);
  toteElement.textContent = formatTemperature(reading.T_tote);
  roomElement.textContent = formatTemperature(reading.T_room);
  modeElement.textContent = MODES[reading.control_mode] ?? reading.control_mode;
  relayElement.textContent = reading.relay_on ? 'On' : 'Off';
  powerElement.textContent = `${Math.round(reading.heatingPower * 100)} %`;
  pTermElement.textContent = `${Math.round(reading.pTerm * 100)} %`;
  dTermElement.textContent = `${Math.round(reading.dTerm * 100)} %`;
  iTermElement.textContent = `${Math.round(reading.iTerm * 100)} %`;

  // sensor_valid is 0 when the water probe didn't answer. The temperature is then the last good one.
  if (!reading.sensor_valid) {
    setStatus('No water reading. Check the sensors', true);
  } else {
    setStatus(currentLogSessionId ? `Logging: ${formatTime(new Date())}` : 'Live data streaming', false);
    addChartPoint(formatTime(new Date()), reading.temperature);
  }

  if (logging && reading.temperature !== null) {
    logReading(reading);
  }
}

function handleSocketMessage(event) {
  try {
    const message = JSON.parse(event.data);
    faultPanel.hidden = message.fault === 'none';
    faultText.textContent = FAULTS[message.fault] ?? '';
    updateDisplay({
      temperature: message.temperature,
      target: message.target,
      heatingPower: message.heatingPower,
      pTerm: message.pTerm,
      dTerm: message.dTerm,
      iTerm: message.iTerm,
      T_tote: message.toteTemp,
      T_room: message.roomTemp,
      relay_on: message.relayOn,
      sensor_valid: message.sensorValid,
      control_mode: message.mode,
    });
    if (message.mode === 'manual') {
      modeElement.textContent += `, ${Math.ceil(message.manualLeft / 60)} min left`;
    }
  } catch (error) {
    console.error('Invalid websocket data', error);
  }
}

// --- Sensors ---

const probeRows = new Map(); // address -> the elements of its row

function createProbeRow(probe) {
  const row = document.createElement('div');
  row.className = 'log-row';

  const info = document.createElement('div');
  info.className = 'log-info';
  const reading = document.createElement('div');
  reading.className = 'log-name';
  const address = document.createElement('div');
  address.className = 'log-meta';
  address.textContent = probe.address;
  info.append(reading, address);

  const controls = document.createElement('div');
  controls.className = 'probe-controls';
  const role = document.createElement('select');
  role.setAttribute('aria-label', 'Role');
  Object.entries(PROBE_ROLES).forEach(([value, label]) => role.add(new Option(label, value)));
  role.value = probe.role ?? 'none';
  const offset = document.createElement('input');
  offset.type = 'number';
  offset.step = '0.01';
  offset.min = '-5';
  offset.max = '5';
  offset.value = probe.offset;
  offset.setAttribute('aria-label', 'Offset in °C');
  const save = document.createElement('button');
  save.textContent = 'Save';
  save.addEventListener('click', () => saveProbe(probe.address, role, offset));
  controls.append(role, offset, save);

  row.append(info, controls);
  return { row, reading, role, offset };
}

function renderProbes(probes) {
  probes.forEach((probe) => {
    if (!probeRows.has(probe.address)) {
      const created = createProbeRow(probe);
      probeRows.set(probe.address, created);
      probeList.appendChild(created.row);
    }
    // Only the reading is refreshed, so nothing changes under your hands while you edit.
    const row = probeRows.get(probe.address);
    row.reading.textContent = probe.raw === null ? 'Not answering' : `${probe.raw.toFixed(2)} °C`;
  });

  const listed = new Set(probes.map((probe) => probe.address));
  probeRows.forEach((elements, address) => {
    if (!listed.has(address)) {
      elements.row.remove();
      probeRows.delete(address);
    }
  });
}

function loadProbes() {
  return fetch('/probes')
    .then((response) => response.json())
    .then((data) => {
      renderProbes(data.probes);
      return data.probes;
    })
    .catch((error) => console.error('Failed to load the sensors', error));
}

function saveProbe(address, role, offset) {
  const offsetValue = Number(offset.value);
  if (offset.value === '' || Math.abs(offsetValue) > 5) {
    alert('The offset must be between -5 and 5 °C.');
    return;
  }
  post('/probes', { address, role: role.value, offset: offsetValue })
    .then(loadProbes)
    .then((probes) => {
      // Another probe may have lost its role to this one.
      (probes ?? []).forEach((probe) => {
        const row = probeRows.get(probe.address);
        row.role.value = probe.role ?? 'none';
        row.offset.value = probe.offset;
      });
    })
    .catch((error) => {
      console.error('Failed to save the sensor', error);
      alert(`The sensor was not saved. ${error.message}`);
    });
}

function scheduleReconnect() {
  if (reconnectTimer) {
    return;
  }

  reconnectTimer = setTimeout(() => {
    reconnectTimer = null;
    connectWebSocket();
  }, WS_RECONNECT_MS);
}

function connectWebSocket() {
  const protocol = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  const url = `${protocol}//${window.location.host}/ws`;

  if (socket && socket.readyState === WebSocket.OPEN) {
    return;
  }

  socket = new WebSocket(url);

  socket.addEventListener('open', () => {
    setStatus('Connected to server', false);
  });

  socket.addEventListener('message', handleSocketMessage);

  socket.addEventListener('close', () => {
    setStatus('Websocket disconnected', true);
    scheduleReconnect();
  });

  socket.addEventListener('error', (error) => {
    console.error('Websocket error', error);
    setStatus('Websocket error', true);
    socket.close();
  });
}

const passwordInput = document.getElementById('password');
passwordInput.value = localStorage.getItem('bathPassword') ?? '';
passwordInput.addEventListener('change', () => localStorage.setItem('bathPassword', passwordInput.value));

// Asks the ESP32 to change something. Fails with its reason if it refuses.
async function post(path, fields) {
  const response = await fetch(path, {
    method: 'POST',
    headers: { 'X-Password': encodeURIComponent(passwordInput.value) },
    body: new URLSearchParams(fields),
  });
  if (!response.ok) {
    throw new Error(await response.text());
  }
}

function sendCommand(path, fields, done) {
  post(path, fields)
    .then(() => setStatus(done, false))
    .catch((error) => {
      setStatus('Not done', true);
      alert(error.message);
    });
}

const fieldValue = (id) => document.getElementById(id).value;

// --- The board itself ---

function formatDuration(seconds) {
  const minutes = Math.floor(seconds / 60);
  if (minutes < 1) return `${seconds} s`;
  if (minutes < 60) return `${minutes} min`;
  const hours = Math.floor(minutes / 60);
  return hours < 48 ? `${hours} h ${minutes % 60} min` : `${Math.floor(hours / 24)} days ${hours % 24} h`;
}

function describeRun(restart, saveInterval) {
  if (restart.exact) return `after running for ${formatDuration(restart.ranFor)}`;
  if (restart.ranFor === 0) return `after running for less than ${formatDuration(saveInterval)}, or never before`;
  return `after running for ${formatDuration(restart.ranFor)} to ${formatDuration(restart.ranFor + saveInterval)}`;
}

function loadSystem() {
  fetch('/system')
    .then((response) => response.json())
    .then((system) => {
      document.getElementById('systemState').textContent = `Running for ${formatDuration(system.uptime)}. `
        + `Free memory ${Math.round(system.freeMemory / 1024)} KB, lowest ${Math.round(system.lowestMemory / 1024)} KB. `
        + `Wi-Fi signal ${system.wifiSignal} dBm. Started ${system.starts} times in all.`;
      document.getElementById('restartList').replaceChildren(...system.restarts.map((restart) => {
        const row = document.createElement('div');
        row.className = 'log-row';
        const info = document.createElement('div');
        info.className = 'log-info';
        const reason = document.createElement('div');
        reason.className = 'log-name';
        reason.textContent = RESTART_REASONS[restart.reason] ?? restart.reason;
        const details = document.createElement('div');
        details.className = 'log-meta';
        details.textContent = describeRun(restart, system.saveInterval)
          + (restart.lastSeen ? `, last seen ${new Date(restart.lastSeen * 1000).toLocaleString()}` : '')
          + (restart.lowestMemory ? `, lowest memory ${Math.round(restart.lowestMemory / 1024)} KB` : '');
        info.append(reason, details);
        row.append(info);
        return row;
      }));
    })
    .catch((error) => console.error('Failed to load the state of the ESP32', error));
}

function initChart() {
  const ctx = document.getElementById('tempChart').getContext('2d');
  tempChart = new Chart(ctx, {
    type: 'line',
    data: {
      labels: [],
      datasets: [{
        label: 'Temperature (°C)',
        data: [],
        borderColor: 'rgba(100, 210, 255, 0.95)',
        backgroundColor: 'rgba(100, 210, 255, 0.18)',
        fill: true,
        tension: 0.25,
        pointRadius: 0,
        borderWidth: 2,
      }],
    },
    options: {
      responsive: true,
      maintainAspectRatio: false,
      animation: false,
      plugins: {
        legend: {
          display: false,
        },
      },
      scales: {
        x: {
          title: {
            display: true,
            text: 'Time',
            color: '#a6b4d8',
          },
          ticks: {
            color: '#9aa5c8',
            maxRotation: 0,
            autoSkip: true,
            maxTicksLimit: 8,
          },
          grid: {
            color: 'rgba(255,255,255,0.06)',
          },
        },
        y: {
          title: {
            display: true,
            text: 'Temperature (°C)',
            color: '#a6b4d8',
          },
          ticks: {
            color: '#9aa5c8',
          },
          grid: {
            color: 'rgba(255,255,255,0.06)',
          },
        },
      },
    },
  });
}

function loadSessions() {
  if (!db) {
    return;
  }

  const transaction = db.transaction(["logSessions"], "readonly");
  const store = transaction.objectStore("logSessions");
  const request = store.getAll();

  request.onsuccess = (event) => {
    const sessions = event.target.result;
    renderSessions(sessions.sort((a, b) => new Date(b.createdAt) - new Date(a.createdAt)));
  };

  request.onerror = (event) => {
    console.error('Failed to load log sessions:', event.target.error);
  };
}

function renderSessions(sessions) {
  if (!logList) {
    return;
  }

  if (sessions.length === 0) {
    logList.innerHTML = '<div class="log-row"><div class="log-info"><div class="log-name">No log sessions yet</div><div class="log-meta">Press Begin Logging to start a new log file.</div></div></div>';
    return;
  }

  logList.innerHTML = '';

  sessions.forEach((session) => {
    const row = document.createElement('div');
    row.className = 'log-row';
    if (session.id === selectedLogId) {
      row.classList.add('selected');
    }

    const info = document.createElement('div');
    info.className = 'log-info';

    const title = document.createElement('div');
    title.className = 'log-name';
    title.textContent = session.name;

    const status = document.createElement('div');
    status.className = 'log-meta';
    const created = new Date(session.createdAt).toLocaleString();
    const ended = session.endedAt ? new Date(session.endedAt).toLocaleString() : 'still active';
    status.textContent = `${session.status.toUpperCase()} • started ${created} • ended ${ended}`;

    info.appendChild(title);
    info.appendChild(status);

    const actions = document.createElement('div');
    actions.className = 'log-actions';

    const downloadButton = document.createElement('button');
    downloadButton.textContent = 'Download CSV';
    downloadButton.addEventListener('click', (event) => {
      event.stopPropagation();
      downloadSessionCsv(session.id, session.name);
    });

    const deleteButton = document.createElement('button');
    deleteButton.textContent = 'Delete';
    deleteButton.className = 'danger';
    deleteButton.addEventListener('click', (event) => {
      event.stopPropagation();
      deleteSession(session.id);
    });

    actions.appendChild(downloadButton);
    actions.appendChild(deleteButton);

    row.appendChild(info);
    row.appendChild(actions);

    row.addEventListener('click', () => {
      selectedLogId = selectedLogId === session.id ? null : session.id;
      renderSessions(sessions);
    });

    logList.appendChild(row);
  });
}

function getLogsBySession(sessionId) {
  return new Promise((resolve, reject) => {
    if (!db) {
      reject(new Error('Database not ready')); return;
    }

    const transaction = db.transaction(["temperatureLogs"], "readonly");
    const store = transaction.objectStore("temperatureLogs");
    const index = store.index("logId");
    const request = index.getAll(IDBKeyRange.only(sessionId));

    request.onsuccess = (event) => {
      resolve(event.target.result.sort((a, b) => new Date(a.timestamp) - new Date(b.timestamp)));
    };

    request.onerror = (event) => {
      reject(event.target.error);
    };
  });
}

function getAllSessions() {
  return new Promise((resolve, reject) => {
    if (!db) {
      reject(new Error('Database not ready')); return;
    }

    const transaction = db.transaction(["logSessions"], "readonly");
    const store = transaction.objectStore("logSessions");
    const request = store.getAll();

    request.onsuccess = (event) => {
      resolve(event.target.result);
    };

    request.onerror = (event) => {
      reject(event.target.error);
    };
  });
}

function downloadSessionCsv(sessionId, sessionName) {
  getLogsBySession(sessionId)
    .then((logs) => {
      if (logs.length === 0) {
        alert('No records found for this session.');
        return;
      }

      const headers = ['id', 'timestamp', ...LOG_FIELDS];
      const csvRows = [headers.join(',')];
      logs.forEach((log) => {
        const row = [log.id, log.timestamp, ...LOG_FIELDS.map((field) => log[field])];
        csvRows.push(row.join(','));
      });

      downloadCSV(csvRows.join('\n'), `${sessionName}.csv`);
    })
    .catch((error) => {
      console.error('Failed to download session CSV:', error);
      alert('Unable to download this log right now.');
    });
}

function downloadAllSessions() {
  getAllSessions()
    .then((sessions) => {
      if (sessions.length === 0) {
        alert('No log sessions available.');
        return;
      }

      const downloadPromises = sessions.map((session) =>
        getLogsBySession(session.id).then((logs) => ({ session, logs }))
      );

      Promise.all(downloadPromises)
        .then((items) => {
          const rows = [];
          rows.push(['sessionName', 'createdAt', 'endedAt', 'logId', 'timestamp', ...LOG_FIELDS].join(','));

          items.forEach(({ session, logs }) => {
            logs.forEach((log) => {
              const row = [
                session.name,
                session.createdAt,
                session.endedAt || '',
                log.id,
                log.timestamp,
                ...LOG_FIELDS.map((field) => log[field]),
              ];
              rows.push(row.join(','));
            });
          });

          const filename = `all_logs_${new Date().toISOString().slice(0, 19).replace(/:/g, '-')}.csv`;
          downloadCSV(rows.join('\n'), filename);
        })
        .catch((error) => {
          console.error('Error downloading all logs:', error);
          alert('Unable to download all logs right now.');
        });
    })
    .catch((error) => {
      console.error('Failed to load sessions for download:', error);
      alert('Unable to download all logs right now.');
    });
}

function deleteSession(sessionId) {
  if (!confirm('Are you sure you want to delete this log session? This cannot be undone.')) {
    return;
  }

  if (!db) {
    alert('Database is not ready yet.');
    return;
  }

  if (sessionId === currentLogSessionId) {
    logging = false;
    currentLogSessionId = null;
    loggingButton.textContent = 'Begin Logging';
    loggingButton.classList.remove('active');
    setStatus('Stopped logging due to session removal.', false);
  }

  const transaction = db.transaction(["temperatureLogs", "logSessions"], "readwrite");
  const logsStore = transaction.objectStore("temperatureLogs");
  const sessionStore = transaction.objectStore("logSessions");
  const request = logsStore.getAll();

  request.onsuccess = (event) => {
    const logs = event.target.result.filter((record) => record.logId === sessionId);
    logs.forEach((record) => logsStore.delete(record.id));
    sessionStore.delete(sessionId);
  };

  request.onerror = (event) => {
    console.error('Failed to delete logs for session:', event.target.error);
  };

  transaction.oncomplete = () => {
    if (selectedLogId === sessionId) {
      selectedLogId = null;
    }
    loadSessions();
  };

}

function deleteAllSessions() {
  if (!confirm('Are you sure you want to delete all log sessions? This cannot be undone.')) {
    return;
  }

  if (!db) {
    alert('Database is not ready yet.');
    return;
  }

  logging = false;
  currentLogSessionId = null;
  loggingButton.textContent = 'Begin Logging';
  loggingButton.classList.remove('active');

  const transaction = db.transaction(["temperatureLogs", "logSessions"], "readwrite");
  transaction.objectStore("temperatureLogs").clear();
  transaction.objectStore("logSessions").clear();

  transaction.oncomplete = () => {
    selectedLogId = null;
    loadSessions();
    setStatus('All log sessions deleted.', false);
  };

  transaction.onerror = (event) => {
    console.error('Failed to delete all log sessions:', event.target.error);
  };
}

function downloadCSV(csvContent, filename) {
  const blob = new Blob([csvContent], { type: 'text/csv;charset=utf-8;' });
  const url = URL.createObjectURL(blob);
  const link = document.createElement('a');
  link.setAttribute('href', url);
  link.setAttribute('download', filename);
  link.style.visibility = 'hidden';
  document.body.appendChild(link);
  link.click();
  document.body.removeChild(link);
}

setTargetButton.addEventListener('click', () => {
  sendCommand('/setTargetTemperature', { target: fieldValue('targetInput') }, 'Target updated');
});
document.getElementById('startManual').addEventListener('click', () => {
  sendCommand('/manual', {
    power: fieldValue('manualPower'),
    maxTemp: fieldValue('manualMaxTemp'),
    minutes: fieldValue('manualMinutes'),
  }, 'Manual mode started');
});
document.getElementById('stopHeater').addEventListener('click', () => {
  sendCommand('/stop', {}, 'Heater off');
});
document.getElementById('resetFault').addEventListener('click', () => {
  sendCommand('/resetFault', {}, 'Fault reset');
});
loggingButton.addEventListener('click', () => {
  logging = !logging;
  if (logging) {
    createNewLogSession();
    loggingButton.textContent = 'Stop Logging';
    loggingButton.classList.add('active');
  } else {
    closeCurrentLogSession();
    loggingButton.textContent = 'Begin Logging';
    loggingButton.classList.remove('active');
  }
});
downloadAllButton.addEventListener('click', downloadAllSessions);
deleteAllButton.addEventListener('click', deleteAllSessions);

document.addEventListener('DOMContentLoaded', () => {
  initChart();
  connectWebSocket();
  loadSessions();
  loadProbes();
  setInterval(loadProbes, PROBE_REFRESH_MS);
  loadSystem();
  setInterval(loadSystem, SYSTEM_REFRESH_MS);
});
