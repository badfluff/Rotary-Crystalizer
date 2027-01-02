import {
    askText, attempt, byId, element, field, formatDuration, formatTime, get, post, select,
    settingFields, sheetFields, showNotices,
} from './common.js';
import { Charts, plotsOfRecipe } from './charts.js';

const KINDS = { step: 'Step to', ramp: 'Ramp to', hold: 'Hold' };
const START = [
    { kind: 'step', to_C: 50, duration_h: 4 },
    { kind: 'ramp', to_C: 40, rate_C_per_h: 0.1 },
];

let segments = structuredClone(START);
let points = null; // from a scenario file; they can't be edited here
let controllers = [];
let readSettings = () => ({});
const readSheet = sheetFields(byId('sheet'));
let length = null; // of the recipe in seconds, or null while it has a mistake
const charts = new Charts(byId('charts'), (from, to) => drawn && charts.show(
    plotsOfRecipe(drawn), { start: from ?? 0, end: to ?? drawn.end_s / 3600, hours: true }));
let drawn = null;

// --- The recipe ---

const number = (segment, key, properties) => {
    const input = Object.assign(document.createElement('input'), { type: 'number', step: 'any', value: segment[key] ?? '', ...properties });
    input.addEventListener('input', () => {
        segment[key] = input.value === '' ? null : Number(input.value);
        changed();
    });
    return input;
};

function segmentRow(segment, i) {
    const row = element('div', '', 'segment');
    const kind = select(KINDS, segment.kind);
    kind.addEventListener('change', () => {
        const fresh = { kind: kind.value };
        if (kind.value !== 'hold') fresh.to_C = segment.to_C ?? 40;
        if (kind.value === 'ramp') fresh.rate_C_per_h = segment.rate_C_per_h ?? 0.1;
        else fresh.duration_h = segment.duration_h ?? 1;
        segments[i] = fresh;
        showRecipe();
    });
    row.append(field(`Line ${i + 1}`, kind));
    if (segment.kind !== 'hold') row.append(field('°C', number(segment, 'to_C', { min: 0, max: 80 })));
    row.append(segment.kind === 'ramp' ? field('°C per hour', number(segment, 'rate_C_per_h', { min: 0 }))
        : field('Hours', number(segment, 'duration_h', { min: 0 })));
    const button = (text, label, action, disabled = false) => {
        const b = Object.assign(element('button', text), { type: 'button', disabled });
        b.setAttribute('aria-label', `${label} line ${i + 1}`);
        b.addEventListener('click', () => {
            action();
            showRecipe();
        });
        row.append(b);
    };
    button('↑', 'Move up', () => segments.splice(i - 1, 0, ...segments.splice(i, 1)), i === 0);
    button('Remove', 'Remove', () => segments.splice(i, 1), segments.length === 1);
    return row;
}

function showRecipe() {
    const kind = byId('kind').value;
    const add = Object.assign(element('button', 'Add a line'), { type: 'button' });
    add.addEventListener('click', () => {
        segments.push({ kind: 'hold', duration_h: 1 });
        showRecipe();
    });
    byId('segments').replaceChildren(...segments.map(segmentRow), add);
    byId('segments').hidden = kind !== 'segments';
    byId('targetField').hidden = kind !== 'target';
    byId('pointsText').hidden = kind !== 'points';
    byId('pointsText').textContent = points ? `${points.t_h.length} points, joined by straight lines.` : '';
    byId('kind').querySelector('[value=points]').disabled = !points;
    changed();
}

function readRecipe() {
    const kind = byId('kind').value;
    const recipe = { hold_below_C: Number(byId('holdBelow').value) };
    if (kind === 'segments') recipe.segments = segments;
    else if (kind === 'points') recipe.points = points;
    else recipe.target = byId('target').value === '' ? null : Number(byId('target').value);
    return recipe;
}

function fillRecipe(run) {
    if (run.segments) segments = structuredClone(run.segments);
    if (run.points) points = run.points;
    if (run.target !== undefined) byId('target').value = run.target;
    byId('kind').querySelector('[value=points]').disabled = !points;
    byId('kind').value = ['segments', 'points', 'target'].find((k) => run[k] !== undefined);
    byId('holdBelow').value = run.hold_below_C ?? 0.5;
    showRecipe();
}

let timer = 0;
let request = 0;

// After every change: a new preview, and the checks are out of date.
function changed() {
    byId('start').hidden = true;
    byId('checks').replaceChildren();
    clearTimeout(timer);
    timer = setTimeout(preview, 150);
}

