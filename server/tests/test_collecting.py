import sqlite3
import threading

import pytest
from fake_esp32 import BANG_BANG, NOW, FakeEsp32, serve

from bathserver import log_format as lf
from bathserver.collector import Background, Collector, PlugReader
from bathserver.device import Device, plug_watts
from bathserver.store import Store

HOUR = 3600


def query(store, text):
    db = sqlite3.connect(store.path)
    try:
        return db.execute(text).fetchall()
    finally:
        db.close()


def numbers(store):
    return [n for (n,) in query(store, 'SELECT number FROM entries ORDER BY log, number')]


def gaps(store):
    return query(store, 'SELECT first, last, lost FROM gaps ORDER BY first')


def test_everything_arrives_once(esp, store, collector):
    for _ in range(5):
        esp.advance(7)
        assert collector.collect() == 5
    collector.collect()  # nothing new
    assert numbers(store) == list(range(1, 37))
    assert esp.asked == [0, 8, 15, 22, 29, 36]
    assert collector.last == 36 and collector.problem == ''


@pytest.mark.parametrize('hours', [9, 60])
def test_server_off_without_a_gap(esp, store, collector, hours):
    esp.start_run()
    esp.advance(10)
    collector.collect()
    esp.advance(hours * HOUR)
    Collector(esp, store).collect()  # the server starts again
    assert numbers(store) == list(range(1, esp.newest + 1))
    assert gaps(store) == []
    assert store.runs()[0]['lost_readings'] == 0


def test_server_off_for_too_long(store):
    esp = FakeEsp32(capacity=100)
    collector = Collector(esp, store)
    esp.start_run()
    esp.advance(49)
    collector.collect()
    esp.advance(130)
    collector.collect()
    assert gaps(store) == [(51, 80, 1)]
    assert store.runs()[0]['lost_readings'] == 30


def test_a_number_that_a_power_cut_left_unused_is_not_a_lost_reading(esp, store, collector):
    esp.start_run()
    esp.advance(5)
    esp.restart()
    esp.advance(5)
    collector.collect()
    assert gaps(store) == [(7, 7, 0)]
    assert store.runs()[0]['lost_readings'] == 0


def test_waits_longer_each_time_and_recovers(esp, store, collector):
    esp.away = True
    assert [collector.collect() for _ in range(5)] == [5, 10, 20, 30, 30]
    assert collector.problem == 'away'
    esp.away = False
    esp.advance(3)
    assert collector.collect() == 5
    assert collector.problem == '' and len(numbers(store)) == 4


def test_a_damaged_or_cut_off_answer_stores_nothing(esp, store, collector):
    esp.advance(10)
    whole = esp.answer(0)
    broken = bytearray(whole)
    broken[-5] ^= 1
    for answer in (whole[:-7], whole[:20], bytes(broken)):
        esp.log = lambda after, answer=answer: lf.split(answer)
        collector.collect()
        assert collector.problem and numbers(store) == []
    del esp.log
    collector.collect()
    assert len(numbers(store)) == 11


def test_a_failure_while_storing_leaves_nothing_behind(esp, store):
    esp.start_run()
    esp.advance(5)
    head, entries = esp.log(0)
    entries[-1].raw = None  # the database refuses this one
    with pytest.raises(sqlite3.IntegrityError):
        store.add(head, entries)
    assert numbers(store) == [] and store.runs() == [] and store.position() == (None, 0)


def test_answers_may_overlap(esp, store):
    esp.advance(5)
    store.add(*esp.log(0))
    esp.advance(5)
    assert store.add(*esp.log(0)).new == 5
    assert numbers(store) == list(range(1, 12))


def test_a_new_log_is_kept_apart(esp, store, collector):
    esp.start_run()
    esp.advance(20)
    collector.collect()
    esp.erase('cd34')
    esp.start_run()
    esp.advance(50)  # more than before, so asking "after 21" would miss the first ones
    collector.collect()
    assert numbers(store) == [*range(1, 22), *range(1, 51)]
    assert gaps(store) == []
    assert [r['number'] for r in store.runs()] == [1, 1]
    assert Collector(esp, store).log == 'cd34'


def test_going_back_to_an_earlier_log(store):
    """Two boards used in turn."""
    first, second = FakeEsp32(), FakeEsp32()
    second.name = 'cd34'
    collector = Collector(first, store)
    for esp in (first, second, first, second):
        esp.advance(10)
        collector._device = esp
        collector.collect()
        assert collector.problem == ''
    assert numbers(store) == [*range(1, 22), *range(1, 22)]


