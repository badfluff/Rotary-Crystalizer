"""Downloads the log from the ESP32's flash and writes it as a CSV file.

Usage: python tools/bath_log.py [host] [file.csv] [--follow]

With --follow it goes on, and adds new readings to the file every 10 seconds until you press Ctrl+C.

The log holds about the last 9 hours, also from before a restart. No browser or logger needs to have
been running. The download begins with a line of JSON about the runs and their controllers. The layout
of the entries after it is explained in lib/bathcore/src/bathcore/log_entry.hpp.
"""
import argparse
import csv
import json
import math
import struct
import sys
import time
from dataclasses import dataclass, field
from datetime import datetime
from urllib.request import urlopen

ENTRY_SIZE = 32
READING, START, CLOCK, OFFSETS, STATE, CHANGE = 1, 2, 3, 4, 8, 9
MODES = ('idle', 'running', 'manual', 'fault')
FAULTS = ('none', 'too_hot', 'not_warming', 'bad_controller', 'crashes')
HOLDS = ('none', 'by_hand', 'too_cold', 'reheating')
# esp_reset_reason() of the ESP32
REASONS = {1: 'power on, reset button or upload', 3: 'restarted by the firmware', 4: 'crash',
           5: 'watchdog', 6: 'watchdog', 7: 'watchdog', 9: 'supply voltage too low'}
MISSING = -32768
FOLLOW_S = 10

# The values of the controllers follow after these.
COLUMNS = ('number', 'timestamp', 'temperature', 'target', 'heating_power', 'T_tote', 'T_room',
           'relay_on', 'sensor_valid', 'control_mode', 'fault', 'restart', 'run')
DATA_TYPES = {'int8': 'b', 'int16': 'h', 'int32': 'i', 'float32': 'f'}


@dataclass
class Entry:
    number: int
    time: int  # since 1970 if clock_set, otherwise since the start of the board
    boot: int
    run: int
    type: int
    clock_set: bool
    values: dict = field(default_factory=dict)


