import threading
from urllib.parse import quote

import pytest
from fake_esp32 import NOW, PASSWORD, serve
from fastapi.testclient import TestClient

from bathserver.alerts import Sender
from bathserver.collector import Collector, Live
from bathserver.control import add_control
from bathserver.device import Device
from bathserver.web import make_app

PAGE_PASSWORD = 'päge password'
RUN = {'segments': [{'kind': 'step', 'to_C': 50, 'duration_h': 4}], 'settings': {'Kp': 0.2}}


@pytest.fixture
def network(esp):
    """The address of a fake that is reached over the network, as the real one is."""
    server = serve(esp, 0)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield f'http://127.0.0.1:{server.server_port}'
    server.shutdown()
    server.server_close()


def make_client(store, esp, device, password=PAGE_PASSWORD):
    collector, live = Collector(device, store), Live(device)
    app = make_app(store, collector, live)
    add_control(
        app, password, device, store, collector, live, Sender(store, ''), clock=lambda: esp.now
    )
    client = TestClient(app, headers={'X-Password': quote(PAGE_PASSWORD, safe='')})
    client.collect = collector.collect
    return client


@pytest.fixture
def client(store, esp, network):
    return make_client(store, esp, Device(network, PASSWORD))


def post(client, path, content, code=200):
    answer = client.post(f'/api/{path}', json=content)
    assert answer.status_code == code, answer.text
    return answer.json() if code == 200 else answer.json()['detail']


def test_every_change_needs_the_password(client, esp, store, monkeypatch):
    async def no_wait(_):
        pass

    monkeypatch.setattr('asyncio.sleep', no_wait)
    changes = [
        ('esp32/stop', {}),
        ('target', {'target': 40}),
        ('start', {'run': RUN}),
        ('runs/1', {}),
        ('alerts/test', {}),
        ('saved/recipe', {'name': 'x', 'content': RUN}),
    ]
    only_ask = {'/api/recipe', '/api/scenario', '/api/checks'}
    routes = {r.path for r in client.app.routes if 'POST' in getattr(r, 'methods', None) or ()}
    assert len(routes - only_ask) == len(changes)
    for path, content in changes:
        for wrong in ('', 'wrong'):
            answer = client.post(f'/api/{path}', json=content, headers={'X-Password': wrong})
            assert answer.status_code == 401, path
    assert esp.run is None and store.saved('recipe') == {}


def test_without_a_password_in_the_config_nothing_can_be_changed(store, esp, network):
    client = make_client(store, esp, Device(network, PASSWORD), password='')
    assert 'no password' in post(client, 'esp32/stop', {}, 403)
    client.headers['X-Password'] = ''
    post(client, 'esp32/stop', {}, 403)


def test_start_hold_continue_and_stop(client, esp):
    sheet = {'salt': 'alum', 'water_before_g': 1000, 'tote_lid': 'on'}
    post(client, 'start', {'run': RUN, 'name': ' First ', 'sheet': sheet})
    assert client.get('/api/live').json()['status']['run']['number'] == 1
    assert client.get('/api/esp32/run').json()['settings']['Kp'] == 0.2
    esp.advance(5)
    client.collect()
    (run,) = client.get('/api/runs').json()
    assert run['name'] == 'First' and run['settings']['Kp'] == 0.2
    assert (run['sheet']['salt'], run['sheet']['water_before_g']) == ('alum', 1000)

    post(client, 'esp32/run/hold', {})
    assert client.get('/api/live').json()['status']['run']['hold'] == 'by_hand'
    post(client, 'esp32/run/continue', {})
    assert post(client, 'esp32/run/continue', {}, 409) == "The run isn't on hold"
    assert post(client, 'esp32/run/settings', {'Kp': 5}, 400) == 'Kp is outside its limits'
    assert post(client, 'start', {'run': RUN}, 409) == 'A run is going on. Stop it first'
    post(client, 'esp32/stop', {})
    assert esp.run is None


def test_a_refused_start_leaves_no_name_for_the_next_run(client, esp):
    esp.fault = 'too_hot'
    assert 'locked' in post(client, 'start', {'run': RUN, 'name': 'Refused'}, 409)
    esp.fault = 'none'
    esp.start_run()
    esp.advance(3)
    client.collect()
    assert client.get('/api/runs').json()[0]['name'] == ''


