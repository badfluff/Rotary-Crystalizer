"""The ESP32's log, as GET /api/log sends it: a line of JSON, then entries of 32 bytes.

The bytes are explained in lib/bathcore/src/bathcore/log_entry.hpp. tools/bath_log.py uses this file
too, so it must not need anything that isn't part of Python.
"""

import binascii
import json
import math
import struct
from dataclasses import dataclass, field
from datetime import datetime

ENTRY_SIZE = 32
READING, START, CLOCK, OFFSETS, STATE, CHANGE = 1, 2, 3, 4, 8, 9
MODES = ('idle', 'running', 'manual', 'fault')
FAULTS = ('none', 'too_hot', 'not_warming', 'bad_controller', 'crashes')
HOLDS = ('none', 'by_hand', 'too_cold', 'reheating')
# esp_reset_reason() of the ESP32
REASONS = {
    1: 'power on, reset button or upload',
    3: 'restarted by the firmware',
    4: 'crash',
    5: 'watchdog',
    6: 'watchdog',
    7: 'watchdog',
    9: 'supply voltage too low',
}
MISSING = -32768

# The values of the controllers follow after these.
COLUMNS = (
    'number',
    'timestamp',
    'temperature',
    'target',
    'heating_power',
    'T_tote',
    'T_room',
    'relay_on',
    'sensor_valid',
    'control_mode',
    'fault',
    'restart',
    'run',
)
DATA_TYPES = {'int8': 'b', 'int16': 'h', 'int32': 'i', 'float32': 'f'}


@dataclass
class Entry:
    number: int
    time: int  # since 1970 if clock_set, otherwise since the start of the board
    boot: int
    run: int
    type: int
    clock_set: bool
    raw: bytes = b''
    values: dict = field(default_factory=dict)


def checksum(data):
    """CRC-16/CCITT of an entry, without the checksum in it."""
    return binascii.crc_hqx(data[:14] + data[16:], 0xFFFF)


def decode(data):
    """One entry from its 32 bytes. ValueError if it is damaged."""
    number, seconds, boot, run, kind, flags, check = struct.unpack('<IIHHBBH', data[:16])
    if check != checksum(data):
        raise ValueError(f'Entry {number} is damaged')
    entry = Entry(number, seconds, boot, run, kind, bool(flags & 1), data)
    content = data[16:]
    if kind == READING:
        water, tote, room, target, duty = struct.unpack('<5h', content[:10])
        entry.values = {
            'temperature': celsius(water),
            'T_tote': celsius(tote),
            'T_room': celsius(room),
            'target': target / 256,
            'heating_power': duty / 10000,
            'controller_data': content[10:],
            'relay_on': flags >> 1 & 1,
            'control_mode': name(MODES, flags >> 2 & 7),
            'fault': name(FAULTS, flags >> 5 & 7),
        }
    elif kind == START:
        reason, ran_for, lowest_memory, last_seen = struct.unpack('<4I', content)
        entry.values = {
            'reason': REASONS.get(reason, 'unknown reason'),
            'ran_for': ran_for,
            'lowest_memory': lowest_memory,
            'last_seen': last_seen,
        }
    elif kind == CLOCK:
        entry.values = {'uptime': struct.unpack('<I', content[:4])[0]}
    elif kind == OFFSETS:
        entry.values = dict(
            zip(
                ('water', 'tote', 'room'),
                (v / 256 for v in struct.unpack('<3h', content[:6])),
                strict=True,
            )
        )
    elif kind == STATE:
        recipe, duty, running, fault, hold, cooling, held = struct.unpack('<IfBBBBf', content)
        entry.values = {
            'recipe_s': recipe,
            'duty': duty,
            'running': running,
            'fault': name(FAULTS, fault),
            'hold': name(HOLDS, hold),
            'cooling': cooling,
            'held_C': held,
        }
    elif kind == CHANGE:
        entry.values = dict(
            zip(('before', 'after', 'setting'), struct.unpack('<ffB', content[:9]), strict=True)
        )
    return entry


def celsius(value):
    return math.nan if value == MISSING else value / 256


def name(names, index):
    return names[index] if index < len(names) else str(index)


def decode_all(data):
    if len(data) % ENTRY_SIZE:
        raise ValueError('The download is incomplete')
    return [decode(data[i : i + ENTRY_SIZE]) for i in range(0, len(data), ENTRY_SIZE)]


def decode_controller_data(data, fields):
    """The values in the 6 bytes, as the controller's table divides them. None: no number."""
    values, at = {}, 0
    for f in fields:
        kind = DATA_TYPES[f['type']]
        size = struct.calcsize(kind)
        (value,) = struct.unpack('<' + kind, data[at : at + size])
        at += size
        missing = math.isnan(value) if kind == 'f' else value == -(1 << 8 * size - 1)
        values[f['name']] = None if missing else value / f['scale']
    return values


def timestamp(seconds):
    """Local time with its distance from UTC, which makes it clear also when the clocks change."""
    return datetime.fromtimestamp(seconds).astimezone().isoformat()


class ReadingRows:
    """Turns readings into CSV rows. Call it in order, because it repeats the last good water
    temperature when the probe didn't answer."""

    def __init__(self, tables):
        """`tables`: how the controllers in this file divide their 6 bytes, one list each."""
        self.water = math.nan
        # Fixed from the start, because a CSV file has only one header.
        self.data_columns = list(dict.fromkeys(f['name'] for table in tables for f in table))
        self.columns = [*COLUMNS, *self.data_columns]

    def row(self, e, table):
        valid = not math.isnan(e.values['temperature'])
        self.water = e.values['temperature'] if valid else self.water
        row = {
            **e.values,
            'number': e.number,
            'temperature': self.water,
            'sensor_valid': int(valid),
            'restart': e.boot,
            'run': e.run,
            'timestamp': timestamp(e.time) if e.clock_set else '',
        }
        data = decode_controller_data(e.values['controller_data'], table)
        return [
            *('' if isinstance(row[c], float) and math.isnan(row[c]) else row[c] for c in COLUMNS),
            *(data.get(c) for c in self.data_columns),
        ]


def split(answer):
    head, newline, entries = answer.partition(b'\n')
    if not newline:
        raise ValueError('The download is incomplete')
    return json.loads(head), decode_all(entries)
