import numpy as np
import pytest
from fake_esp32 import NOW
from fastapi.testclient import TestClient

from bathserver.collector import Live
from bathserver.curves import thin
from bathserver.web import make_app


@pytest.fixture
def client(esp, store, collector):
    return TestClient(make_app(store, collector, Live(esp)))


def view(client, **query):
    answer = client.get('/api/view', params=query)
    assert answer.status_code == 200
    return answer.json()


def events(answer):
    return [(e['time'] - NOW, e['text']) for e in answer['events']]


def test_few_readings_stay_as_they_are():
    t = np.arange(5)
    assert thin(t, {'a': t * 1.0}, 10) == {
        'time': [0, 1, 2, 3, 4],
        'series': {'a': [0, 1, 2, 3, 4]},
    }


def test_no_spike_gets_lost_and_no_ramp_gets_teeth():
    t = np.arange(100_000)
    up, down = t / 1000, 100 - t / 1000
    flat = np.zeros(len(t))
    flat[54_321], flat[77_777] = 5, -7
    few = thin(t, {'up': up, 'down': down, 'flat': flat}, 1000)
    assert len(few['time']) == 1000
    assert (few['time'][0], few['time'][-1]) == (0, 99_999)
    s = few['series']
    assert s['up'] == sorted(s['up']) and s['down'] == sorted(s['down'], reverse=True)
    assert (max(s['flat']), min(s['flat'])) == (5, -7)


def test_a_time_without_readings_is_a_gap_in_the_line():
    t = np.array([0, 10, 20, 100, 110])
    assert thin(t, {'a': np.ones(5)}, 10) == {
        'time': [0, 10, 20, 21, 100, 110],
        'series': {'a': [1, 1, 1, None, 1, 1]},
    }
    long = np.concatenate([np.arange(10_000), np.arange(50_000, 60_000)])
    assert thin(long, {'a': np.ones(20_000)}, 1000)['series']['a'].count(None) == 1


def test_missing_values_are_gaps_too():
    values = np.ones(5000)
    values[1000:3000] = np.nan
    few = thin(np.arange(5000), {'a': values}, 100)['series']['a']
    assert 35 <= few.count(None) <= 41 and len(few) == 100


def test_curves_are_the_same_numbers_as_in_the_csv_file(esp, collector, client):
    import csv
    import io

    esp.start_run()
    esp.advance(50)
    collector.collect()
    rows = list(csv.DictReader(io.StringIO(client.get('/api/runs/1.csv').text)))
    curves = view(client, run=1)['curves']
    assert len(curves['time']) == 50
    for name, values in curves['series'].items():
        in_file = [round(float(r[name]), 4) if r[name] else None for r in rows]
        assert values == in_file, name
    assert set(curves['series']) >= {'temperature', 'target', 'p_term', 'd_term'}


def test_events_of_a_run(esp, collector, client):
    esp.advance(10)
    esp.start_run()
    esp.advance(10)
    esp.change('Kp', 0.2)
    esp.advance(10)
    esp.hold('too_cold')
    esp.advance(10)
    esp.hold('none')
    esp.restart(off_s=100, clock_set=True)
    esp.advance(10)
    esp.stop_run()
    esp.advance(10)
    collector.collect()
    during = [
        (20, 'Kp changed from 0.1 to 0.2'),
        (30, 'Hold, because the bath was too cold'),
        (40, 'The recipe went on'),
        (140, 'The ESP32 started: power on, reset button or upload'),
    ]
    assert events(view(client, run=1)) == during
    everything = events(view(client, start=NOW, end=NOW + 1000))
    assert everything[0] == (0, 'The ESP32 started: power on, reset button or upload')
    assert everything[1:] == [(11, 'Run 1 started'), *during, (151, 'Run 1 ended')]


def test_a_part_of_a_run(esp, collector, client):
    esp.start_run()
    esp.advance(5000)
    collector.collect()
    assert len(view(client, run=1)['curves']['time']) == 1500
    part = view(client, run=1, start=NOW + 1000, end=NOW + 1099)['curves']['time']
    assert part == list(range(NOW + 1000, NOW + 1100))


def test_plug_and_nothing(esp, store, collector, client):
    store.add_plug(NOW + 5, 61.5)
    answer = view(client, start=NOW, end=NOW + 10)
    assert answer['plug'] == {'time': [NOW + 5], 'series': {'heater_watts': [61.5]}}
    assert answer['curves']['time'] == [] and answer['events'] == []
    assert client.get('/api/view').status_code == 400
    assert client.get('/api/view?run=7').status_code == 404


def test_live_asks_once_for_everyone(esp):
    now, asked = [1000.0], []
    status = esp.status
    esp.status = lambda: (asked.append(now[0]), status())[1]
    live = Live(esp, clock=lambda: now[0])
    first = live.state()
    assert first['answered'] == 1000 and live.state() is first and asked == [1000]
    now[0], esp.away = 1002, True
    later = live.state()
    assert later['problem'] == 'away'
    assert (later['status'], later['answered']) == (first['status'], 1000)


def test_controller_values_when_the_controller_changes(esp, collector, client):
    """Each run's bytes are divided by the table of its own controller."""
    for controller in ('bang_bang', 'firmware_pid'):
        esp.start_run(controller)
        esp.advance(2)
    collector.collect()
    series = view(client, start=NOW, end=NOW + 10)['curves']['series']
    assert series['p_term'] == [None, None, 0.3, 0.3]
