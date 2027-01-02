const byId = id => document.getElementById(id);
const time = seconds => seconds === null ? 'unknown'
    : new Date(seconds * 1000).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' });

function length(run) {
    if (run.start === null || run.end === null) return 'unknown';
    const minutes = Math.round((run.end - run.start) / 60);
    return minutes < 60 ? `${minutes} min` : `${Math.floor(minutes / 60)} h ${minutes % 60} min`;
}

function showCollector(state) {
    const last = state.last_answer === null ? '' : ` Last answer: ${time(state.last_answer)}.`;
    byId('collector').classList.toggle('problem', state.problem !== '');
    byId('collector').textContent = state.problem !== ''
        ? `Collecting isn't working, trying again: ${state.problem}.${last}`
        : state.last_answer === null ? 'Asking the ESP32…'
            : `Collecting. ${state.last_entry.toLocaleString()} entries so far.${last}`;
}

function showRuns(runs) {
    byId('runs').hidden = runs.length === 0;
    byId('noRuns').hidden = runs.length > 0;
    byId('runs').tBodies[0].replaceChildren(...runs.map(run => {
        const row = document.createElement('tr');
        for (const text of [run.number, run.controller ?? 'unknown', time(run.start), length(run),
            run.lost_readings || 'none']) {
            row.insertCell().textContent = text;
        }
        const link = document.createElement('a');
        link.href = `api/runs/${run.id}.csv`;
        link.textContent = 'CSV';
        row.insertCell().append(link);
        return row;
    }));
}

async function get(path) {
    const answer = await fetch(path);
    if (!answer.ok) throw new Error(answer.statusText);
    return answer.json();
}

async function refresh() {
    try {
        showCollector(await get('api/collector'));
        showRuns(await get('api/runs'));
    } catch {
        byId('collector').classList.add('problem');
        byId('collector').textContent = 'The server doesn\'t answer.';
    }
    setTimeout(refresh, 5000);
}

refresh();
