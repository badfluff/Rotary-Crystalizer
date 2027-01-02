// What both pages need.

export const byId = (id) => document.getElementById(id);

export function element(tag, text = '', className = '') {
    const e = document.createElement(tag);
    e.textContent = text;
    e.className = className;
    return e;
}

export async function get(path) {
    let answer;
    try {
        answer = await fetch(path);
    } catch {
        throw new Error('The server doesn\'t answer.');
    }
    if (!answer.ok) throw new Error((await answer.json().catch(() => ({}))).detail ?? answer.statusText);
    return answer.json();
}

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
