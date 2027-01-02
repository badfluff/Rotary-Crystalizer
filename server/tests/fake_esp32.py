"""Pretends to be the ESP32 and its smart plug, so the server can be tried without the hardware.

    uv run python tests/fake_esp32.py [--speed 60]

Then write esp32 = "http://localhost:8001" in bath.toml, and use another data folder than usual.
The numbers look plausible but are not a simulation.
"""

import argparse
import json
import math
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from bathserver import log_format as lf

PID = {
    'name': 'firmware_pid',
    'layout': 22681,
    'controller_data': [
        {'name': n, 'type': 'int16', 'scale': 1000} for n in ('p_term', 'i_term', 'd_term')
    ],
}
BANG_BANG = {'name': 'bang_bang', 'layout': 0, 'controller_data': []}
NOW = 1_798_500_000


def entry(number, time, kind, clock_set, content=b'', boot=1, run=0):
    flags = int(clock_set)
    if kind == lf.READING:
        flags |= (1 if run else 0) << 2  # mode: running or idle
    head = struct.pack('<IIHHBB', number, int(time), boot, run, kind, flags)
    content = content.ljust(16, b'\0')
    return head + struct.pack('<H', lf.checksum(head + b'\0\0' + content)) + content


class FakeEsp32:
    """Its time only moves with advance(). `capacity`: how many entries the log holds."""

    address = 'http://fake'

    def __init__(self, capacity=32768, now=NOW, clock_set=True):
        self.capacity = capacity
        self.now = now
        self.controllers = [PID, BANG_BANG]
        self.boot = 1
        self.plug_address = None
        self.plug_watts = 60.0
        self.asked = []  # what `after` was in each request
        self.away = False
        self.water, self.power = 21.0, 0.0
        self.erase('ab12')
        self._start(clock_set)

    def erase(self, name):
        """A new log, whose numbers start again at 1."""
        self.name, self.entries, self.newest = name, {}, 0
        self.runs, self.run, self.last_run = {}, None, 0
        self.recipe_s, self.held, self.hold_kind = 0, None, 'none'
        self._collected = self.now
        self._skipped = 0

    def _start(self, clock_set):
        self.started, self.clock_set = self.now, clock_set
        self._log(lf.START, struct.pack('<4I', 1, 0, 200_000, 0))

    def restart(self, off_s=10, clock_set=False):
        """A power cut. It leaves one number unused, as on the real board."""
        self.now += off_s
        self.boot += 1
        self.newest += 1
        self._start(clock_set)

    def set_clock(self):
        self.clock_set = True
        self._log(lf.CLOCK, struct.pack('<I', int(self.now - self.started)))

    def start_run(self, controller='firmware_pid', forget_numbers=False):
        self.last_run = 1 if forget_numbers else self.last_run + 1
        layout = next(c['layout'] for c in self.controllers if c['name'] == controller)
        self.run = self.last_run
        self.recipe_s, self.held, self.hold_kind = 0, None, 'none'
        self.runs[self.run] = {
            'number': self.run,
            'start_time': int(self.now) if self.clock_set else 0,
            'controller': controller,
            'layout': layout,
            'hold_below_C': 0.5,
            'settings': {'Kp': 0.1, 'Ki': 0.0001} if controller == 'firmware_pid' else {},
            'pieces': [
                {'start_s': 0, 'T_C': 55, 'rate_C_per_h': 0},
                {'start_s': 14400, 'T_C': 55, 'rate_C_per_h': -0.3},
            ],
        }
        self.runs = dict(sorted(self.runs.items())[-8:])

    def stop_run(self):
        self.run = None

    def change_kp(self, value):
        settings = self.runs[self.run]['settings']
        self._log(lf.CHANGE, struct.pack('<ffB', settings['Kp'], value, 0))
        settings['Kp'] = value

    def advance(self, seconds):
        for _ in range(int(seconds)):
            self.now += 1
            if self.run and self.held is None:
                self.recipe_s += 1
            self._skipped += 1
            # See log_pace.hpp: every 10th reading after 3 hours that nobody asked.
            if self.now - self._collected < 3 * 3600 or self._skipped == 10:
                self._skipped = 0
                self._reading()

    def target(self):
        if not self.run:
            return 0
        if self.held is not None:
            return self.held
        return max(55 - 0.3 * max(self.recipe_s / 3600 - 4, 0), 25)

    def hold(self, kind):
        """Changes the hold: 'by_hand', 'too_cold', 'reheating' or 'none'."""
        self.held = None if kind == 'none' else self.target()
        self.hold_kind = kind
        content = struct.pack(
            '<IfBBBBf', self.recipe_s, 0.3, 1, 0, lf.HOLDS.index(kind), 1, self.held or 0
        )
        self._log(lf.STATE, content)

    def _reading(self):
        aim = self.target() + 0.1 * math.sin(self.now / 300) if self.run else 21
        self.water += max(-0.002, min(0.03, (aim - self.water) / 300))
        self.power = max(0, min(1, (self.target() - self.water) * 0.5 + 0.2)) if self.run else 0
        values = (self.water, 21 + (self.water - 21) / 8, 21, self.target())
        temperatures = (round(v * 256) for v in values)
        controller_data = (300, -20, lf.MISSING)
        self._log(
            lf.READING,
            struct.pack('<8h', *temperatures, round(self.power * 10000), *controller_data),
        )

    def _log(self, kind, content):
        self.newest += 1
        run = 0 if kind == lf.START else self.run or 0
        when = self.now if self.clock_set else self.now - self.started
        self.entries[self.newest] = entry(
            self.newest, when, kind, self.clock_set, content, self.boot, run
        )
        self.entries.pop(self.newest - self.capacity, None)

    @property
    def oldest(self):
        return max(1, self.newest - self.capacity + 1)

    # --- What the server asks ---

    def answer(self, after):
        """The bytes of GET /api/log."""
        self.asked.append(after)
        self._collected = self.now
        head = {
            'name': self.name,
            'oldest': self.oldest,
            'newest': self.newest,
            'controllers': self.controllers,
            'runs': list(self.runs.values()),
        }
        wanted = (self.entries[n] for n in range(max(after + 1, self.oldest), self.newest + 1)
                  if n in self.entries)  # fmt: skip
        return json.dumps(head).encode() + b'\n' + b''.join(wanted)

    def log(self, after):
        """In place of bathserver.device.Device.log, without a network."""
        if self.away:
            raise OSError('away')
        return lf.split(self.answer(after))

    def status(self):
        if self.away:
            raise OSError('away')
        status = {
            'temperature': round(self.water, 4),
            'target': round(self.target(), 4),
            'heating_power': round(self.power, 4),
            'T_tote': round(21 + (self.water - 21) / 8, 4),
            'T_room': 21,
            'relay_on': self.power > 0.5,
            'sensor_valid': True,
            'control_mode': 'running' if self.run else 'idle',
            'fault': 'none',
            'manual_left_s': 0,
            'terms': {},
        }
        if self.run:
            status['terms'] = {'p_term': 0.3, 'i_term': -0.02, 'd_term': None}
            status['run'] = {
                'number': self.run,
                'controller': self.runs[self.run]['controller'],
                'time_s': self.recipe_s,
                'hold': self.hold_kind,
                'recipe_C': round(self.target(), 4),
                'waiting_for_clock': False,
                'end_s': 4 * 3600 + 100 * 3600,
            }
        if self.plug_address:
            watts = {'watts': self.plug_watts, 'powered': True, 'since_answer_s': 20}
            status['plug'] = {'address': self.plug_address, **watts, 'problem': ''}
        return status


