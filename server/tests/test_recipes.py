import re
import sqlite3
from pathlib import Path

import pytest

from bathserver import recipes
from bathserver.store import _UPGRADES, Store

FIRMWARE_TESTS = Path(__file__).parents[2] / 'test' / 'test_recipe'


def step(to_C, hours):
    return {'kind': 'step', 'to_C': to_C, 'duration_h': hours}


def ramp(to_C, rate):
    return {'kind': 'ramp', 'to_C': to_C, 'rate_C_per_h': rate}


def hold(hours):
    return {'kind': 'hold', 'duration_h': hours}


# The same as in make_data.py, in the same order.
RUNS = [
    {'segments': [step(55, 4), ramp(50, 0.5), hold(2)]},
    {'segments': [step(55, 4), ramp(45, 0.25), ramp(31, 0.5)]},
    {
        'segments': [
            step(30, 0.5),
            ramp(47.3, 7),
            hold(1.25),
            step(40, 1),
            ramp(40, 1),
            ramp(12.5, 11),
        ]
    },
    {'points': {'t_h': [0.5, 24, 48, 48, 72], 'T_C': [55, 54.3, 49.1, 48, 35]}},
]


@pytest.mark.parametrize('i', range(4))
def test_same_curve_as_the_simulator_and_the_firmware(i):
    data = (FIRMWARE_TESTS / 'simulator_data.hpp').read_text(encoding='utf-8')
    numbers = re.search(rf'kTargets{i}\[\] = {{(.*?)}}', data)[1]
    expected = [float(n) for n in numbers.split(',')]
    pieces = recipes.pieces(RUNS[i])
    times = [pieces[-1][0] * 1.1 * k / 40 for k in range(41)]
    assert [recipes.target(pieces, t) for t in times] == pytest.approx(expected, abs=1e-6)


def test_preview_has_the_corners():
    run = {'segments': [step(55, 4), ramp(50, 0.5), step(40, 1)]}
    assert recipes.preview(run) == {
        'hours': [0, 4, 4, 14, 14, 15, 15],
        'target': [55, 55, 55, 50, 40, 40, 40],
        'end_s': 15 * 3600,
        'first_C': 55,
    }
    assert recipes.preview({'target': 45})['target'] == [45]


@pytest.mark.parametrize(
    ('run', 'reason'),
    [
        ({}, 'The target is missing'),
        ({'target': 81}, 'from 0 to 80'),
        ({'target': True}, 'not a number'),
        ({'target': float('nan')}, 'not a number'),
        ({'segments': []}, 'no steps'),
        ({'segments': [ramp(50, 1)]}, 'first line must be a step'),
        ({'segments': [step(50, -1)]}, 'negative'),
        ({'segments': [step(50, 1), ramp(40, 0)]}, 'Line 2: the rate'),
        ({'segments': [step(50, 1), {'kind': 'jump'}]}, 'Line 2 must be'),
        ({'segments': [step(50, 1), 'x']}, 'Line 2 must be'),
        ({'segments': [step(50, 2001)]}, 'longer than 2000'),
        ({'segments': [step(50, 1)] * 65}, 'more than 64'),
        ({'points': {'t_h': [0, 1], 'T_C': [50]}}, 'equally long'),
        ({'points': {'t_h': [1, 0], 'T_C': [50, 50]}}, 'go back'),
    ],
)
def test_mistakes_are_explained(run, reason):
    with pytest.raises(ValueError, match=reason):
        recipes.pieces(run)


def test_64_segments_are_allowed():
    assert len(recipes.pieces({'segments': [step(50, 1)] * 64})) == 65


def test_an_older_database_is_brought_up_to_date(tmp_path):
    path = tmp_path / 'bath.db'
    db = sqlite3.connect(path)
    db.executescript(f'{_UPGRADES[0]} PRAGMA user_version = 1;')
    db.execute("INSERT INTO logs VALUES (1, 'ab12', 1)")
    db.execute('INSERT INTO runs VALUES (1, 1, 3, 0, NULL, NULL, 1, 2)')
    db.commit()
    db.close()
    for _ in range(2):  # and the second time there is nothing to do
        (run,) = Store(path).runs()
        assert (run['number'], run['name'], run['sheet']) == (3, '', {})
