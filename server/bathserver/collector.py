"""Fetches the log from the ESP32, and the watts from the smart plug, in the background."""

import logging
import threading
import time

from .device import Refused, plug_watts

PERIOD_S = 5
LONGEST_WAIT_S = 30
PLUG_PERIOD_S = 10
PLUG_ADDRESS_EVERY = 6  # readings of the plug between two questions for its address

say = logging.getLogger('bathserver')


class Collector:
    def __init__(self, device, store, clock=time.time):
        self._device = device
        self._store = store
        self._clock = clock
        self._failures = 0
        self.problem = ''  # empty while the ESP32 answers
        self.reached = True  # whether the ESP32 itself answered, also with something wrong
        self.last_answer = None  # seconds since 1970
        self.log, self.last = store.position()

    def collect(self):
        """Fetches everything new. Returns how long to wait before the next time, in seconds."""
        try:
            head, entries = self._device.log(self.last)
            if head['name'] != self.log:
                # Another log than the one we asked about, so it has its own numbers.
                name, last = self._store.position(head['name'])
                if last != self.last:
                    head, entries = self._device.log(last)
                if head['name'] != name:
                    raise ValueError('the log changed while it was being fetched')
                if self.log is not None:
                    say.warning('The ESP32 has another log now: %s', name)
            elif head['newest'] < self.last:
                raise ValueError(
                    f'the ESP32 has entries up to {head["newest"]}, but {self.last} is stored'
                )
            added = self._store.add(head, entries)
        except (OSError, ValueError, KeyError) as error:
            self._failures += 1
            if not self.problem:
                say.warning('Collecting failed, trying again: %s', error)
            self.problem = str(error) or type(error).__name__
            self.reached = isinstance(error, Refused) or not isinstance(error, OSError)
            return min(PERIOD_S * 2 ** (self._failures - 1), LONGEST_WAIT_S)
        if self.problem:
            say.info('The ESP32 answers again, %d new entries', added.new)
        self.log, self.last = head['name'], added.last
        self.problem, self._failures, self.last_answer = '', 0, self._clock()
        return PERIOD_S

    def state(self):
        return {
            'problem': self.problem,
            'last_answer': self.last_answer,
            'log': self.log,
            'last_entry': self.last,
        }


class PlugReader:
    """Nothing here stops a run or the log. Without an answer, the watts are just missing."""

    def __init__(self, device, store, clock=time.time, read=plug_watts):
        self._device = device
        self._store = store
        self._clock = clock
        self._read = read
        self._address = None
        self._turns = 0

    def collect(self):
        if self._turns % PLUG_ADDRESS_EVERY == 0:
            try:
                self._address = self._device.status().get('plug', {}).get('address')
            except (OSError, ValueError):
                pass  # the collector reports that; the plug may still answer
        self._turns += 1
        if self._address:
            try:
                self._store.add_plug(self._clock(), self._read(self._address))
            except (OSError, ValueError, KeyError, TypeError):
                pass
        return PLUG_PERIOD_S


class Live:
    """What the ESP32 says about this moment. It is only asked when someone
    has the page open, and for the alerts."""

    AGE_S = 1.5  # several open pages share an answer

    def __init__(self, device, clock=time.time):
        self._device = device
        self._clock = clock
        self._lock = threading.Lock()
        self._asked = None
        self._state = {'address': device.address, 'status': None, 'answered': None, 'problem': ''}

    def state(self):
        """The last answer, when it came, and why there is no newer one."""
        with self._lock:
            if self._asked is None or not 0 <= self._clock() - self._asked < self.AGE_S:
                try:
                    status = self._device.status()
                    answer = {'status': status, 'answered': self._clock(), 'problem': ''}
                    self._state = {**self._state, **answer}
                except (OSError, ValueError) as error:
                    self._state = {**self._state, 'problem': str(error) or type(error).__name__}
                self._asked = self._clock()
            return self._state

    def forget(self):
        """After a change, so the next answer is a new one."""
        with self._lock:
            self._asked = None


class Background:
    """Runs a `collect` again and again in its own thread."""

    def __init__(self, collect, name):
        self._collect = collect
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name=name, daemon=True)

    def _run(self):
        wait = 0
        while not self._stop.wait(wait):
            try:
                wait = self._collect()
            except Exception:  # such as a full disk; nothing may end the collecting
                say.exception('Unexpected problem, trying again')
                wait = LONGEST_WAIT_S

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()
        self._thread.join(timeout=5)
