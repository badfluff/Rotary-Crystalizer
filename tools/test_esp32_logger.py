"""Run with: python -m unittest discover tools"""
import contextlib
import csv
import io
import json
import os
import sqlite3
import tempfile
import unittest
from unittest import mock
from urllib.error import HTTPError

import esp32_logger as logger

MESSAGE = {
    'temperature': 40.125, 'target': 45, 'heatingPower': 0.5,
    'pTerm': 0.2, 'dTerm': 0, 'iTerm': 0.3,
    'toteTemp': 25.5, 'roomTemp': None, 'relayOn': 1, 'sensorValid': 1,
    'mode': 'manual',
}


class LoggerTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.db = os.path.join(folder.name, 'test.db')

    def open(self):
        conn = logger.ensure_db(self.db)
        self.addCleanup(conn.close)
        return conn

    def export(self, conn, session_id):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            logger.export_session(conn, session_id, '-')
        return list(csv.DictReader(io.StringIO(out.getvalue())))

    def test_set_target_sends_the_password(self):
        with mock.patch.dict(os.environ, {'BATH_PASSWORD': 'grün & 50%'}), \
                mock.patch.object(logger, 'urlopen') as urlopen, \
                contextlib.redirect_stdout(io.StringIO()):
            logger.set_target('http://test', 45.0)
        request = urlopen.call_args.args[0]
        self.assertEqual(request.get_header('X-password'), 'gr%C3%BCn%20%26%2050%25')
        self.assertEqual(request.data, b'target=45.0')

    def test_wrong_password_is_asked_again(self):
        refusal = HTTPError('http://test', 401, 'no', {}, io.BytesIO(b'Wrong or missing password'))
        out = io.StringIO()
        with mock.patch.dict(os.environ, {'BATH_PASSWORD': 'wrong'}), \
                mock.patch.object(logger, 'urlopen', side_effect=refusal), \
                contextlib.redirect_stdout(out):
            logger.set_target('http://test', 45.0)
            self.assertNotIn('BATH_PASSWORD', os.environ)
        self.assertIn('Wrong or missing password', out.getvalue())

    def test_reading_ends_up_in_the_csv(self):
        conn = self.open()
        recorder = logger.Recorder(conn, 'http://test')
        recorder.session_id = recorder._create_session('test')
        recorder._log_reading(logger.parse_ws_payload(json.dumps(MESSAGE)))
        row, = self.export(conn, recorder.session_id)
        self.assertEqual(row['temperature'], '40.125')
        self.assertEqual(row['T_tote'], '25.5')
        self.assertEqual(row['T_room'], '')
        self.assertEqual(float(row['relay_on']), 1)
        self.assertEqual(float(row['sensor_valid']), 1)
        self.assertEqual(row['control_mode'], 'manual')

    def test_old_database_gains_the_new_columns(self):
        old = sqlite3.connect(self.db)
        old.executescript(logger.CREATE_SESSIONS_SQL + '''
            CREATE TABLE readings (id INTEGER PRIMARY KEY, session_id INTEGER NOT NULL,
              timestamp TEXT NOT NULL, temperature REAL NOT NULL, target REAL NOT NULL,
              heating_power REAL NOT NULL);
            INSERT INTO sessions VALUES (1, 'old', '2026-01-01', NULL, 'complete');
            INSERT INTO readings VALUES (1, 1, '2026-01-01T00:00:00', 20, 30, 0.1);''')
        old.close()
        row, = self.export(self.open(), 1)
        self.assertEqual(row['temperature'], '20.0')
        self.assertEqual(row['T_tote'], '')

    def test_message_of_older_firmware(self):
        reading = logger.parse_ws_payload('{"temperature": 20, "target": 30, "heatingPower": 0}')
        self.assertIsNone(reading['T_tote'])

    def test_no_water_reading_yet(self):
        reading = logger.parse_ws_payload(json.dumps({**MESSAGE, 'temperature': None}))
        self.assertIsNone(reading['temperature'])
        self.assertIn('T=---', logger.describe(reading))

    def test_broken_messages(self):
        for text in ('', '[]', '{}', '{"temperature": "x", "target": 1, "heatingPower": 0}'):
            with self.subTest(text), self.assertRaises(ValueError):
                logger.parse_ws_payload(text)


if __name__ == '__main__':
    unittest.main()
