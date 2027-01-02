// What both pages need.

export const byId = (id) => document.getElementById(id);

export function element(tag, text = '', className = '') {
    const e = document.createElement(tag);
    e.textContent = text;
    e.className = className;
    return e;
}

const PAGES = { '/': 'Live', '/new': 'New run', '/manual': 'Manual', '/runs': 'Past runs', '/settings': 'Settings' };
document.querySelector('nav').append(element('strong', 'Crystallizer'), ...Object.entries(PAGES).map(([path, name]) => {
    const link = element('a', name);
    link.href = path;
    if (path === location.pathname) link.setAttribute('aria-current', 'page');
    return link;
}));

// --- Talking to the server ---

async function ask(path, options) {
    let answer;
    try {
        answer = await fetch(path, options);
    } catch {
        throw new Error('The server doesn\'t answer.');
    }
    if (answer.ok) return answer.json();
    const { detail } = await answer.json().catch(() => ({}));
    // A list names the fields that can't be right.
    const reason = Array.isArray(detail) ? detail.map((d) => `${d.loc.at(-1)}: ${d.msg}`).join('. ') : detail;
    throw Object.assign(new Error(reason ?? answer.statusText), { code: answer.status });
}

export const get = (path) => ask(path);

const PASSWORD = 'bathServerPassword';
export const forgetPassword = () => localStorage.removeItem(PASSWORD);

// A question in a window. Resolves to the text, or null if it was canceled.
export function askText(question, type = 'text') {
    const dialog = document.createElement('dialog');
    const form = document.createElement('form');
    form.method = 'dialog';
    const input = document.createElement('input');
    Object.assign(input, { type, required: true, maxLength: 80 });
    const label = element('label', question);
    label.append(input);
    const cancel = element('button', 'Cancel');
    cancel.type = 'button';
    cancel.addEventListener('click', () => dialog.close());
    const buttons = element('div', '', 'row');
    buttons.append(element('button', 'OK', 'main'), cancel);
    form.append(label, buttons);
    dialog.append(form);
    document.body.append(dialog);
    dialog.showModal();
    return new Promise((done) => {
        form.addEventListener('submit', () => dialog.close('ok'));
        dialog.addEventListener('close', () => {
            dialog.remove();
            done(dialog.returnValue === 'ok' ? input.value : null);
        });
    });
}

// Asks the server for something. For a change, it needs the password, which is asked for once.
export async function post(path, content = {}) {
    for (let question = 'Password of the server, from bath.toml'; ; question = 'That was wrong. Password of the server') {
        try {
            return await ask(path, {
                method: 'POST',
                headers: {
                    'Content-Type': 'application/json',
                    'X-Password': encodeURIComponent(localStorage.getItem(PASSWORD) ?? ''),
                },
                body: JSON.stringify(content),
            });
        } catch (error) {
            if (error.code !== 401) throw error;
            const password = await askText(question, 'password');
            if (password === null) throw new Error('Nothing was changed, because the password is missing.');
            localStorage.setItem(PASSWORD, password);
        }
    }
}

// For a button: does something, and shows why if it didn't work. Returns whether it did.
export async function attempt(action) {
    try {
        await action();
        return true;
    } catch (error) {
        alert(error.message);
        return false;
    }
}

// --- Forms ---

export function field(label, input, properties = {}) {
    Object.assign(input, properties);
    const box = element('label', `${label} `);
    box.append(input);
    return box;
}

export function select(options, value) {
    const box = document.createElement('select');
    Object.entries(options).forEach(([key, text]) => box.add(new Option(text, key)));
    box.value = value;
    return box;
}

const number = (properties = {}) => Object.assign(document.createElement('input'), { type: 'number', step: 'any', ...properties });

// Inputs for a controller's settings. read() gives the values, and throws if one isn't possible.
export function settingFields(box, controller, values = {}) {
    const inputs = controller.settings.map((s) => [s, number({
        min: s.min, max: s.max, required: true, title: `${s.doc}\n${s.min} to ${s.max}`.trim(),
        value: Number((values[s.name] ?? s.default).toPrecision(6)),
    })]);
    box.replaceChildren(...inputs.map(([s, input]) => field(`${s.name}${s.unit ? `, ${s.unit}` : ''}`, input)));
    return () => Object.fromEntries(inputs.map(([s, input]) => {
        if (!input.checkValidity()) throw new Error(`${s.name} must be from ${s.min} to ${s.max}.`);
        return [s.name, Number(input.value)];
    }));
}

// Inputs for the run sheet. read() gives {name, sheet}.
export function sheetFields(box, { name = '', sheet = {} } = {}) {
    const LID = { '': '–', on: 'on', off: 'off' };
    const inputs = {
        name: ['Name of the run', document.createElement('input')],
        salt: ['Salt', document.createElement('input')],
        water_before_g: ['Water before, g', number({ min: 0 })],
        water_after_g: ['Water after, g', number({ min: 0 })],
        seed_g: ['Seed, g', number({ min: 0 })],
        crystal_g: ['Crystal after, g', number({ min: 0 })],
        beaker_lid: ['Lid on the beaker', select(LID, '')],
        tote_lid: ['Lid on the tote', select(LID, '')],
        stirrer: ['Stirrer setting', document.createElement('input')],
        probe_depth: ['Depth of the water probe', document.createElement('input')],
        notes: ['Notes', document.createElement('textarea')],
    };
    box.replaceChildren(...Object.entries(inputs).map(([key, [label, input]]) => {
        input.value = (key === 'name' ? name : sheet[key]) ?? '';
        if (input.type === 'text') input.maxLength = key === 'name' ? 80 : 200;
        const whole = field(label, input);
        whole.classList.toggle('wide', key === 'notes');
        return whole;
    }));
    return () => {
        const values = Object.fromEntries(Object.entries(inputs).map(([key, [label, input]]) => {
            if (!input.checkValidity()) throw new Error(`${label}: this isn't possible.`);
            return [key, input.type === 'number' ? (input.value === '' ? null : Number(input.value)) : input.value];
        }));
        const { name: entered, ...rest } = values;
        return { name: entered, sheet: rest };
    };
}

// --- Texts ---

export const showNotices = (texts) => byId('notices')
    .replaceChildren(...texts.map((text) => element('p', text, 'notice')));

export const formatTime = (seconds) => (seconds === null ? 'unknown'
    : new Date(seconds * 1000).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }));

export function formatDuration(seconds) {
    const minutes = Math.floor(seconds / 60);
    if (minutes < 1) return `${Math.round(seconds)} s`;
    if (minutes < 60) return `${minutes} min`;
    const hours = Math.floor(minutes / 60);
    return hours < 48 ? `${hours} h ${minutes % 60} min` : `${Math.floor(hours / 24)} days ${hours % 24} h`;
}

export const formatNumber = (value, decimals, unit) => (value === null || value === undefined ? '–'
    : `${value.toFixed(decimals)}${unit}`);

// Calls a function again and again, each time after it has finished, and not while nobody looks.
export async function repeat(work, pause_ms) {
    for (;;) {
        if (!document.hidden) await work();
        await new Promise((done) => { setTimeout(done, pause_ms); });
    }
}