def test_a_name_waits_only_for_the_run_it_was_meant_for(store, esp):
    esp.start_run()
    esp.advance(3)
    store.expect_run(NOW + 5000, 'Later', {})
    store.add(*esp.log(0))
    assert store.runs()[0]['name'] == ''
    esp.advance(5000)
    esp.start_run()
    esp.advance(3)
    store.add(*esp.log(3))
    assert [r['name'] for r in store.runs()] == ['Later', '']


def test_a_new_target_never_starts_a_run(client, esp):
    assert 'No run' in post(client, 'target', {'target': 40}, 409)
    post(client, 'start', {'run': {'target': 45}})
    post(client, 'target', {'target': 40})
    assert esp.target() == 40
    post(client, 'esp32/stop', {})
    post(client, 'start', {'run': RUN})
    post(client, 'target', {'target': 40}, 409)


def test_only_known_requests_are_passed_on(client):
    for path in ('esp32/run', 'esp32/anything', 'esp32/../status'):
        assert client.post(f'/api/{path}', json={}).status_code in (404, 405)
    assert client.get('/api/esp32/log').status_code == 404
    assert len(client.get('/api/esp32/probes').json()['probes']) == 3


def test_problems_with_the_esp32_are_explained(store, esp, network):
    client = make_client(store, esp, Device(network, 'wrong password'))
    assert 'esp32_password' in post(client, 'esp32/stop', {}, 502)
    client = make_client(store, esp, Device('http://127.0.0.1:1', PASSWORD))
    assert 'may have happened' in post(client, 'esp32/stop', {}, 504)
    assert client.get('/api/esp32/run').status_code == 504


def texts(checks, ok):
    return [c['text'] for c in checks if c['ok'] is ok]


def test_start_checks(client, esp):
    esp.plug_address = '192.168.1.50'
    esp.water = 49.0
    client.collect()
    checks = post(client, 'checks', RUN)
    assert texts(checks, False) == [] and len(checks) == 11

    esp.plug_address, esp.water, esp.clock_set, esp.fault = None, 21.0, False, 'crashes'
    checks = post(client, 'checks', RUN)
    assert [c['text'] for c in checks if c['needed'] and not c['ok']] == ['The heater is locked']
    bad = ' '.join(texts(checks, False))
    for part in (
        'no smart plug',
        "doesn't know the time",
        'at 21.0 °C and the recipe starts at 50',
    ):
        assert part in bad
    assert 'from 0 to 80' in post(client, 'checks', {'target': 90}, 400)


def test_start_checks_without_the_esp32(store, esp):
    client = make_client(store, esp, Device('http://127.0.0.1:1', PASSWORD))
    (check,) = post(client, 'checks', RUN)
    assert check['needed'] and not check['ok']


def test_a_scenario_of_the_simulator(client):
    text = """
[controller]
name = "firmware_pid"
[controller.params]
Ki = 0.00002
[setpoint]
kind = "recipe"
[[setpoint.segments]]
kind = "step"
to_C = 55
duration_h = 4
"""
    run = post(client, 'scenario', {'text': text})
    assert run['controller'] == 'firmware_pid' and run['settings'] == {'Ki': 2e-5}
    assert post(client, 'recipe', run)['end_s'] == 4 * 3600
    assert 'TOML' in post(client, 'scenario', {'text': '= 5'}, 400)
    assert 'setpoint' in post(client, 'scenario', {'text': ''}, 400)


def test_saved_recipes(client):
    post(client, 'saved/recipe', {'name': 'slow', 'content': {'target': 40}})
    post(client, 'saved/recipe', {'name': 'slow', 'content': {'target': 45}})
    post(client, 'saved/settings', {'name': 'slow', 'content': {'Kp': 0.2}})
    assert client.get('/api/saved/recipe').json() == {'slow': {'target': 45}}
    post(client, 'saved/recipe', {'name': 'slow', 'content': None})
    assert client.get('/api/saved/recipe').json() == {}
    assert len(client.get('/api/saved/settings').json()) == 1


def test_the_run_sheet_can_be_changed_later(client, esp):
    esp.start_run()
    esp.advance(3)
    client.collect()
    post(client, 'runs/1', {'name': 'Alum 1', 'sheet': {'water_after_g': 987.5, 'notes': 'a\nb'}})
    run = client.get('/api/runs').json()[0]
    assert (run['name'], run['sheet']['water_after_g'], run['sheet']['notes']) == (
        'Alum 1',
        987.5,
        'a\nb',
    )
    post(client, 'runs/9', {}, 404)
    assert client.post('/api/runs/1', json={'sheet': {'water_after_g': -1}}).status_code == 422
