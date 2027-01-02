import sqlite3

import pytest

from bathserver import store as store_module
from bathserver.alerts import Sender, Watch
from bathserver.collector import Collector, Live
from bathserver.store import Store

RECIPE = {'segments': [{'kind': 'step', 'to_C': 45, 'duration_h': 1}]}


class Phone:
    def __init__(self):
        self.messages, self.online = [], True

    def post(self, message):
        if not self.online:
            raise OSError('no answer from ntfy.sh')
        self.messages.append(message)

    @property
    def titles(self):
        return [m['title'] for m in self.messages]


class Server:
    """Everything that runs in the background, on the clock of the fake ESP32."""

    def __init__(self, esp, store, phone, channel='my-channel'):
        self.esp, self.phone, self.asleep = esp, phone, False
        clock = lambda: esp.now  # noqa: E731
        self.collector = Collector(esp, store, clock)
        self.sender = Sender(store, channel, clock, phone.post)
        self.watch = Watch(store, self.collector, Live(esp, clock), clock)

    def run(self, minutes):
        for _ in range(int(minutes * 6)):
            self.esp.advance(10)
            self.collector.collect()
            self.watch.collect()
            self.sender.collect()


@pytest.fixture
def phone():
    return Phone()


@pytest.fixture
def server(esp, store, phone):
    return Server(esp, store, phone)


def test_silent_esp32(esp, store, phone, server):
    esp.start_run()
    server.run(1)
    esp.away = True
    server.run(4.5)
    assert phone.messages == []
    server.run(20)
    (message,) = phone.messages
    assert message['title'] == "The ESP32 doesn't answer"
    assert 'Run 1 was going on' in message['message']
    assert message['priority'] == 5 and message['topic'] == 'my-channel'
    # Not again after a restart of the server.
    server = Server(esp, store, phone)
    server.run(20)
    assert len(phone.messages) == 1
    esp.away = False
    server.run(5)
    assert phone.titles[1:] == ['The log is collected again']
    assert '45 minutes' in phone.messages[1]['message']
    # The next time is a new one.
    esp.away = True
    server.run(10)
    assert len(phone.messages) == 3


def test_without_a_run_it_is_not_urgent(esp, phone, server):
    server.run(1)
    esp.away = True
    server.run(6)
    assert phone.messages[0]['priority'] == 3


def test_esp32_that_never_answered(esp, phone, server):
    esp.away = True
    server.run(4)
    assert phone.messages == []
    server.run(2)
    assert len(phone.messages) == 1


def test_the_computer_was_asleep(esp, phone, server):
    server.run(1)
    esp.advance(3 * 3600)
    esp.away = True  # the Wi-Fi needs a moment after waking up
    server.run(2)
    esp.away = False
    server.run(10)
    assert phone.messages == []


def test_something_wrong_with_the_log(esp, store, phone, server):
    server.run(10)
    esp.newest = 3  # as if an older copy of the flash had been restored
    server.run(6)
    assert phone.titles == ["The log isn't being collected"]


def test_end_of_a_recipe(esp, store, phone, server):
    store.expect_run(esp.now, 'First alum', {})
    esp.start_run(run=RECIPE)
    server.run(59)
    assert phone.messages == []
    server.run(3)
    assert phone.titles == ['The recipe is finished']
    assert phone.messages[0]['message'].startswith('Run 1 (First alum) has')
    assert '45.0 °C' in phone.messages[0]['message']
    Server(esp, store, phone).run(5)
    assert len(phone.messages) == 1
    esp.stop_run()
    esp.start_run(run=RECIPE)
    server.run(63)
    assert len(phone.messages) == 2


def test_a_constant_run_has_no_end(esp, phone, server):
    esp.start_run(run={'target': 40})
    server.run(90)
    assert phone.messages == []


def test_lost_readings(esp, phone, server):
    esp.capacity = 200
    esp.advance(500)
    server.run(1)  # what was lost before the first contact is no news
    assert phone.messages == []
    esp.advance(1000)
    server.run(3)
    assert phone.titles == ['Readings were lost']
    assert 'between' in phone.messages[0]['message']


def test_without_internet_they_wait(esp, phone, server):
    server.run(1)
    phone.online, esp.away = False, True
    server.run(12)
    esp.away = False
    server.run(1)
    assert server.sender.state() == {'configured': True, 'problem': 'no answer from ntfy.sh'}
    phone.online = True
    server.run(1)
    assert phone.titles == ["The ESP32 doesn't answer", 'The log is collected again']
    assert 'This was 8 minutes ago' in phone.messages[0]['message']
    assert server.sender.problem == ''


def test_old_ones_are_not_sent(esp, store, phone):
    store.add_alert('lost', '1', esp.now - 25 * 3600, 'Old', '')
    Sender(store, 'c', lambda: esp.now, phone.post).collect()
    assert phone.messages == []


def test_without_a_channel(esp, store, phone):
    server = Server(esp, store, phone, channel='')
    esp.away = True
    server.run(10)
    assert phone.messages == []
    assert store.alerts(20)[0]['sent'] is None  # still in the list
    assert 'ntfy_channel' in server.sender.test()


def test_losses_from_before_the_upgrade(tmp_path, monkeypatch):
    path = tmp_path / 'bath.db'
    with monkeypatch.context() as patch:
        patch.setattr(store_module, 'VERSION', 2)
        Store(path)
    db = sqlite3.connect(path)
    db.execute("INSERT INTO logs (name) VALUES ('a')")
    db.execute('INSERT INTO gaps VALUES (1, 5, 9, 1)')
    db.commit()
    db.close()
    assert Store(path).untold_losses() == []