def serve(fake, port, lock=None):
    """A web server for the fake. Port 0 takes a free one. Call serve_forever() on it."""
    lock = lock or threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            url = urlparse(self.path)
            with lock:
                if url.path == '/api/log':
                    body = fake.answer(int(parse_qs(url.query).get('after', ['0'])[0]))
                elif url.path == '/api/status':
                    body = json.dumps(fake.status()).encode()
                elif url.path == '/rpc/Switch.GetStatus':
                    body = json.dumps({'output': True, 'apower': fake.plug_watts}).encode()
                else:
                    self.send_error(404)
                    return
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_):
            pass

    return ThreadingHTTPServer(('127.0.0.1', port), Handler)


def main():
    parser = argparse.ArgumentParser(description='A fake ESP32 at http://localhost:8001.')
    parser.add_argument('--speed', type=int, default=1, help='simulated seconds per second')
    args = parser.parse_args()
    fake, lock = FakeEsp32(now=int(time.time())), threading.Lock()
    fake.plug_address = '127.0.0.1:8001'
    fake.start_run()
    threading.Thread(target=serve(fake, 8001, lock).serve_forever, daemon=True).start()
    print('The fake ESP32 is at http://localhost:8001. Press Ctrl+C to stop.')
    try:
        while True:
            time.sleep(1)
            with lock:
                fake.advance(args.speed)
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
