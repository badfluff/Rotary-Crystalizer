"""What the plots show: curves with few enough points, and the events between two times."""

import numpy as np

from .log_format import CHANGE, FAULTS, MISSING, MODES, READING, START, STATE, decode, name

POINTS = 1500  # of each curve, about what a screen can show
BREAK_S = 30  # without a reading for this long, the line has a gap. Normal is 1 s, or 10 s

_ENTRY = np.dtype(
    [
        ('number', '<u4'),
        ('time', '<u4'),
        ('boot', '<u2'),
        ('run', '<u2'),
        ('type', 'u1'),
        ('flags', 'u1'),
        ('check', '<u2'),
        ('temperature', '<i2'),
        ('T_tote', '<i2'),
        ('T_room', '<i2'),
        ('target', '<i2'),
        ('heating_power', '<i2'),
        ('controller_data', 'V6'),
    ]
)
_SCALES = {'temperature': 256, 'target': 256, 'T_tote': 256, 'T_room': 256, 'heating_power': 10000}


def view(store, run=None, start=None, end=None, points=POINTS):
    """The curves and events of a run, of a part of it, or of everything between two times."""
    rows = store.raw_entries(run['id'] if run else None, start, end)
    times = np.array([r[0] for r in rows], dtype=np.int64)
    runs = np.array([r[1] or 0 for r in rows], dtype=np.int64)
    raw = [r[2] for r in rows]
    entries = np.frombuffer(b''.join(raw), _ENTRY)
    # A clock that was corrected can make a time go back. Plots can't.
    order = np.argsort(times, kind='stable')
    readings = order[entries['type'][order] == READING]

    columns = _columns(entries[readings])
    for id, table in store.tables(set(np.unique(runs).tolist())).items():
        mine = runs[readings] == id
        for c, values in _controller_columns(entries[readings][mine], table).items():
            columns.setdefault(c, np.full(len(readings), np.nan))[mine] = values
    if run:
        start, end = start or run['start'], end or run['end']
    plug = list(store.plug_between(start or 0, end or 0))
    plug_times = np.array([t for t, _ in plug], dtype=np.int64)
    watts = np.array([w for _, w in plug], dtype=float)
    return {
        'start': start,
        'end': end,
        'curves': thin(times[readings], columns, points),
        'plug': thin(plug_times, {'heater_watts': watts}, points),
        'events': _events(store, times, runs, raw, entries, order, one_run=run is not None),
    }


def _columns(readings):
    return {
        c: np.where(readings[c] == MISSING, np.nan, readings[c] / scale)
        for c, scale in _SCALES.items()
    }


def _controller_columns(readings, table):
    """The controller's own values, as its table divides the 6 bytes."""
    if not table:
        return {}
    formats = {'int8': '<i1', 'int16': '<i2', 'int32': '<i4', 'float32': '<f4'}
    fields = np.dtype([(f['name'], formats[f['type']]) for f in table])
    used = np.frombuffer(readings['controller_data'].tobytes(), 'u1').reshape(-1, 6)
    values = np.frombuffer(used[:, : fields.itemsize].tobytes(), fields)
    columns = {}
    for f in table:
        v = values[f['name']]
        whole = np.issubdtype(v.dtype, np.integer)
        missing = v == np.iinfo(v.dtype).min if whole else np.isnan(v)
        columns[f['name']] = np.where(missing, np.nan, v.astype(float) / f['scale'])
    return columns


def thin(times, columns, points):
    """At most about `points` points for each curve, without hiding a spike.

    The time is divided into equal steps, and each step keeps its lowest and highest value.
    Nothing is averaged.
    """
    width = 0
    if len(times) > points:
        steps = points // 2
        width = (times[-1] - times[0] + 1) / steps
        step = ((times - times[0]) / width).astype(np.int64)
        first = np.flatnonzero(np.diff(step, prepend=-1))
        last = np.append(first[1:], len(times)) - 1
        x = np.stack([times[first], times[last]], axis=1).ravel()
        keep = np.stack([np.ones(len(first), bool), last > first], axis=1).ravel()
        thinned = {}
        for c, values in columns.items():
            low = np.fmin.reduceat(values, first)
            high = np.fmax.reduceat(values, first)
            # Lowest first if the curve rises here. Otherwise a steep ramp would get teeth.
            falls = values[last] < values[first]
            pair = np.stack([np.where(falls, high, low), np.where(falls, low, high)], axis=1)
            thinned[c] = pair.ravel()[keep]
        times, columns = x[keep], thinned

    gaps = np.flatnonzero(np.diff(times) > max(BREAK_S, 3 * width)) + 1
    x = np.insert(times, gaps, times[gaps - 1] + 1)
    return {
        'time': x.tolist(),
        'series': {c: _numbers(np.insert(v, gaps, np.nan)) for c, v in columns.items()},
    }


def _numbers(values):
    """NaN isn't allowed in JSON."""
    return [None if v != v else v for v in np.round(values, 4).tolist()]


def _events(store, times, runs, raw, entries, order, one_run):
    """Everything that happened, in order."""
    records = {r['id']: r for r in store.runs()} if len(times) else {}
    events = []

    def add(i, text):
        events.append({'time': int(times[i]), 'text': text})

    def label(run):
        return f'Run {records[run]["number"]}' if run in records else 'Run'

    for i in order[np.isin(entries['type'][order], (START, CHANGE))]:
        values = decode(raw[i]).values
        if entries['type'][i] == START:
            add(i, f'The ESP32 started: {values["reason"]}')
        else:
            settings = list(records.get(runs[i], {}).get('settings', {}))
            n = values['setting']
            setting = settings[n] if n < len(settings) else f'setting {n + 1}'
            add(i, f'{setting} changed from {values["before"]:.6g} to {values["after"]:.6g}')

    readings = order[entries['type'][order] == READING]
    for i, before, now in () if one_run else _changes(readings, runs[readings]):
        if before:
            add(i, f'{label(before)} ended')
        if now:
            add(i, f'{label(now)} started' if before is not None else f'{label(now)} was going on')
    flags = entries['flags'][readings]
    for i, _, now in _changes(readings, flags >> 2 & 7):
        if name(MODES, now) == 'manual':
            add(i, 'Manual mode')
    for i, before, now in _changes(readings, flags >> 5 & 7):
        if now:
            add(i, f'The heater was locked: {name(FAULTS, now).replace("_", " ")}')
        elif before:
            add(i, 'The heater was unlocked')

    hold = 'none'
    for i in order[entries['type'][order] == STATE]:
        now = decode(raw[i]).values['hold']
        if now != hold:
            add(i, HOLD_TEXTS.get(now, now))
        hold = now
    return sorted(events, key=lambda e: e['time'])


HOLD_TEXTS = {
    'none': 'The recipe went on',
    'by_hand': 'Hold, by hand',
    'too_cold': 'Hold, because the bath was too cold',
    'reheating': 'Reheating to the recipe',
}


def _changes(indices, values):
    """(index, value before, value now) wherever it changes, and at the start."""
    for at in np.flatnonzero(np.diff(values, prepend=-1)) if len(values) else ():
        before = None if at == 0 else int(values[at - 1])
        yield indices[at], before, int(values[at])
