import os
import sqlite3
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from datetime import datetime
from urllib.request import urlopen

import pytest
from fastapi.testclient import TestClient

from bathserver import autostart, config
from bathserver.backup import Backups
from bathserver.collector import Live
from bathserver.store import Store
from bathserver.web import make_app

DAY = 24 * 3600


class Clock:
    def __init__(self):
        self.now = datetime(2027, 1, 30, 12).timestamp()

    def __call__(self):
        return self.now


@pytest.fixture
def clock():
    return Clock()


def names(folder):
    return sorted(f.name for f in folder.iterdir())


def test_a_backup_opens(esp, store, collector, clock):
    esp.start_run()
    esp.advance(100)
    collector.collect()
    backups = Backups(store.path, clock=clock)
    backups.collect()
    assert backups.problem == ''
    assert names(backups.folder) == ['bath_2027-01-30.db']
    copy = Store(backups.folder / 'bath_2027-01-30.db')
    assert copy.runs() == store.runs()
    assert copy.position() == store.position()


def test_one_per_day_and_the_last_14(store, clock):
    backups = Backups(store.path, clock=clock)
    backups.folder.mkdir()
    (backups.folder / 'bath_before_the_move.db').touch()
    for _ in range(20):
        backups.collect()
        clock.now += DAY / 2
        backups.collect()
        clock.now += DAY / 2
    found = names(backups.folder)
    assert len(found) == 15
    assert found[0] == 'bath_2027-02-06.db' and found[-2] == 'bath_2027-02-19.db'
    assert found[-1] == 'bath_before_the_move.db'  # not ours


def test_second_folder(store, clock, tmp_path):
    second = tmp_path / 'drive'
    backups = Backups(store.path, second, clock)
    backups.collect()
    assert 'drive' in backups.problem
    assert not second.exists()
    second.mkdir()  # the drive is connected again
    backups.collect()
    assert backups.problem == ''
    assert names(second) == names(backups.folder) == ['bath_2027-01-30.db']
    assert [f['copies'] for f in backups.state()['folders']] == [1, 1]


def test_a_failed_backup_leaves_nothing(tmp_path, clock):
    database = tmp_path / 'bath.db'
    database.write_bytes(b'not a database at all' * 100)
    backups = Backups(database, clock=clock)
    backups.collect()
    assert backups.problem
    assert names(backups.folder) == []
    assert backups.state()['folders'][0]['last'] is None


def test_state_of_the_server(esp, store, collector, clock):
    backups = Backups(store.path, clock=clock)
    backups.collect()
    client = TestClient(make_app(store, collector, Live(esp), backups=backups))
    state = client.get('/api/server').json()
    assert state['database']['bytes'] > 0
    assert state['backups']['folders'][0]['copies'] == 1


def test_second_folder_in_the_config(tmp_path):
    path = tmp_path / 'bath.toml'
    path.write_text('backup = "copies"')
    assert config.load(path).backup == tmp_path / 'copies'
    path.write_text('')
    assert config.load(path).backup is None


def test_windows_task():
    xml = autostart.task_xml(r'C:\R&D\python.exe', r'C:\R&D\bath.toml', r'PC\me')
    task = ET.fromstring(xml.split('\n', 1)[1])
    space = '{http://schemas.microsoft.com/windows/2004/02/mit/task}'
    assert task.find(f'.//{space}Command').text == r'C:\R&D\python.exe'
    assert task.find(f'.//{space}Arguments').text == r'-m bathserver "C:\R&D\bath.toml"'
    assert task.find(f'.//{space}ExecutionTimeLimit').text == 'PT0S'


def test_linux_unit():
    unit = autostart.unit('/home/me/100%/python', '/home/me/my bath/bath.toml')
    assert 'ExecStart="/home/me/100%%/python" -m bathserver "/home/me/my bath/bath.toml"' in unit


# --- On GitHub's machines, because it changes the system ---


def _answers(port):
    try:
        with urlopen(f'http://127.0.0.1:{port}/api/server', timeout=2):
            return True
    except OSError:
        return False


def _wait(condition):
    end = time.monotonic() + 45
    while time.monotonic() < end:
        if condition():
            return True
        time.sleep(0.5)
    return False


def _what_happened(log):
    """For the message of a test that failed."""
    if sys.platform == 'win32':
        command = ['schtasks', '/query', '/tn', autostart.TASK, '/v', '/fo', 'list']
    else:
        command = ['systemctl', '--user', 'status', autostart.SERVICE]
    said = subprocess.run(command, capture_output=True, text=True, timeout=30).stdout
    return f'{said}\n{log.read_text(encoding="utf-8") if log.exists() else "no server.log"}'


@pytest.mark.skipif('TEST_AUTOSTART' not in os.environ, reason='changes the system')
def test_autostart(tmp_path):
    port = 8123
    folder = tmp_path / 'my bath'
    folder.mkdir()
    path = folder / 'bath.toml'
    path.write_text(f'esp32 = "http://127.0.0.1:9"\nport = {port}')

    def run(option):
        command = [sys.executable, '-m', 'bathserver', option, str(path)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=300)
        assert result.returncode == 0, result.stdout + result.stderr

    log = folder / 'data' / 'server.log'
    run('--install')
    try:
        assert _wait(lambda: _answers(port)), _what_happened(log)
        assert _wait(lambda: 'Collecting failed' in log.read_text(encoding='utf-8'))
        run('--install')  # for example after an update
        assert _wait(lambda: _answers(port)), _what_happened(log)
    finally:
        run('--uninstall')
    assert _wait(lambda: not _answers(port))
    text = log.read_text(encoding='utf-8')
    assert text.count('Collecting from') == 2 and 'error while' not in text, text
    db = sqlite3.connect(folder / 'data' / 'bath.db')
    assert db.execute('PRAGMA quick_check').fetchone() == ('ok',)
    db.close()
