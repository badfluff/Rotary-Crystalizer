import {
    attempt, byId, element, field, forgetPassword, formatNumber, formatTime, get, post, repeat, select, showNotices,
} from './common.js';

const ROLES = { none: 'No role', water: 'Water', tote: 'Tote air', room: 'Room' };
const rows = new Map(); // address of a probe -> the parts of its row

function createRow(probe) {
    const box = element('form', '', 'segment');
    const reading = element('strong');
    const info = element('div');
    info.append(reading, element('div', probe.address, 'quiet'));
    const role = select(ROLES, probe.role ?? 'none');
    const offset = Object.assign(document.createElement('input'), { type: 'number', min: -5, max: 5, step: 'any', required: true });
    offset.value = probe.offset;
    box.append(info, field('Role', role), field('Offset, °C', offset), element('button', 'Save'));
    box.addEventListener('submit', async (event) => {
        event.preventDefault();
        const content = { address: probe.address, role: role.value === 'none' ? null : role.value, offset: Number(offset.value) };
        const saved = await attempt(() => post('/api/esp32/probes', content));
        // Another probe may have lost its role to this one, so make all rows again.
        if (saved) rows.clear();
        if (saved) refresh();
    });
    return { box, reading };
}

function showProbes(probes) {
    if (`${[...rows.keys()]}` !== `${probes.map((p) => p.address)}`) {
        rows.clear();
        probes.forEach((p) => rows.set(p.address, createRow(p)));
        byId('probes').replaceChildren(...[...rows.values()].map((r) => r.box));
    }
    // Only the reading is refreshed, so nothing changes under your hands while you edit.
    probes.forEach((p) => { rows.get(p.address).reading.textContent = p.raw === null ? 'Not answering' : formatNumber(p.raw, 2, ' °C'); });
}

let plugShown = false;

function showServerAlerts({ configured, problem, last }) {
    byId('serverAlertState').textContent = configured ? `On. ${problem}` : 'Off. Enter a channel in bath.toml.';
    byId('alerts').replaceChildren(...last.map((alert) => {
        const row = document.createElement('tr');
        const sent = alert.sent ? '' : ' (not sent)';
        row.append(element('td', formatTime(alert.time)), element('td', `${alert.title}${sent}. ${alert.text}`));
        return row;
    }));
}

function showServer({ started, database, collector, backups }) {
    const size = (bytes) => `${formatNumber(bytes / 1e6, 1, ' MB')}`;
    const rows = [
        ['Running since', formatTime(started)],
        ['Log collected', collector.last_answer === null ? 'not since the start' : formatTime(collector.last_answer)],
        ['Database', `${size(database.bytes)}, ${database.file}`],
        ...backups.folders.map(({ folder, copies, last, bytes }) => ['Backup',
            last === null ? `none in ${folder}` : `${formatTime(last)}, ${size(bytes)}, ${copies} kept in ${folder}`]),
    ];
    if (collector.problem) rows.splice(2, 0, ['', `Problem: ${collector.problem}`]);
    if (backups.problem) rows.push(['', `Problem: ${backups.problem}`]);
    byId('server').replaceChildren(...rows.map((cells) => {
        const row = document.createElement('tr');
        row.append(...cells.map((text) => element('td', text)));
        return row;
    }));
}

async function refresh() {
    get('/api/server').then(showServer, () => {});
    get('/api/alerts').then(showServerAlerts, () => {}); // also if the ESP32 is silent
    try {
        const [{ status, problem }, { probes }] = await Promise.all([get('/api/live'), get('/api/esp32/probes')]);
        showNotices(problem ? [`The ESP32 doesn't answer: ${problem}.`] : []);
        showProbes(probes);
        if (!status) return;
        const { plug, alerts } = status;
        if (!plugShown) byId('plug').value = plug?.address ?? '';
        plugShown = true;
        byId('plugState').textContent = !plug ? 'No plug.'
            : `${plug.powered ? 'The hot plate has power' : 'The hot plate has no power'}, ${formatNumber(plug.watts, 0, ' W')}. ${plug.problem}`;
        byId('alertState').textContent = alerts.configured
            ? ['On.', alerts.waiting ? `${alerts.waiting} not sent yet.` : '', alerts.problem].join(' ')
            : 'Off. Enter a channel in Secrets.hpp of the firmware.';
    } catch (error) {
        showNotices([error.message]);
    }
}

byId('plugForm').addEventListener('submit', async (event) => {
    event.preventDefault();
    if (await attempt(() => post('/api/esp32/plug', { address: byId('plug').value.trim() }))) refresh();
});
byId('testAlert').addEventListener('click', () => attempt(() => post('/api/esp32/alerts/test')));
byId('testServerAlert').addEventListener('click', () => attempt(() => post('/api/alerts/test')));
byId('forget').addEventListener('click', forgetPassword);

repeat(refresh, 2000);
