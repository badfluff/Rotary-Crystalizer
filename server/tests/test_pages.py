import csv
import io
from datetime import datetime
from pathlib import Path

import pytest
from fake_esp32 import NOW
from fastapi.testclient import TestClient

from bathserver import config
from bathserver.collector import Live
from bathserver.web import add_pages, make_app


@pytest.fixture
def client(esp, store, collector):
    app = make_app(store, collector, Live(esp))
    add_pages(app)
    return TestClient(app)


def rows(answer):
    assert answer.status_code == 200
    return list(csv.DictReader(io.StringIO(answer.text)))


def test_a_run_as_csv_follows_the_rules_of_the_simulator(esp, store, collector, client):
    """load_log() in crystal-bath-sim needs these columns, a time in every row, and times that are
    all with or all without a zone."""
    esp.advance(5)  # before the run, so not in its file
    esp.start_run()
    esp.advance(20)
    store.add_plug(NOW + 10, 61.5)
    collector.collect()
    (run,) = client.get('/api/runs').json()
    answer = client.get(f'/api/runs/{run["id"]}.csv')
    assert 'run_1_' in answer.headers['content-disposition']
    data = rows(answer)
    assert len(data) == 20
    times = [datetime.fromisoformat(r['timestamp']) for r in data]
    assert all(t.tzinfo for t in times)
    assert [t.timestamp() for t in times] == list(range(NOW + 6, NOW + 26))
    assert all(float(r['temperature']) > 0 and float(r['target']) == 55 for r in data)
    assert {r['heating_power'] for r in data} == {'1.0'}
    first = data[0]
    assert (first['p_term'], first['i_term'], first['d_term']) == ('0.3', '-0.02', '')
    watts = [r['heater_watts'] for r in data]
    assert watts == [''] * 4 + ['61.5'] * 16  # 15 s long, then the reading is too old


def test_readings_between_two_times_need_no_run(esp, collector, client):
    esp.advance(10)
    esp.start_run('bang_bang')
    esp.advance(10)
    collector.collect()
    span = {
        'start': datetime.fromtimestamp(NOW + 5).isoformat(),
        'end': datetime.fromtimestamp(NOW + 14).isoformat(),
    }
    data = rows(client.get('/api/readings.csv', params=span))
    assert [r['run'] for r in data] == ['0'] * 6 + ['1'] * 4
    backwards = {'start': span['end'], 'end': span['start']}
    assert client.get('/api/readings.csv', params=backwards).status_code == 400


def test_readings_whose_time_was_never_known_are_left_out(esp, collector, client):
    esp.advance(3)
    esp.start_run()
    esp.advance(3)
    esp.restart()
    esp.advance(3)
    collector.collect()
    assert len(rows(client.get('/api/runs/1.csv'))) == 3


def test_page_and_state(esp, collector, client):
    assert 'Live' in client.get('/').text
    assert 'Past runs' in client.get('/runs').text
    assert client.get('/live.js').headers['content-type'].startswith('text/javascript')
    assert client.get('/api/runs/5.csv').status_code == 404
    assert client.get('/api/collector').json()['last_answer'] is None
    collector.collect()
    assert client.get('/api/collector').json()['last_entry'] == 1


def test_config(tmp_path):
    path = tmp_path / 'bath.toml'
    path.write_text('esp32 = "192.168.1.40/"', encoding='utf-8')
    c = config.load(path)
    assert (c.esp32, c.data, c.port) == ('http://192.168.1.40', tmp_path.resolve() / 'data', 8000)
    for wrong in ('esp = "x"', 'port = "8000"', 'port = 0', 'esp32 = 5', 'data = ""'):
        path.write_text(wrong, encoding='utf-8')
        with pytest.raises(ValueError):
            config.load(path)


def test_the_example_config_is_valid():
    assert config.load(Path(__file__).parents[1] / 'bath.example.toml').port == 8000
