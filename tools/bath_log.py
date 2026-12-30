"""Downloads the log from the ESP32's flash and writes it as a CSV file.

Usage: python tools/bath_log.py [host] [file.csv]

It holds about the last 11 hours, also from before a restart. No browser or logger needs to have
been running. The layout of an entry is explained in lib/bathcore/src/bathcore/log_entry.hpp.
"""
import argparse
import csv
import math
import struct
import sys
from dataclasses import dataclass, field
from datetime import datetime
from urllib.request import urlopen

ENTRY_SIZE = 32
READING, START, CLOCK, OFFSETS = 1, 2, 3, 4
MODES = ('idle', 'running', 'manual', 'fault')
FAULTS = ('none', 'too_hot', 'not_warming', 'bad_controller')
# esp_reset_reason() of the ESP32
REASONS = {1: 'power on, reset button or upload', 3: 'restarted by the firmware', 4: 'crash',
           5: 'watchdog', 6: 'watchdog', 7: 'watchdog', 9: 'supply voltage too low'}
MISSING = -32768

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
    number, time, boot, run, kind, flags, check = struct.unpack('<IIHHBBH', data[:16])
    if check != checksum(data):
        raise ValueError(f'Entry {number} is damaged')
    entry = Entry(number, time, boot, run, kind, bool(flags & 1))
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
    return entry


def celsius(value):
    return math.nan if value == MISSING else value / 256


def name(names, index):
    return names[index] if index < len(names) else str(index)


def decode_all(data):
    if len(data) % ENTRY_SIZE:
        raise ValueError('The download is incomplete')
    return [decode(data[i:i + ENTRY_SIZE]) for i in range(0, len(data), ENTRY_SIZE)]


def set_times(entries):
    """Gives entries from before the clock was set their real time, where that is possible."""
    started = {e.boot: e.time - e.values['uptime'] for e in entries if e.type == CLOCK}
    for e in entries:
        if not e.clock_set and e.boot in started:
            e.time += started[e.boot]
            e.clock_set = True


def rows(entries):
    """The readings as CSV rows. The water temperature repeats if the probe didn't answer."""
    water = math.nan
    for e in entries:
        if e.type != READING:
            continue
        v = e.values
        valid = not math.isnan(v['temperature'])
        water = v['temperature'] if valid else water
        row = {**v, 'number': e.number, 'temperature': water, 'sensor_valid': int(valid),
               'restart': e.boot, 'run': e.run,
               'timestamp': datetime.fromtimestamp(e.time).isoformat() if e.clock_set else ''}
        yield ['' if isinstance(row[c], float) and math.isnan(row[c]) else row[c] for c in COLUMNS]


def download(host, after=0):
    """The log's name and its entries after that number."""
    with urlopen(f'{host}/api/log?after={after}', timeout=30) as response:
        return response.headers['X-Log-Name'], decode_all(response.read())


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('host', nargs='?', default='http://bath.local')
    parser.add_argument('file', nargs='?', help='default: bath_<date and time>.csv')
    args = parser.parse_args()
    host = args.host if '://' in args.host else f'http://{args.host}'
    path = args.file or datetime.now().strftime('bath_%Y-%m-%d_%H-%M-%S.csv')

    try:
        log_name, entries = download(host.rstrip('/'))
    except (OSError, ValueError) as error:
        sys.exit(f'Could not download the log: {error}')
    set_times(entries)
    with open(path, 'w', newline='') as file:
        writer = csv.writer(file)
        writer.writerow(COLUMNS)
        writer.writerows(rows(entries))

    readings = sum(e.type == READING for e in entries)
    print(f'{readings} readings of log {log_name} saved in {path}')
    skipped = entries[-1].number - entries[0].number + 1 - len(entries) if entries else 0
    if skipped:
        print(f'{skipped} entries are missing or were cut off by a power cut')
    for e in entries:
        if e.type == START:
            when = datetime.fromtimestamp(e.time).strftime('%Y-%m-%d %H:%M:%S') if e.clock_set else 'time unknown'
            print(f'Start {e.boot}, {when}: {e.values["reason"]}')


if __name__ == '__main__':
    main()
