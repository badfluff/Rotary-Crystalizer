"""Run with: python -m unittest discover tools"""
import contextlib
import csv
import io
import math
import struct
import unittest
from datetime import datetime
from unittest import mock

import bath_log

# The same entry as in test/test_flash_log/test_main.cpp.
SHARED = bytes.fromhex('52bc0000a0ee326b0e0003000107f7a4102880190080002de110ee01ceff0a00')


def entry(number, time, kind, flags, content, boot=1):
    head = struct.pack('<IIHHBB', number, time, boot, 0, kind, flags)
    content = content.ljust(16, b'\0')
    check = bath_log.checksum(head + b'\0\0' + content)
    return head + struct.pack('<H', check) + content


def reading(number, time, flags, water):
    return entry(number, time, bath_log.READING, flags, struct.pack('<8h', water, 0, 0, 0, 0, 0, 0, 0))


class BathLogTest(unittest.TestCase):
    def test_format_is_the_same_as_in_the_firmware(self):
        e = bath_log.decode(SHARED)
        self.assertEqual((e.number, e.time, e.boot, e.run, e.clock_set),
                         (48210, 1798500000, 14, 3, True))
        self.assertEqual(e.values['temperature'], 40.0625)
        self.assertEqual(e.values['T_tote'], 25.5)
        self.assertTrue(math.isnan(e.values['T_room']))
        self.assertEqual(e.values['target'], 45)
        self.assertEqual(e.values['heating_power'], 0.4321)
        self.assertEqual([e.values[k] for k in ('pterm', 'iterm', 'dterm')], [0.494, -0.05, 0.01])
        self.assertEqual((e.values['relay_on'], e.values['control_mode'], e.values['fault']),
                         (1, 'running', 'none'))

    def test_damage_is_noticed(self):
        for i in range(32):
            broken = bytearray(SHARED)
            broken[i] ^= 4
            with self.assertRaises(ValueError):
                bath_log.decode(bytes(broken))

    def test_times_from_before_the_clock_was_set(self):
        entries = bath_log.decode_all(
            reading(1, 5, 0, 0) +
            entry(2, 1798500000, bath_log.CLOCK, 1, struct.pack('<I', 30)) +
            reading(3, 1798500000, 1, 0) + entry(4, 7, bath_log.START, 0, b'', boot=2))
        bath_log.Converter().set_times(entries)
        self.assertEqual(entries[0].time, 1798500000 - 25)
        self.assertTrue(entries[0].clock_set)
        self.assertFalse(entries[3].clock_set)  # another start, whose clock was never set

    def test_rows(self):
        entries = bath_log.decode_all(
            reading(7, 1798500000, 1, 40 * 256) + reading(8, 1798500001, 1, bath_log.MISSING))
        first, second = (dict(zip(bath_log.COLUMNS, row)) for row in bath_log.Converter().rows(entries))
        self.assertEqual(first['timestamp'], datetime.fromtimestamp(1798500000).isoformat())
        self.assertEqual((first['temperature'], first['sensor_valid']), (40, 1))
        self.assertEqual((second['temperature'], second['sensor_valid']), (40, 0))

    def test_a_run_is_described(self):
        entries = bath_log.decode_all(
            entry(1, 5, bath_log.RUN, 0, b'firmware_pid') +
            entry(2, 5, bath_log.SETTING, 0, struct.pack('<f', 0.5) + b'Kd_rising') +
            entry(3, 5, bath_log.PIECE, 0, struct.pack('<HHffI', 0, 2, 55, -0.5, 7200)))
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            bath_log.report(entries, 0)
        self.assertEqual(out.getvalue(), 'Run 0 with firmware_pid\n    Kd_rising = 0.5\n'
                                         '    from 2 h: 55 °C, -0.5 °C/h\n')

    def test_following_a_log(self):
        """A server that is away for a moment, and answers with one new entry each time."""
        numbers = iter(range(2, 5))
        asked = []

        def download(host, after):
            asked.append(after)
            if len(asked) == 2:
                raise OSError('away')
            n = next(numbers, None)
            if n is None:
                return 'other', []
            return 'name', bath_log.decode_all(reading(n, 1798500000 + n, 1, n * 256))

        out = io.StringIO()
        with mock.patch.object(bath_log, 'download', download), \
                mock.patch.object(bath_log.time, 'sleep'), contextlib.redirect_stdout(io.StringIO()):
            bath_log.follow('http://x', 'name', 1, bath_log.Converter(), csv.writer(out), out)
        self.assertEqual(asked, [1, 2, 2, 3, 4])
        self.assertEqual([row.split(',')[0] for row in out.getvalue().split()], ['2', '3', '4'])


if __name__ == '__main__':
    unittest.main()
