"""Run with: python -m unittest discover tools"""
import contextlib
import csv
import io
import json
import math
import struct
import unittest
from datetime import datetime
from unittest import mock

import bath_log
from bathserver import log_format

# The same text as in test/test_run_record/test_main.cpp.
HEAD = json.loads(
    '{"controllers":[{"name":"firmware_pid","layout":22681,'
    '"controller_data":[{"name":"p_term","type":"int16","scale":1000},{"name":"i_term",'
    '"type":"int16","scale":1000},{"name":"d_term","type":"int16","scale":1000}]},'
    '{"name":"bang_bang","layout":0,"controller_data":[]}],"runs":[{"number":3,'
    '"start_time":1798500000,"controller":"firmware_pid","layout":22681,'
    '"hold_below_C":0.5,"settings":{"Kp":0.1,"Ki":0.0001,"Kd_rising":30,"Kd_falling":10,'
    '"deriv_window_s":30,"integral_band_C":3},"pieces":[{"start_s":0,"T_C":55,'
    '"rate_C_per_h":0},{"start_s":14400,"T_C":55,"rate_C_per_h":-0.3},{"start_s":106800,'
    '"T_C":47.3,"rate_C_per_h":0},{"start_s":114000,"T_C":47.3,"rate_C_per_h":0}]}]}')
HEAD['name'] = 'ab12'

# The same entry as in test/test_flash_log/test_main.cpp.
SHARED = bytes.fromhex('52bc0000a0ee326b0e0003000107f7a4102880190080002de110ee01ceff0a00')


def entry(number, time, kind, flags, content, boot=1, run=0):
    head = struct.pack('<IIHHBB', number, time, boot, run, kind, flags)
    content = content.ljust(16, b'\0')
    check = log_format.checksum(head + b'\0\0' + content)
    return head + struct.pack('<H', check) + content


def reading(number, time, flags, water):
    return entry(number, time, bath_log.READING, flags, struct.pack('<8h', water, 0, 0, 0, 0, 0, 0, 0))


