import {
    askText, attempt, byId, element, formatDuration, formatNumber, formatTime, get, post, repeat,
    settingFields, showNotices,
} from './common.js';
import { Charts, plotsOf } from './charts.js';

const MODES = { idle: 'Idle', running: 'Running', manual: 'Manual mode', fault: 'The heater is locked' };
const FAULTS = {
    too_hot: 'the water got too hot',
    not_warming: 'the water didn\'t warm although the heater was on',
    bad_controller: 'the controller returned an invalid number',
    crashes: 'the ESP32 crashed several times',
};
const HOLDS = {
    by_hand: 'The run is on hold.',
    too_cold: 'The run is on hold, because the bath fell too far below the recipe.',
};

let run = null; // the run that is going on
let zoomed = null; // [start, end] while the user looks at a part

function describe(status) {
    let text = MODES[status.control_mode] ?? status.control_mode;
    if (status.control_mode === 'manual') text += `, ${Math.ceil(status.manual_left_s / 60)} min left`;
    if (!status.run) return text;
    const { number, controller, time_s: time, end_s: end, hold } = status.run;
    text += `: run ${number} with ${controller}`;
    if (end > 0) text += time < end ? `, ${formatDuration(time)} of ${formatDuration(end)}` : ', recipe finished';
    if (hold === 'reheating') text += `, reheating to ${formatNumber(status.run.recipe_C, 2, ' °C')}`;
    return text;
}

function noticesFor({ status, answered, problem }, collector) {
    const notices = [];
    if (problem) {
        notices.push(answered === null ? `The ESP32 doesn't answer: ${problem}.`
            : `The ESP32 doesn't answer since ${formatTime(answered)}: ${problem}. These are its last values.`);
    } else if (collector.problem) {
        notices.push(`The log isn't being collected: ${collector.problem}.`);
    }
    if (!status) return notices;
    if (!status.sensor_valid) notices.push('The water probe doesn\'t answer. The temperature is the last good one.');
    if (status.fault !== 'none') notices.push(`The heater is locked: ${FAULTS[status.fault] ?? status.fault}.`);
    if (status.run?.hold in HOLDS) notices.push(HOLDS[status.run.hold]);
    if (status.run?.waiting_for_clock) notices.push('The run went on after a restart. The target waits until the ESP32 knows the time.');
    if (status.plug?.problem) notices.push(`Smart plug: ${status.plug.problem}.`);
    return notices;
}

function showValues(status) {
    const values = {
        Water: formatNumber(status.temperature, 2, ' °C'),
        Target: status.target ? formatNumber(status.target, 2, ' °C') : '–',
        'Heater power': formatNumber(status.heating_power * 100, 0, ' %'),
        'Tote air': formatNumber(status.T_tote, 2, ' °C'),
        Room: formatNumber(status.T_room, 2, ' °C'),
    };
    if (status.plug) values['Hot plate'] = formatNumber(status.plug.watts, 0, ' W');
    byId('values').replaceChildren(...Object.entries(values).map(([name, value]) => {
        const tile = document.createElement('div');
        tile.append(element('dt', name), element('dd', value));
        return tile;
    }));
}

// --- What can be done now ---

async function command(path, content) {
    if (await attempt(() => post(path, content))) refreshValues();
}

const ACTIONS = {
    Hold: () => command('/api/esp32/run/hold'),
    'Continue from here': () => command('/api/esp32/run/continue'),
    'Reheat…': async () => {
        const rate = await askText('Warm up to where the recipe stopped, at °C per hour (up to 10). This dissolves a part of the crystal.', 'number');
        if (rate !== null) command('/api/esp32/run/reheat', { rate_C_per_h: Number(rate) });
    },
    'New target…': async () => {
        const target = await askText('New target, °C (0 to 80)', 'number');
        if (target !== null) command('/api/target', { target: Number(target) });
    },
    'End run': () => {
        if (confirm('End the run and switch the heater off? It can\'t be continued.')) command('/api/esp32/stop');
    },
    'Stop heating': () => command('/api/esp32/stop'),
    'Unlock the heater': () => {
        if (confirm('Have you found out why the heater was locked?')) command('/api/esp32/fault/reset');
    },
};