def checksum(data):
    """CRC-16/CCITT of an entry, without the checksum in it."""
    crc = 0xFFFF
    for byte in data[:14] + data[16:]:
        crc ^= byte << 8
        for _ in range(8):
            crc = (crc << 1 ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    return crc


def decode(data):
    """One entry from its 32 bytes. ValueError if it is damaged."""
    number, seconds, boot, run, kind, flags, check = struct.unpack('<IIHHBBH', data[:16])
    if check != checksum(data):
        raise ValueError(f'Entry {number} is damaged')
    entry = Entry(number, seconds, boot, run, kind, bool(flags & 1))
    content = data[16:]
    if kind == READING:
        water, tote, room, target, duty = struct.unpack('<5h', content[:10])
        entry.values = {
            'temperature': celsius(water), 'T_tote': celsius(tote), 'T_room': celsius(room),
            'target': target / 256, 'heating_power': duty / 10000,
            'controller_data': content[10:],
            'relay_on': flags >> 1 & 1, 'control_mode': name(MODES, flags >> 2 & 7),
            'fault': name(FAULTS, flags >> 5 & 7),
        }
    elif kind == START:
        reason, ran_for, lowest_memory, last_seen = struct.unpack('<4I', content)
        entry.values = {'reason': REASONS.get(reason, 'unknown reason'), 'ran_for': ran_for,
                        'lowest_memory': lowest_memory, 'last_seen': last_seen}
    elif kind == CLOCK:
        entry.values = {'uptime': struct.unpack('<I', content[:4])[0]}
    elif kind == OFFSETS:
        entry.values = dict(zip(('water', 'tote', 'room'),
                                (v / 256 for v in struct.unpack('<3h', content[:6]))))
    elif kind == STATE:
        recipe, duty, running, fault, hold, cooling, held = struct.unpack('<IfBBBBf', content)
        entry.values = {'recipe_s': recipe, 'duty': duty, 'running': running,
                        'fault': name(FAULTS, fault), 'hold': name(HOLDS, hold),
                        'cooling': cooling, 'held_C': held}
    elif kind == CHANGE:
        entry.values = dict(zip(('before', 'after', 'setting'), struct.unpack('<ffB', content[:9])))
    return entry


def celsius(value):
    return math.nan if value == MISSING else value / 256


def name(names, index):
    return names[index] if index < len(names) else str(index)


def decode_all(data):
    if len(data) % ENTRY_SIZE:
        raise ValueError('The download is incomplete')
    return [decode(data[i:i + ENTRY_SIZE]) for i in range(0, len(data), ENTRY_SIZE)]


def decode_controller_data(data, fields):
    """The values in the 6 bytes, as the controller's table divides them. None: no number."""
    values, at = {}, 0
    for f in fields:
        kind = DATA_TYPES[f['type']]
        size = struct.calcsize(kind)
        value, = struct.unpack('<' + kind, data[at:at + size])
        at += size
        missing = math.isnan(value) if kind == 'f' else value == -(1 << 8 * size - 1)
        values[f['name']] = None if missing else value / f['scale']
    return values


class Converter:
    """Turns entries into CSV rows. It remembers what later entries need, so call it in order."""

    def __init__(self, head):
        self.started = {}  # restart count -> when the board started, in seconds since 1970
        self.water = math.nan
        self.runs = {}
        self.tables = {}
        self.learn(head)
        # Fixed from the start, because a CSV file has only one header.
        self.data_columns = list(dict.fromkeys(
            f['name'] for c in head['controllers'] for f in c['controller_data']))
        self.columns = [*COLUMNS, *self.data_columns]

    def learn(self, head):
        """Call with the head of each download, before its entries."""
        self.runs.update((r['number'], r) for r in head['runs'])
        self.tables = {(c['name'], c['layout']): c['controller_data'] for c in head['controllers']}

    def controller_data(self, entry):
        """Empty if the run isn't known, or if the firmware's table has changed since."""
        run = self.runs.get(entry.run)
        fields = run and self.tables.get((run['controller'], run['layout']))
        return decode_controller_data(entry.values['controller_data'], fields or [])

    def set_times(self, entries):
        """Gives entries from before the clock was set their real time, where that is possible."""
        for e in entries:
            if e.type == CLOCK:
                self.started[e.boot] = e.time - e.values['uptime']
        for e in entries:
            if not e.clock_set and e.boot in self.started:
                e.time += self.started[e.boot]
                e.clock_set = True

    def rows(self, entries):
        """The readings as rows. The water temperature repeats if the probe didn't answer."""
        self.set_times(entries)
        for e in entries:
            if e.type != READING:
                continue
            valid = not math.isnan(e.values['temperature'])
            self.water = e.values['temperature'] if valid else self.water
            row = {**e.values, 'number': e.number, 'temperature': self.water,
                   'sensor_valid': int(valid), 'restart': e.boot, 'run': e.run,
                   'timestamp': datetime.fromtimestamp(e.time).isoformat() if e.clock_set else ''}
            data = self.controller_data(e)
            yield [*('' if isinstance(row[c], float) and math.isnan(row[c]) else row[c]
                     for c in COLUMNS), *(data.get(c) for c in self.data_columns)]


def download(host, after=0):
    """What the log says about itself and its runs, and its entries after that number."""
    with urlopen(f'{host}/api/log?after={after}', timeout=30) as response:
        return split(response.read())


def split(answer):
    head, newline, entries = answer.partition(b'\n')
    if not newline:
        raise ValueError('The download is incomplete')
    return json.loads(head), decode_all(entries)


def describe(run):
    """A run as its record says, with the settings it has now."""
    print(f'Run {run["number"]} with {run["controller"]}')
    for name, value in run['settings'].items():
        print(f'    {name} = {value:.6g}')
    for p in run['pieces']:
        print(f'    from {p["start_s"] / 3600:.6g} h: {p["T_C"]:.6g} °C, {p["rate_C_per_h"]:+.6g} °C/h')


def report(entries, previous, runs, described):
    """Prints the restarts and runs, and how many numbers are missing since the previous entry.

    `described` is the set of runs that were printed before.
    """
    for e in entries:
        if previous and e.number != previous + 1:
            print(f'{e.number - previous - 1} entries before number {e.number} are missing')
        previous = e.number
        if e.type == START:
            when = f'{datetime.fromtimestamp(e.time):%Y-%m-%d %H:%M:%S}' if e.clock_set else 'time unknown'
            print(f'Start {e.boot}, {when}: {e.values["reason"]}')
        if e.run and e.run not in described:
            described.add(e.run)
            if e.run in runs:
                describe(runs[e.run])
            else:
                print(f'Run {e.run}: the ESP32 no longer knows its controller and recipe')
        if e.type == CHANGE:
            v = e.values
            settings = list(runs[e.run]['settings']) if e.run in runs else []
            known = v['setting'] < len(settings)
            label = settings[v['setting']] if known else f'setting {v["setting"] + 1}'
            print(f'Run {e.run}: {label} changed from {v["before"]:.6g} to {v["after"]:.6g}')
    return previous


def follow(host, log_name, last, converter, described, writer, file):
    """Adds new readings to the file until Ctrl+C."""
    print('Adding new readings. Press Ctrl+C to stop.')
    connected = True
    while True:
        time.sleep(FOLLOW_S)
        try:
            head, entries = download(host, last)
        except (OSError, ValueError) as error:
            if connected:
                print(f'No answer, trying again: {error}')
            connected = False
            continue
        if head['name'] != log_name:
            print('The ESP32 was erased and started a new log. Start this program again.')
            return
        if not connected:
            print('Connected again')
        connected = True
        converter.learn(head)
        writer.writerows(converter.rows(entries))
        file.flush()
        last = report(entries, last, converter.runs, described)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('host', nargs='?', default='http://bath.local')
    parser.add_argument('file', nargs='?', help='default: bath_<date and time>.csv')
    parser.add_argument('--follow', action='store_true', help='go on until Ctrl+C')
    args = parser.parse_args()
    host = (args.host if '://' in args.host else f'http://{args.host}').rstrip('/')
    path = args.file or f'{datetime.now():bath_%Y-%m-%d_%H-%M-%S.csv}'

    try:
        head, entries = download(host)
    except (OSError, ValueError) as error:
        sys.exit(f'Could not download the log: {error}')
    converter = Converter(head)
    described = set()
    with open(path, 'w', newline='') as file:
        writer = csv.writer(file)
        writer.writerow(converter.columns)
        writer.writerows(converter.rows(entries))
        file.flush()
        last = report(entries, 0, converter.runs, described)
        print(f'{sum(e.type == READING for e in entries)} '
              f'readings of log {head["name"]} saved in {path}')
        if args.follow:
            try:
                follow(host, head['name'], last, converter, described, writer, file)
            except KeyboardInterrupt:
                print('\nStopped')


if __name__ == '__main__':
    main()
