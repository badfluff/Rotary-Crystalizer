"""Writes simulator_data.hpp: what the simulator does with a few recipes and controllers.

Run it in the crystal-bath-sim repository, only when a recipe here or the simulator changes:

    uv run python path/to/test/test_recipe/make_data.py
"""
import math
from pathlib import Path

from bathsim import api
from bathsim.core.controller import Reading
from bathsim.core.setpoint import PieceTable, pieces_through
from bathsim.profiles.recipe import HoldSegment, RampSegment, Recipe, StepSegment

# The same recipes as in test_main.cpp, in the same order.
RECIPES = [
    # configs/scenarios/recipe.toml
    Recipe([StepSegment(55, 4), RampSegment(50, 0.5), HoldSegment(2)]),
    # configs/scenarios/grow_3day.toml
    Recipe([StepSegment(55, 4), RampSegment(45, 0.25), RampSegment(31, 0.5)]),
    # Up and down, a jump in the middle, and a ramp that goes nowhere
    Recipe([StepSegment(30, 0.5), RampSegment(47.3, 7), HoldSegment(1.25), StepSegment(40, 1),
            RampSegment(40, 1), RampSegment(12.5, 11)]),
]
POINTS = ([0.5, 24, 48, 48, 72], [55, 54.3, 49.1, 48, 35])
CONTROLLERS = {
    'firmware_pid': dict(Kp=0.1, Ki=0.0001, Kd_rising=30, Kd_falling=10),
    'bang_bang': dict(hysteresis_C=0.3),
}


def times(end_s):
    return [end_s * 1.1 * i / 40 for i in range(41)]


def water(t):
    """A water temperature that comes from below, passes the target and swings around it."""
    return round((39.5 - 8 * math.exp(-t / 300) + 2 * math.sin(t / 97)) * 16) / 16


def outputs(name, settings):
    """The power every 2 s for 20 min, on a slow ramp that starts at 40 °C."""
    recipe = Recipe([StepSegment(40, 0.1), RampSegment(35, 2)])
    controller = api.CONTROLLERS.get(name)(**settings)
    controller.reset(0)
    result = []
    for k in range(600):
        t = 2.0 * (k + 1)
        readings = tuple(_reading(s) for s in (t - 2, t - 1))
        result.append(min(max(controller.update(api.ControlContext(
            t=t, dt=2, setpoint=recipe.value(t), measured=readings[-1].T_C, readings=readings,
            setpoint_at=recipe.value, setpoint_rate=recipe.rate(t))), 0), 1))
    return result[::10]


def _reading(t):
    return Reading(t, t + 0.75, water(t))


def array(name, values):
    text = ', '.join(f'{v:.12g}' for v in values)
    return f'static const double {name}[] = {{{text}}};\n'


out = '// Written by make_data.py. Do not edit.\n// clang-format off\n#pragma once\n\n'
targets = [[r.value(t) for t in times(r.end_s)] for r in RECIPES]
table = PieceTable(pieces_through([3600 * t for t in POINTS[0]], POINTS[1]))
targets.append([table.value(t) for t in times(72 * 3600)])
for i, values in enumerate(targets):
    out += array(f'kTargets{i}', values)
for name, settings in CONTROLLERS.items():
    out += array(f'kPower_{name}', outputs(name, settings))
Path(__file__).with_name('simulator_data.hpp').write_text(out, encoding='utf-8')
