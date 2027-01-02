import pytest
from fake_esp32 import FakeEsp32

from bathserver.collector import Collector
from bathserver.store import Store


@pytest.fixture
def esp():
    return FakeEsp32()


@pytest.fixture
def store(tmp_path):
    return Store(tmp_path / 'data' / 'bath.db')


@pytest.fixture
def collector(esp, store):
    return Collector(esp, store)
