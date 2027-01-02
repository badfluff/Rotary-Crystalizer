// Plots below each other that share their time axis. Drag to zoom, drag with the right button or
// with Shift to move, double-click to see everything. That is the same as in the simulator.

const HEIGHT = 220;
const css = (name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();

// light-dark() only becomes a color once an element uses it.
function color(name) {
    const probe = document.createElement('i');
    probe.style.color = `var(${name})`;
    document.body.append(probe);
    const value = getComputedStyle(probe).color;
    probe.remove();
    return value;
}

// The smallest range that is worth a look, so the noise of a probe doesn't fill the plot.
const range = (smallest) => (_, low, high) => {
    if (low === null) return [0, smallest];
    const pad = Math.max((high - low) * 0.08, (smallest - (high - low)) / 2);
    return [low - pad, high + pad];
};

function movable(chart, onRange) {
    chart.over.addEventListener('contextmenu', (event) => event.preventDefault());
    chart.over.addEventListener('mousedown', (down) => {
        if (down.button !== 2 && !(down.button === 0 && down.shiftKey)) return;
        down.preventDefault();
        down.stopImmediatePropagation();
        const { min, max } = chart.scales.x;
        const perPixel = (max - min) / chart.over.clientWidth;
        let moved = 0;
        const move = (event) => {
            moved = (down.clientX - event.clientX) * perPixel;
            chart.setScale('x', { min: min + moved, max: max + moved });
        };
        document.addEventListener('mousemove', move);
        document.addEventListener('mouseup', () => {
            document.removeEventListener('mousemove', move);
            if (moved) onRange(min + moved, max + moved);
        }, { once: true });
    }, true);
}

export class Charts {
    // onRange(start, end) is called when the user zooms or moves, and without values for everything
    constructor(box, onRange) {
        this.box = box;
        this.onRange = onRange;
        this.charts = [];
        this.key = '';
        this.marks = [];
        new ResizeObserver(() => this.charts.forEach((c) => c.setSize(this.size()))).observe(box);
        matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => {
            this.key = '';
            if (this.last) this.show(...this.last);
        });
    }

    size() {
        return { width: this.box.clientWidth, height: HEIGHT };
    }

    // plots: [{title, unit, decimals, smallest or fixed, data, series: [{label, color, dashed}]}]
    // marks: times with a vertical line. hours: the x axis counts hours from 0.
    show(plots, { start, end, marks = [], hours = false }) {
        this.last = [plots, { start, end, marks, hours }];
        // A line on the left edge would only say that the plot begins.
        this.marks = marks.filter((t) => t > start + (end - start) * 0.005);
        const key = JSON.stringify([hours, plots.map((p) => [p.title, p.series])]);
        if (key !== this.key) {
            this.key = key;
            this.charts.forEach((c) => c.destroy());
            this.box.replaceChildren();
            this.charts = plots.map((p) => this.create(p, hours));
        }
        this.charts.forEach((chart, i) => {
            chart.batch(() => {
                chart.setData(plots[i].data, false);
                chart.setScale('x', { min: start, max: end });
            });
        });
        this.box.classList.remove('loading');
    }

    create({ title, unit, decimals, smallest, fixed, data, series }, hours) {
        const box = document.createElement('div');
        box.className = 'chart';
        const heading = document.createElement('h3');
        heading.textContent = title;
        box.append(heading);
        this.box.append(box);
        const axis = {
            stroke: color('--quiet'),
            font: `12px ${css('font-family') || 'sans-serif'}`,
            grid: { stroke: color('--line'), width: 1 },
            ticks: { stroke: color('--line'), width: 1 },
        };
        const format = (_, value) => (value === null || value === undefined ? '–'
            : `${value.toFixed(decimals)}${unit}`);
        const time = (_, value) => {
            if (value === null || value === undefined) return '–';
            return hours ? `${value.toFixed(2)} h` : new Date(value * 1000).toLocaleString();
        };
        const chart = new uPlot({
            ...this.size(),
            scales: { x: { time: !hours }, y: { range: fixed ?? range(smallest) } },
            axes: [hours ? { ...axis, values: (_, ticks) => ticks.map((t) => `${t} h`) } : axis, { ...axis, size: 60 }],
            series: [
                { label: hours ? 'Since the start' : 'Time', value: time },
                ...series.map((s) => ({
                    label: s.label,
                    stroke: color(s.color),
                    width: s.dashed ? 1.5 : 2,
                    dash: s.dashed ? [6, 4] : undefined,
                    points: { show: false },
                    value: format,
                })),
            ],
            cursor: {
                y: false,
                sync: { key: 'bath', setSeries: false },
                drag: { x: true, y: false, setScale: false },
                bind: { dblclick: () => () => this.onRange() },
            },
            hooks: {
                setSelect: [(u) => {
                    // The other plots get the selection too, but only one may answer.
                    if (u.select.width < 4 || u.cursor.event === undefined || u.cursor.event === null) return;
                    const at = (x) => u.posToVal(x, 'x');
                    const [from, to] = [at(u.select.left), at(u.select.left + u.select.width)];
                    this.charts.forEach((c) => c.setSelect({ left: 0, width: 0, top: 0, height: 0 }, false));
                    this.zoom(from, to);
                }],
                drawAxes: [(u) => this.drawMarks(u)],
            },
        }, data, box);
        movable(chart, (from, to) => this.zoom(from, to));
        return chart;
    }

    zoom(from, to) {
        this.charts.forEach((c) => c.setScale('x', { min: from, max: to }));
        this.onRange(from, to);
    }

    drawMarks({ ctx, bbox, scales, valToPos }) {
        ctx.save();
        ctx.strokeStyle = color('--quiet');
        ctx.setLineDash([2, 4]);
        ctx.beginPath();
        this.marks.filter((t) => t >= scales.x.min && t <= scales.x.max).forEach((t) => {
            const x = Math.round(valToPos(t, 'x', true));
            ctx.moveTo(x, bbox.top);
            ctx.lineTo(x, bbox.top + bbox.height);
        });
        ctx.stroke();
        ctx.restore();
    }
}