async function preview() {
    const mine = ++request;
    try {
        const answer = await post('/api/recipe', readRecipe());
        if (mine !== request) return;
        length = answer.end_s;
        byId('charts').hidden = !(length > 0);
        drawn = length > 0 ? answer : null;
        if (drawn) charts.show(plotsOfRecipe(answer), { start: 0, end: length / 3600, hours: true });
        byId('summary').textContent = length > 0
            ? `${formatDuration(length)}. Started now, it ends ${formatTime(Date.now() / 1000 + length)}. The last temperature then stays until you end the run.`
            : 'This temperature stays until you end the run.';
    } catch (error) {
        if (mine !== request) return;
        length = null;
        byId('summary').textContent = error.message;
        byId('charts').classList.add('loading');
    }
}

// --- Controller ---

const controller = () => controllers.find((c) => c.name === byId('controller').value);

function showController(values) {
    byId('controllerText').textContent = controller()?.doc ?? '';
    if (controller()) readSettings = settingFields(byId('settings'), controller(), values);
    changed();
}

function fillController(run) {
    const wanted = run.controller ?? 'firmware_pid';
    if (!controllers.some((c) => c.name === wanted)) throw new Error(`The ESP32 has no controller ${wanted}.`);
    const unknown = Object.keys(run.settings ?? {})
        .filter((name) => !controllers.find((c) => c.name === wanted).settings.some((s) => s.name === name));
    if (unknown.length) throw new Error(`${wanted} on the ESP32 has no setting ${unknown.join(', ')}.`);
    byId('controller').value = wanted;
    showController(run.settings);
}

// --- Saved recipes and settings ---

function savedList(kind, listId, deleteId, saveId, read, fill) {
    const list = byId(listId);
    let saved = {};
    const load = async (selected = '') => {
        saved = await get(`/api/saved/${kind}`);
        list.replaceChildren(new Option('–', ''), ...Object.keys(saved).map((name) => new Option(name, name)));
        list.value = selected;
        byId(deleteId).hidden = !selected;
    };
    list.addEventListener('change', () => {
        byId(deleteId).hidden = !list.value;
        if (list.value) attempt(() => fill(saved[list.value]));
    });
    byId(saveId).addEventListener('click', () => attempt(async () => {
        const content = read();
        const name = (await askText('Name. The same name replaces what was saved before.'))?.trim();
        if (!name) return;
        await post(`/api/saved/${kind}`, { name, content });
        await load(name);
    }));
    byId(deleteId).addEventListener('click', () => attempt(async () => {
        if (!confirm(`Delete "${list.value}"?`)) return;
        await post(`/api/saved/${kind}`, { name: list.value, content: null });
        await load();
    }));
    return load;
}

const loadRecipes = savedList('recipe', 'savedRecipes', 'deleteRecipe', 'saveRecipe', () => {
    if (length === null) throw new Error(byId('summary').textContent);
    return readRecipe();
}, fillRecipe);
const loadSettings = savedList('settings', 'savedSettings', 'deleteSettings', 'saveSettings',
    () => ({ controller: byId('controller').value, settings: readSettings() }), fillController);

// --- Start ---

const readRun = () => ({ ...readRecipe(), controller: byId('controller').value, settings: readSettings() });

byId('check').addEventListener('click', () => attempt(async () => {
    const checks = await post('/api/checks', readRun());
    byId('checks').replaceChildren(...checks.map(({ ok, text, needed }) => element(
        'li', `${ok ? '✓' : needed ? '✗' : '!'} ${text}`, ok ? '' : 'bad')));
    byId('start').hidden = checks.some((c) => c.needed && !c.ok);
}));

byId('start').addEventListener('click', async () => {
    byId('start').disabled = true;
    const started = await attempt(() => post('/api/start', { run: readRun(), ...readSheet() }));
    byId('start').disabled = false;
    if (started) location.href = '/';
});

byId('scenario').addEventListener('change', () => attempt(async () => {
    const [file] = byId('scenario').files;
    if (!file) return;
    const run = await post('/api/scenario', { text: await file.text() });
    byId('scenario').value = ''; // so the same file can be chosen again after a change
    byId('savedRecipes').value = '';
    fillRecipe(run);
    fillController(run);
}));
byId('kind').addEventListener('change', showRecipe);
byId('target').addEventListener('input', changed);
byId('holdBelow').addEventListener('input', changed);
byId('settings').addEventListener('input', changed);
byId('controller').addEventListener('change', () => showController());

showRecipe();
try {
    await Promise.all([loadRecipes(), loadSettings()]);
    controllers = await get('/api/esp32/controllers');
    byId('controller').replaceChildren(...controllers.map((c) => new Option(c.name, c.name)));
    showController();
} catch (error) {
    showNotices([error.message]);
    byId('check').disabled = true;
}