def test_run_numbers_that_start_again(esp, store, collector):
    esp.start_run()
    esp.advance(5)
    collector.collect()
    esp.start_run(forget_numbers=True)
    esp.advance(7)
    collector.collect()
    new, old = store.runs()
    assert (old['number'], new['number']) == (1, 1)
    assert old['end'] - old['start'] == 4 and new['end'] - new['start'] == 6


def test_a_run_that_the_esp32_has_forgotten(esp, store, collector):
    for _ in range(9):
        esp.start_run()
        esp.advance(3)
    collector.collect()
    runs = store.runs()
    assert len(runs) == 9
    forgotten = next(r for r in runs if r['number'] == 1)
    assert forgotten['controller'] is None and forgotten['end'] - forgotten['start'] == 2


@pytest.mark.parametrize('between', [True, False])
def test_times_from_before_the_clock_was_set(esp, store, collector, between):
    """Also if the server had collected the entries before the time was known."""
    esp.restart(off_s=100)
    esp.advance(20)
    if between:
        collector.collect()
        assert query(store, 'SELECT count(*) FROM entries WHERE time IS NULL') == [(21,)]
    esp.set_clock()
    esp.advance(5)
    collector.collect()
    times = [t for (t,) in query(store, 'SELECT time FROM entries WHERE type = 1 ORDER BY number')]
    assert times == list(range(NOW + 101, NOW + 126))


def test_a_changed_table_keeps_old_runs_readable(esp, store, collector):
    esp.start_run()
    esp.advance(3)
    collector.collect()
    esp.stop_run()
    esp.controllers = [{**esp.controllers[0], 'layout': 7, 'controller_data': []}, BANG_BANG]
    esp.advance(3)
    collector.collect()
    (run,) = store.runs()
    assert [f['name'] for f in store.tables({run['id']})[run['id']]] == [
        'p_term',
        'i_term',
        'd_term',
    ]


def test_settings_are_those_of_now(esp, store, collector):
    esp.start_run()
    esp.advance(3)
    collector.collect()
    esp.change('Kp', 0.2)
    collector.collect()
    assert store.runs()[0]['settings']['Kp'] == 0.2
    change = [e for e, _ in store.entries_of_run(store.runs()[0]['id']) if e.type == lf.CHANGE]
    assert [round(e.values[k], 6) for e in change for k in ('before', 'after')] == [0.1, 0.2]


def test_a_database_from_a_newer_server_is_left_alone(store):
    db = sqlite3.connect(store.path)
    db.execute('PRAGMA user_version = 99')
    db.close()
    with pytest.raises(ValueError, match='newer'):
        Store(store.path)


def test_the_plug_is_read_without_the_esp32(esp, store):
    clock = iter(range(1000, 2000, 10))
    esp.plug_address = '192.168.1.50'
    answers = iter([60.5, OSError('away'), 61.5])

    def read(address):
        answer = next(answers)
        if isinstance(answer, OSError):
            raise answer
        return answer

    reader = PlugReader(esp, store, clock=lambda: next(clock), read=read)
    reader.collect()
    esp.away = True
    reader.collect()
    reader.collect()
    assert list(store.plug_between(0, 5000)) == [(1000, 60.5), (1020, 61.5)]


def test_over_the_network(esp, store):
    server = serve(esp, 0)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    address = f'127.0.0.1:{server.server_port}'
    try:
        esp.advance(1000)
        stored = threading.Event()
        collector = Collector(Device(f'http://{address}'), store)

        def collect():
            wait = collector.collect()
            stored.set()
            return wait

        task = Background(collect, 'collector')
        task.start()
        assert stored.wait(10)
        task.stop()
        assert len(numbers(store)) == 1001
        assert plug_watts(address) == 60
        with pytest.raises(OSError, match='refused: '):
            Device(f'http://{address}/wrong').status()
    finally:
        server.shutdown()
        server.server_close()
    assert collector.collect() == 5 and 'no connection' in collector.problem


def test_the_background_survives_surprises(monkeypatch):
    calls, done = [], threading.Event()

    def collect():
        calls.append(1)
        if len(calls) == 1:
            raise RuntimeError('surprise')
        done.set()
        return 30

    task = Background(collect, 'test')
    monkeypatch.setattr('bathserver.collector.LONGEST_WAIT_S', 0)
    try:
        task.start()
        assert done.wait(10)
    finally:
        task.stop()