const has = (values) => values.some((v) => v !== null);
const percent = (values) => values.map((v) => v && v * 100);

// The plot for a recipe that hasn't started, from the answer of /api/recipe.
export const plotsOfRecipe = ({ hours, target }) => [{
    title: 'Target, °C',
    unit: ' °C',
    decimals: 2,
    smallest: 1,
    data: [hours, target],
    series: [{ label: 'Target', color: '--series-2' }],
}];

// The plots for one run or one span of time, from the answer of /api/view.
export function plotsOf({ curves: { time, series }, plug }) {
    const { temperature, target, T_tote: tote, T_room: room, heating_power: power, ...own } = series;
    const plots = [{
        title: 'Water, °C',
        unit: ' °C',
        decimals: 2,
        smallest: 1,
        // A target of 0 means that there is none.
        data: [time, temperature, target.map((v) => v || null)],
        series: [{ label: 'Water', color: '--series-1' }, { label: 'Target', color: '--series-2', dashed: true }],
    }, {
        title: 'Heater power, %',
        unit: ' %',
        decimals: 1,
        fixed: [0, 100],
        data: [time, percent(power)],
        series: [{ label: 'Heater', color: '--series-1' }],
    }];
    if (has(tote) || has(room)) {
        plots.push({
            title: 'Air, °C',
            unit: ' °C',
            decimals: 2,
            smallest: 1,
            data: [time, tote, room],
            series: [{ label: 'Tote', color: '--series-3' }, { label: 'Room', color: '--series-7' }],
        });
    }
    const names = Object.keys(own).filter((name) => has(own[name]));
    if (names.length) {
        plots.push({
            title: 'Inside the controller',
            unit: '',
            decimals: 3,
            smallest: 0.05,
            data: [time, ...names.map((name) => own[name])],
            series: names.map((name, i) => ({ label: name.replaceAll('_', ' '), color: `--series-${i + 1}` })),
        });
    }
    if (plug.time.length) {
        plots.push({
            title: 'Hot plate at the smart plug, W',
            unit: ' W',
            decimals: 1,
            smallest: 20,
            data: [plug.time, plug.series.heater_watts],
            series: [{ label: 'Hot plate with its stirrer', color: '--series-1' }],
        });
    }
    return plots;
}

// Several runs in one plot, each from its own start. views: [{label, start, view}]
export function plotsOfSeveral(views) {
    const joined = (names) => uPlot.join(views.map(({ start, view }) => [
        view.curves.time.map((t) => (t - start) / 3600),
        ...names.map((name) => view.curves.series[name]),
    ]), views.map(() => [1, ...names.map(() => 1)]));
    const colors = views.map((_, i) => `--series-${i + 1}`);
    const [hours, ...temperatures] = joined(['temperature', 'target']);
    return [{
        title: 'Water, °C. Dashed: target',
        unit: ' °C',
        decimals: 2,
        smallest: 1,
        data: [hours, ...temperatures],
        series: views.flatMap(({ label }, i) => [
            { label, color: colors[i] }, { label: `${label}, target`, color: colors[i], dashed: true }]),
    }, {
        title: 'Heater power, %',
        unit: ' %',
        decimals: 1,
        fixed: [0, 100],
        data: joined(['heating_power']).map((values, i) => (i ? values.map((v) => (v ? v * 100 : v)) : values)),
        series: views.map(({ label }, i) => ({ label, color: colors[i] })),
    }];
}
