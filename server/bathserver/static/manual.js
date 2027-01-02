import { attempt, byId, formatNumber, get, post, repeat, showNotices } from './common.js';

async function refresh() {
    try {
        const { status, problem } = await get('/api/live');
        showNotices(problem ? [`The ESP32 doesn't answer: ${problem}.`] : []);
        if (!status) return;
        const water = `The water has ${formatNumber(status.temperature, 2, ' °C')}.`;
        byId('state').textContent = {
            running: `${water} A run is going on, and starting manual mode would end it.`,
            manual: `${water} The heater is at ${formatNumber(status.heating_power * 100, 0, ' %')}, for ${Math.ceil(status.manual_left_s / 60)} more minutes.`,
            fault: `${water} The heater is locked, see the Live page.`,
        }[status.control_mode] ?? `${water} The heater is off.`;
        byId('form').dataset.mode = status.control_mode;
    } catch (error) {
        showNotices([error.message]);
    }
}

byId('form').addEventListener('submit', async (event) => {
    event.preventDefault();
    const entries = Object.fromEntries([...new FormData(event.target)].map(([key, value]) => [key, Number(value)]));
    const during = event.target.dataset.mode === 'running';
    if (during && !confirm('This ends the run that is going on. It can\'t be continued. Start manual mode?')) return;
    if (await attempt(() => post('/api/esp32/manual', { ...entries, power: entries.power / 100 }))) refresh();
});
byId('stop').addEventListener('click', async () => {
    const during = byId('form').dataset.mode === 'running';
    if (during && !confirm('This ends the run that is going on. It can\'t be continued.')) return;
    if (await attempt(() => post('/api/esp32/stop'))) refresh();
});

repeat(refresh, 2000);
