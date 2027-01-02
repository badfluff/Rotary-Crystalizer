"""Recipes: what a run's target does over time.

A run is written the way the ESP32 takes it, see lib/bathcore/src/bathcore/run_json.hpp. The ESP32
decides what is allowed. The same rules are here so that a mistake shows before a run is started,
and the tests compare the curves with the simulator's. tools/start_run.py uses this file too, so it
must not need anything that isn't part of Python.
"""

import math
import tomllib

MAX_C = 80
MAX_HOURS = 2000
MAX_PIECES = 65  # 64 segments, and the final target that holds


def from_scenario(scenario):
    """A run from one of the simulator's scenario files. ValueError if the ESP32 can't do it."""
    setpoint = dict(scenario.get('setpoint', {}))
    kind = setpoint.pop('kind', None)
    if kind == 'recipe' and 'segments' in setpoint:
        run = {'segments': setpoint['segments']}
    elif kind == 'constant' and 'T_C' in setpoint:
        run = {'target': setpoint['T_C']}
    elif kind == 'points' and 'file' not in setpoint and {'t_h', 'T_C'} <= setpoint.keys():
        run = {'points': {'t_h': setpoint['t_h'], 'T_C': setpoint['T_C']}}
    else:
        raise ValueError('[setpoint] must be a recipe, a constant, or points without a file')

    controller = scenario.get('controller', {})
    if 'file' in controller or 'param_set' in controller:
        raise ValueError('[controller] must have a name, and its settings in [controller.params]')
    if 'name' in controller:
        run['controller'] = controller['name']
    run['settings'] = controller.get('params', {})
    return run


def from_scenario_text(text):
    try:
        return from_scenario(tomllib.loads(text))
    except tomllib.TOMLDecodeError as error:
        raise ValueError(f"This isn't a valid TOML file: {error}") from error


def pieces(run):
    """The target as straight pieces: (start in s, °C at the start, °C/h). The last one holds.

    ValueError says what is wrong.
    """
    if 'segments' in run:
        return _from_segments(run['segments'])
    if 'points' in run:
        return _from_points(run['points'])
    return [(0.0, _temperature(run.get('target'), 'The target'), 0.0)]


def _number(value, what):
    if isinstance(value, bool) or not isinstance(value, int | float) or not math.isfinite(value):
        raise ValueError(f'{what} is missing or not a number')
    return float(value)


def _temperature(value, what):
    value = _number(value, what)
    if not 0 <= value <= MAX_C:
        raise ValueError(f'{what} must be from 0 to {MAX_C} °C')
    return value


def _from_segments(segments):
    if not isinstance(segments, list) or not segments:
        raise ValueError('The recipe has no steps')
    if len(segments) >= MAX_PIECES:
        raise ValueError(f'The recipe has more than {MAX_PIECES - 1} steps')
    result, end_s, last_C = [], 0.0, None
    for i, segment in enumerate(segments, 1):
        what = f'Line {i}'
        kind = segment.get('kind') if isinstance(segment, dict) else None
        if last_C is None and kind != 'step':
            raise ValueError('The first line must be a step to a temperature')
        rate = 0.0
        if kind == 'step':
            start_C = to_C = _temperature(segment.get('to_C'), f'{what}: the temperature')
            hours = _number(segment.get('duration_h'), f'{what}: the time')
        elif kind == 'hold':
            start_C = to_C = last_C
            hours = _number(segment.get('duration_h'), f'{what}: the time')
        elif kind == 'ramp':
            start_C, to_C = last_C, _temperature(segment.get('to_C'), f'{what}: the temperature')
            speed = _number(segment.get('rate_C_per_h'), f'{what}: the rate')
            if not 0.0001 <= speed <= 1000:
                raise ValueError(f'{what}: the rate must be from 0.0001 to 1000 °C/h')
            hours = abs(to_C - start_C) / speed
            rate = math.copysign(speed, to_C - start_C) if hours else 0.0
        else:
            raise ValueError(f'{what} must be a step, a ramp or a hold')
        if hours < 0:
            raise ValueError(f"{what}: the time can't be negative")
        result.append((end_s, start_C, rate))
        end_s += hours * 3600
        last_C = to_C
        if end_s > MAX_HOURS * 3600:
            raise ValueError(f'The recipe is longer than {MAX_HOURS} hours')
    return [*result, (end_s, last_C, 0.0)]


def _from_points(points):
    hours, temperatures = points.get('t_h'), points.get('T_C')
    if not isinstance(hours, list) or not isinstance(temperatures, list) or not hours:
        raise ValueError('The points need the lists t_h and T_C')
    if len(hours) != len(temperatures):
        raise ValueError('The lists t_h and T_C must be equally long')
    result, end_s = [], 0.0
    for i, (h, t) in enumerate(zip(hours, temperatures, strict=True), 1):
        at = _number(h, f'Point {i}: the time') * 3600
        T_C = _temperature(t, f'Point {i}: the temperature')
        if not end_s <= at <= MAX_HOURS * 3600:
            raise ValueError(f"Point {i}: times can't go back or pass {MAX_HOURS} hours")
        if not result:
            result.append((0.0, T_C, 0.0))
        if at > end_s:
            start_s, start_C, _ = result[-1]
            result[-1] = (start_s, start_C, (T_C - start_C) / (at - start_s) * 3600)
            result.append((at, T_C, 0.0))
            end_s = at
        else:
            result[-1] = (at, T_C, 0.0)
    if len(result) > MAX_PIECES:
        raise ValueError(f'There are more than {MAX_PIECES - 1} lines between the points')
    return result


def target(pieces, t_s):
    """If several pieces start together, the last one wins."""
    start_s, T_C, rate = [p for p in pieces if p[0] <= t_s][-1]
    return T_C + rate * (t_s - start_s) / 3600


def preview(run):
    """The corners of the curve in hours and °C, and how long it is."""
    all_pieces = pieces(run)
    hours, temperatures = [], []
    ends = [p[0] for p in all_pieces[1:]]
    for (start_s, T_C, rate), end_s in zip(all_pieces, ends, strict=False):
        hours += [start_s / 3600, end_s / 3600]
        temperatures += [T_C, T_C + rate * (end_s - start_s) / 3600]
    return {
        'hours': [*hours, all_pieces[-1][0] / 3600],
        'target': [round(t, 6) for t in [*temperatures, all_pieces[-1][1]]],
        'end_s': all_pieces[-1][0],
        'first_C': all_pieces[0][1],
    }