class BathLogTest(unittest.TestCase):
    def test_format_is_the_same_as_in_the_firmware(self):
        e = log_format.decode(SHARED)
        self.assertEqual((e.number, e.time, e.boot, e.run, e.clock_set),
                         (48210, 1798500000, 14, 3, True))
        self.assertEqual(e.values['temperature'], 40.0625)
        self.assertEqual(e.values['T_tote'], 25.5)
        self.assertTrue(math.isnan(e.values['T_room']))
        self.assertEqual(e.values['target'], 45)
        self.assertEqual(e.values['heating_power'], 0.4321)
        self.assertEqual(log_format.decode_controller_data(
            e.values['controller_data'], bath_log.Converter(HEAD).table(e)),
                         {'p_term': 0.494, 'i_term': -0.05, 'd_term': 0.01})
        self.assertEqual((e.values['relay_on'], e.values['control_mode'], e.values['fault']),
                         (1, 'running', 'none'))

    def test_damage_is_noticed(self):
        for i in range(32):
            broken = bytearray(SHARED)
            broken[i] ^= 4
            with self.assertRaises(ValueError):
                log_format.decode(bytes(broken))

    def test_times_from_before_the_clock_was_set(self):
        entries = log_format.decode_all(
            reading(1, 5, 0, 0) +
            entry(2, 1798500000, bath_log.CLOCK, 1, struct.pack('<I', 30)) +
            reading(3, 1798500000, 1, 0) + entry(4, 7, bath_log.START, 0, b'', boot=2))
        bath_log.Converter(HEAD).set_times(entries)
        self.assertEqual(entries[0].time, 1798500000 - 25)
        self.assertTrue(entries[0].clock_set)
        self.assertFalse(entries[3].clock_set)  # another start, whose clock was never set

    def test_rows(self):
        entries = log_format.decode_all(
            reading(7, 1798500000, 1, 40 * 256) + reading(8, 1798500001, 1, log_format.MISSING))
        converter = bath_log.Converter(HEAD)
        first, second = (dict(zip(converter.columns, row)) for row in converter.rows(entries))
        self.assertEqual(first['timestamp'], datetime.fromtimestamp(1798500000).astimezone().isoformat())
        self.assertEqual((first['temperature'], first['sensor_valid']), (40, 1))
        self.assertEqual((second['temperature'], second['sensor_valid']), (40, 0))

    def test_a_download_is_split(self):
        head, entries = bath_log.split(json.dumps(HEAD).encode() + b'\n' + SHARED)
        self.assertEqual((head, len(entries)), (HEAD, 1))
        for incomplete in (b'{"name"', json.dumps(HEAD).encode() + b'\n' + SHARED[:-1]):
            with self.assertRaises(ValueError):
                bath_log.split(incomplete)

    def test_two_controllers_in_one_log(self):
        head = json.loads(json.dumps(HEAD))
        head['controllers'].append({'name': 'other', 'layout': 5, 'controller_data': [
            {'name': 'level', 'type': 'float32', 'scale': 1}, {'name': 'state', 'type': 'int8', 'scale': 1}]})
        head['runs'] += [{**head['runs'][0], 'number': 4, 'controller': 'other', 'layout': 5},
                         {**head['runs'][0], 'number': 5, 'controller': 'bang_bang', 'layout': 0},
                         {**head['runs'][0], 'number': 6, 'layout': 1}]  # from an older table
        pid = struct.pack('<8h', 0, 0, 0, 0, 0, 1500, log_format.MISSING, -20)
        other = struct.pack('<5hfb', 0, 0, 0, 0, 0, 0.25, -3)
        entries = log_format.decode_all(b''.join(
            entry(i + 1, 5, bath_log.READING, 0, content, run=run)
            for i, (run, content) in enumerate([(3, pid), (4, other), (5, pid), (6, pid), (7, pid), (0, pid)])))
        converter = bath_log.Converter(head)
        self.assertEqual(converter.reading_rows.data_columns, ['p_term', 'i_term', 'd_term', 'level', 'state'])
        nothing = [None] * 5
        self.assertEqual([row[-5:] for row in converter.rows(entries)],
                         [[1.5, None, -0.02, None, None], [None, None, None, 0.25, -3]] + [nothing] * 4)

    def test_runs_and_changes_are_described(self):
        change = struct.pack('<ffB', 0.5, 0.25, 2)
        entries = log_format.decode_all(
            entry(1, 5, log_format.STATE, 0, b'', run=3) + entry(2, 5, bath_log.CHANGE, 0, change, run=3) +
            entry(3, 5, bath_log.CHANGE, 0, change, run=9))
        out = io.StringIO()
        described = set()
        with contextlib.redirect_stdout(out):
            bath_log.report(entries, 0, {3: HEAD['runs'][0]}, described)
        lines = out.getvalue().splitlines()
        self.assertEqual(lines[0], 'Run 3 with firmware_pid')
        self.assertIn('    Kd_rising = 30', lines)
        self.assertIn('    from 4 h: 55 °C, -0.3 °C/h', lines)
        self.assertEqual(lines[-3:], ['Run 3: Kd_rising changed from 0.5 to 0.25',
                                      'Run 9: the ESP32 no longer knows its controller and recipe',
                                      'Run 9: setting 3 changed from 0.5 to 0.25'])
        self.assertEqual(described, {3, 9})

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
                return {**HEAD, 'name': 'other'}, []
            return HEAD, log_format.decode_all(reading(n, 1798500000 + n, 1, n * 256))

        out = io.StringIO()
        with mock.patch.object(bath_log, 'download', download), \
                mock.patch.object(bath_log.time, 'sleep'), contextlib.redirect_stdout(io.StringIO()):
            bath_log.follow('http://x', 'ab12', 1, bath_log.Converter(HEAD), set(), csv.writer(out), out)
        self.assertEqual(asked, [1, 2, 2, 3, 4])
        self.assertEqual([row.split(',')[0] for row in out.getvalue().split()], ['2', '3', '4'])


if __name__ == '__main__':
    unittest.main()
