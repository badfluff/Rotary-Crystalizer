import {
    attempt, byId, element, formatDuration, formatTime, get, post, sheetFields, showNotices,
} from './common.js';
import { Charts, plotsOf, plotsOfSeveral } from './charts.js';

const MOST = 8; // there are 8 colors that can be told apart

let runs = [];
let shown = { runs: [] }; // what the address of the page says: runs, or a start and an end

function readAddress() {
    const query = new URLSearchParams(location.search);
    const ids = (query.get('runs') ?? '').split(',').map(Number);
    shown = {
        runs: runs.filter((r) => ids.includes(r.id)).slice(0, MOST),
        start: Number(query.get('start')),
        end: Number(query.get('end')),
    };
}

function go(query) {
    history.pushState(null, '', query ? `?${query}` : location.pathname);
    refresh();
}

function showRuns() {
    byId('runs').hidden = runs.length === 0;
    byId('noRuns').hidden = runs.length > 0;
    byId('runs').tBodies[0].replaceChildren(...runs.map((run) => {
        const row = document.createElement('tr');
        const tick = document.createElement('input');
        tick.type = 'checkbox';
        tick.checked = shown.runs.includes(run);
        tick.disabled = run.start === null || (!tick.checked && shown.runs.length >= MOST);
        tick.setAttribute('aria-label', `Show run ${run.number}`);
        tick.addEventListener('change', () => {
            const ids = shown.runs.filter((r) => r !== run).map((r) => r.id);
            if (tick.checked) ids.push(run.id);
            go(ids.length ? `runs=${ids}` : '');
        });
        row.insertCell().append(tick);
        for (const text of [run.number, run.name || '–', run.controller ?? 'unknown', formatTime(run.start), length(run),
            run.lost_readings || 'none']) {
            row.insertCell().textContent = text;
        }
        const link = element('a', 'CSV');
        link.href = `/api/runs/${run.id}.csv`;
        row.insertCell().append(link);
        return row;
    }));
}

const length = (run) => (run.start === null ? 'unknown' : formatDuration(run.end - run.start));
const name = (run) => [`Run ${run.number}`, run.name, formatTime(run.start)].filter(Boolean).join(', ');

function table(rows) {
    const t = element('table', '', 'list');
    rows.forEach((cells) => {
        const row = t.insertRow();
        cells.forEach((text) => { row.insertCell().textContent = text; });
    });
    return t;
}

function details(events, run) {
    const parts = [element('h3', 'What happened')];
    parts.push(events.length ? table(events.map((e) => [new Date(e.time * 1000).toLocaleString(), e.text]))
        : element('p', 'Nothing special.'));
    if (run?.pieces.length) {
        parts.push(element('h3', 'Recipe'), table(run.pieces.map((p) => [
            `from ${Number((p.start_s / 3600).toFixed(2))} h`,
            `${Number(p.T_C.toFixed(2))} °C`,
            p.rate_C_per_h ? `${p.rate_C_per_h > 0 ? 'warming' : 'cooling'} by ${Number(Math.abs(p.rate_C_per_h).toFixed(4))} °C/h` : 'constant',
        ])));
        parts.push(element('h3', `Settings of ${run.controller}, at the end`),
            table(Object.entries(run.settings).map(([key, value]) => [key, Number(value.toPrecision(6))])));
    }
    byId('details').replaceChildren(...parts);
}

const view = (run, start, end) => {
    const query = new URLSearchParams(run ? { run: run.id } : {});
    if (start !== undefined) {
        query.set('start', Math.floor(start));
        query.set('end', Math.ceil(end));
    }
    return get(`/api/view?${query}`);
};

let request = 0; // so a slow answer doesn't replace a newer one

// Without a range: everything. Otherwise only the curves change, in finer steps.
async function draw(from, to) {
    const mine = ++request;
    const { runs: selected, start, end } = shown;
    const part = from !== undefined;
    byId('back').hidden = !part;
    byId('charts').classList.add('loading');
    try {
        if (selected.length > 1) {
            const views = await Promise.all(selected.map(async (run) => ({
                label: run.name || `Run ${run.number}`,
                start: run.start,
                view: await (part ? view(run, run.start + from * 3600, run.start + to * 3600) : view(run)),
            })));
            if (mine !== request) return;
            const longest = Math.max(...selected.map((r) => r.end - r.start)) / 3600;
            charts.show(plotsOfSeveral(views), { start: from ?? 0, end: to ?? longest, hours: true });
            if (!part) byId('details').replaceChildren();
        } else {
            const [run] = selected;
            const answer = await (run ? view(run, from, to) : view(null, from ?? start, to ?? end));
            if (mine !== request) return;
            charts.show(plotsOf(answer), {
                start: from ?? answer.start, end: to ?? answer.end, marks: answer.events.map((e) => e.time),
            });
            if (!part) details(answer.events, run);
        }
        showNotices([]);
    } catch (error) {
        showNotices([error.message]);
    }
}

const charts = new Charts(byId('charts'), draw);
byId('back').addEventListener('click', () => draw());

let readSheet = null;

function showSheet() {
    byId('sheetForm').hidden = shown.runs.length !== 1;
    if (shown.runs.length === 1) readSheet = sheetFields(byId('sheet'), shown.runs[0]);
}

byId('sheetForm').addEventListener('submit', async (event) => {
    event.preventDefault();
    const [run] = shown.runs;
    if (await attempt(() => post(`/api/runs/${run.id}`, readSheet()))) refresh();
});

async function refresh() {
    try {
        runs = await get('/api/runs');
    } catch (error) {
        showNotices([error.message]);
        return;
    }
    readAddress();
    showRuns();
    showSheet();
    const { runs: selected, start, end } = shown;
    const span = selected.length === 0 && end > start;
    byId('view').hidden = !selected.length && !span;
    if (byId('view').hidden) return;
    byId('title').textContent = span ? `${formatTime(start)} to ${formatTime(end)}`
        : selected.length === 1 ? name(selected[0]) : `${selected.length} runs, each from its start`;
    draw();
}

byId('spanForm').addEventListener('submit', (event) => {
    event.preventDefault();
    const form = new FormData(event.target);
    const [start, end] = ['start', 'end'].map((key) => new Date(form.get(key)).getTime() / 1000);
    if (end <= start) showNotices(['The start must be before the end.']);
    else if (event.submitter.value === 'show') go(`start=${start}&end=${end}`);
    else location.href = `/api/readings.csv?start=${start}&end=${end}`;
});
addEventListener('popstate', refresh);
refresh();