function possibleActions({ control_mode: mode, run: current }) {
    if (mode === 'fault') return ['Unlock the heater'];
    if (mode === 'manual') return ['Stop heating'];
    if (!current) return [];
    if (!(current.end_s > 0)) return ['New target…', 'End run'];
    if (current.hold in HOLDS) return ['Continue from here', 'Reheat…', 'End run'];
    return current.hold === 'none' ? ['Hold', 'End run'] : ['End run'];
}

let actionsShown = null;

function showActions(status) {
    const names = possibleActions(status);
    // Only when they change, so a button doesn't disappear while you press it.
    if (`${names}` === actionsShown) return;
    actionsShown = `${names}`;
    byId('actions').replaceChildren(...names.map((name) => {
        const button = element('button', name, name === 'End run' || name === 'Stop heating' ? 'danger' : '');
        button.addEventListener('click', ACTIONS[name]);
        return button;
    }));
}

let settingsRead = null; // gives what is in the form
let settingsBefore = {};

async function loadSettings() {
    const [now, controllers] = await Promise.all([get('/api/esp32/run'), get('/api/esp32/controllers')]);
    if (!now) return;
    settingsRead = settingFields(byId('changeFields'), controllers.find((c) => c.name === now.controller), now.settings);
    settingsBefore = settingsRead();
}
byId('change').addEventListener('toggle', () => byId('change').open && attempt(loadSettings));
byId('changeForm').addEventListener('submit', async (event) => {
    event.preventDefault();
    await attempt(async () => {
        const changed = Object.entries(settingsRead()).filter(([name, value]) => value !== settingsBefore[name]);
        if (!changed.length) throw new Error('No setting is different.');
        await post('/api/esp32/run/settings', Object.fromEntries(changed));
        await loadSettings();
    });
});

async function refreshValues() {
    try {
        const [live, collector] = await Promise.all([get('/api/live'), get('/api/collector')]);
        showNotices(noticesFor(live, collector));
        byId('collector').textContent = collector.last_answer === null ? ''
            : `${collector.last_entry.toLocaleString()} log entries, the last collected ${formatTime(collector.last_answer)}.`;
        const { status } = live;
        run = status?.run ?? null;
        byId('span').querySelector('[value=run]').disabled = !run;
        byId('mode').hidden = !status;
        if (!status) return;
        byId('mode').textContent = describe(status);
        byId('progress').hidden = !(run?.end_s > 0);
        if (run?.end_s > 0) byId('progress').value = Math.min(run.time_s / run.end_s, 1);
        showValues(status);
        showActions(status);
        byId('change').hidden = !run;
        if (!run) byId('change').open = false;
    } catch (error) {
        showNotices([error.message]);
    }
}

async function spanToShow() {
    if (zoomed) return zoomed;
    const now = Math.floor(Date.now() / 1000);
    if (byId('span').value !== 'run') return [now - Number(byId('span').value), now];
    const newest = (await get('/api/runs'))[0];
    return [newest?.start ?? now - 3600, now];
}

async function refreshCharts() {
    const before = zoomed;
    try {
        const [start, end] = (await spanToShow()).map(Math.round);
        const view = await get(`/api/view?start=${start}&end=${end}`);
        if (before !== zoomed) return; // the user has moved on
        charts.show(plotsOf(view), { start, end, marks: view.events.map((e) => e.time) });
    } catch { /* the values above say what is wrong */ }
}

const charts = new Charts(byId('charts'), (start, end) => {
    zoomed = start === undefined ? null : [start, end];
    byId('back').hidden = !zoomed;
    refreshCharts();
});
byId('back').addEventListener('click', () => charts.onRange());
byId('span').addEventListener('change', () => charts.onRange());

repeat(refreshValues, 2000);
repeat(() => (zoomed ? null : refreshCharts()), 10000);
