"""Downloads the log from the ESP32's flash and writes it as a CSV file.

Usage: python tools/bath_log.py [host] [file.csv] [--follow]

With --follow it goes on, and adds new readings to the file every 10 seconds until you press Ctrl+C.

The log holds about the last 11 hours, also from before a restart. No browser or logger needs to have
been running. The layout of an entry is explained in lib/bathcore/src/bathcore/log_entry.hpp.
"""
import argparse
import csv
import math
import struct
import sys
import time
from dataclasses import dataclass, field
from datetime import datetime
from urllib.request import urlopen

ENTRY_SIZE = 32
READING, START, CLOCK, OFFSETS, RUN, SETTING, PIECE, STATE = range(1, 9)
MODES = ('idle', 'running', 'manual', 'fault')
FAULTS = ('none', 'too_hot', 'not_warming', 'bad_controller', 'crashes')
HOLDS = ('none', 'by_hand', 'too_cold', 'reheating')
# esp_reset_reason() of the ESP32
REASONS = {1: 'power on, reset button or upload', 3: 'restarted by the firmware', 4: 'crash',
           5: 'watchdog', 6: 'watchdog', 7: 'watchdog', 9: 'supply voltage too low'}
MISSING = -32768
FOLLOW_S = 10

COLUMNS = ('number', 'timestamp', 'temperature', 'target', 'heating_power', 'pterm', 'iterm',
           'dterm', 'T_tote', 'T_room', 'relay_on', 'sensor_valid', 'control_mode', 'fault',
           'restart', 'run')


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
        water, tote, room, target, duty, *terms = struct.unpack('<8h', content)
        entry.values = {
            'temperature': celsius(water), 'T_tote': celsius(tote), 'T_room': celsius(room),
            'target': target / 256, 'heating_power': duty / 10000,
            'pterm': terms[0] / 1000, 'iterm': terms[1] / 1000, 'dterm': terms[2] / 1000,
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
    elif kind == RUN:
        entry.values = {'controller': text(content)}
    elif kind == SETTING:
        entry.values = {'name': text(content[4:]), 'value': struct.unpack('<f', content[:4])[0]}
    elif kind == PIECE:
        entry.values = dict(zip(('index', 'count', 'T_C', 'rate_C_per_h', 'start_s'),
                                struct.unpack('<HHffI', content)))
    elif kind == STATE:
        recipe, duty, running, fault, hold, cooling, held = struct.unpack('<IfBBBBf', content)
        entry.values = {'recipe_s': recipe, 'duty': duty, 'running': running,
                        'fault': name(FAULTS, fault), 'hold': name(HOLDS, hold),
                        'cooling': cooling, 'held_C': held}
    return entry


def celsius(value):
    return math.nan if value == MISSING else value / 256


def text(data):
    return data.rstrip(b'\0').decode('utf-8', errors='replace')


def name(names, index):
    return names[index] if index < len(names) else str(index)


def decode_all(data):
    if len(data) % ENTRY_SIZE:
        raise ValueError('The download is incomplete')
    return [decode(data[i:i + ENTRY_SIZE]) for i in range(0, len(data), ENTRY_SIZE)]


class Converter:
    """Turns entries into CSV rows. It remembers what later entries need, so call it in order."""

    def __init__(self):
        self.started = {}  # restart count -> when the board started, in seconds since 1970
        self.water = math.nan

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
            yield ['' if isinstance(row[c], float) and math.isnan(row[c]) else row[c]
                   for c in COLUMNS]


def download(host, after=0):
    """The log's name and its entries after that number."""
    with urlopen(f'{host}/api/log?after={after}', timeout=30) as response:
        return response.headers['X-Log-Name'], decode_all(response.read())


def report(entries, previous):
    """Prints the restarts and runs, and how many numbers are missing since the previous entry."""
    for e in entries:
        if previous and e.number != previous + 1:
            print(f'{e.number - previous - 1} entries before number {e.number} are missing')
        previous = e.number
        if e.type == START:
            when = f'{datetime.fromtimestamp(e.time):%Y-%m-%d %H:%M:%S}' if e.clock_set else 'time unknown'
            print(f'Start {e.boot}, {when}: {e.values["reason"]}')
        elif e.type == RUN:
            print(f'Run {e.run} with {e.values["controller"]}')
        elif e.type == SETTING:
            print(f'    {e.values["name"]} = {e.values["value"]:.6g}')
        elif e.type == PIECE:
            v = e.values
            print(f'    from {v["start_s"] / 3600:.6g} h: {v["T_C"]:.6g} °C, {v["rate_C_per_h"]:+.6g} °C/h')
    return previous


def follow(host, log_name, last, converter, writer, file):
    """Adds new readings to the file until Ctrl+C."""
    print('Adding new readings. Press Ctrl+C to stop.')
    connected = True
    while True:
        time.sleep(FOLLOW_S)
        try:
            new_name, entries = download(host, last)
        except (OSError, ValueError) as error:
            if connected:
                print(f'No answer, trying again: {error}')
            connected = False
            continue
        if new_name != log_name:
            print('The ESP32 was erased and started a new log. Start this program again.')
            return
        if not connected:
            print('Connected again')
        connected = True
        writer.writerows(converter.rows(entries))
        file.flush()
        last = report(entries, last)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('host', nargs='?', default='http://bath.local')
    parser.add_argument('file', nargs='?', help='default: bath_<date and time>.csv')
    parser.add_argument('--follow', action='store_true', help='go on until Ctrl+C')
    args = parser.parse_args()
    host = (args.host if '://' in args.host else f'http://{args.host}').rstrip('/')
    path = args.file or f'{datetime.now():bath_%Y-%m-%d_%H-%M-%S.csv}'

    try:
        log_name, entries = download(host)
    except (OSError, ValueError) as error:
        sys.exit(f'Could not download the log: {error}')
    converter = Converter()
    with open(path, 'w', newline='') as file:
        writer = csv.writer(file)
        writer.writerow(COLUMNS)
        writer.writerows(converter.rows(entries))
        file.flush()
        last = report(entries, 0)
        print(f'{sum(e.type == READING for e in entries)} readings of log {log_name} saved in {path}')
        if args.follow:
            try:
                follow(host, log_name, last, converter, writer, file)
            except KeyboardInterrupt:
                print('\nStopped')


if __name__ == '__main__':
    main()
