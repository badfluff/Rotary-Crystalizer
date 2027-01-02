"""The database: one SQLite file that keeps everything the ESP32 has logged."""

import json
import sqlite3
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path

from .log_format import CLOCK, START, decode

# The database has a version. _UPGRADES[n] brings one from version n to n + 1.
_UPGRADES = [
    """
-- The ESP32 gives its log a random name. It gets a new one when the log starts anew at number 1.
CREATE TABLE logs (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE,
    last_used INTEGER NOT NULL DEFAULT 0  -- counts up, so the largest is the present log
);
CREATE TABLE runs (
    id INTEGER PRIMARY KEY,
    log INTEGER NOT NULL REFERENCES logs,
    number INTEGER NOT NULL,
    start_time INTEGER NOT NULL,  -- from the record: 0 if the clock wasn't set, -1: no record
    record TEXT,                  -- JSON from the ESP32: controller, settings, recipe
    controller_data TEXT,         -- JSON: how the controller divides its 6 bytes
    first_entry INTEGER,
    last_entry INTEGER,
    UNIQUE (log, number, start_time)
);
CREATE TABLE entries (
    log INTEGER NOT NULL REFERENCES logs,
    number INTEGER NOT NULL,
    time INTEGER,              -- seconds since 1970, or NULL while it isn't known
    boot INTEGER NOT NULL,
    run INTEGER REFERENCES runs,
    type INTEGER NOT NULL,
    raw BLOB NOT NULL,         -- the 32 bytes exactly as the ESP32 sent them
    PRIMARY KEY (log, number)
) WITHOUT ROWID;
CREATE INDEX entries_by_time ON entries (time);
CREATE INDEX entries_without_time ON entries (log, boot) WHERE time IS NULL;
-- Numbers that never arrived.
CREATE TABLE gaps (
    log INTEGER NOT NULL REFERENCES logs,
    first INTEGER NOT NULL,
    last INTEGER NOT NULL,
    lost INTEGER NOT NULL,  -- 1: overwritten before they were collected.
                            -- 0: the ESP32 had nothing there, which a power cut can cause.
    PRIMARY KEY (log, first)
);
CREATE TABLE plug (
    time INTEGER PRIMARY KEY,
    watts REAL NOT NULL
);
""",
    """
ALTER TABLE runs ADD COLUMN name TEXT NOT NULL DEFAULT '';
ALTER TABLE runs ADD COLUMN sheet TEXT NOT NULL DEFAULT '{}';  -- JSON: what you wrote down about it
-- The name and sheet of a run that was just started. It gets them when its first entry arrives.
CREATE TABLE expected (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    time INTEGER NOT NULL,
    name TEXT NOT NULL,
    sheet TEXT NOT NULL
);
-- Recipes and settings of controllers that were saved on the New run page.
CREATE TABLE saved (
    kind TEXT NOT NULL,
    name TEXT NOT NULL,
    content TEXT NOT NULL,  -- JSON
    PRIMARY KEY (kind, name)
);
""",
    """
-- Messages for your phone. The key makes sure that each comes only once.
CREATE TABLE alerts (
    id INTEGER PRIMARY KEY,
    kind TEXT NOT NULL,
    key TEXT NOT NULL,
    time INTEGER NOT NULL,   -- when it was noticed
    since INTEGER,           -- when it began, for 'silent'
    title TEXT NOT NULL,
    text TEXT NOT NULL,
    urgent INTEGER NOT NULL,
    sent INTEGER,            -- when, or NULL
    UNIQUE (kind, key)
);
-- What was lost before there were alerts is no news.
ALTER TABLE gaps ADD COLUMN told INTEGER NOT NULL DEFAULT 0;
UPDATE gaps SET told = 1;
""",
]
VERSION = len(_UPGRADES)


@dataclass(frozen=True)
class Added:
    last: int  # the newest number that is stored now
    new: int  # how many entries were new


class Store:
    """Can be used by several threads, because every call opens the file for itself."""

    def __init__(self, path: Path):
        self.path = path
        path.parent.mkdir(parents=True, exist_ok=True)
        with self._open() as db:
            version = db.execute('PRAGMA user_version').fetchone()[0]
            if version > VERSION:
                raise ValueError(f'{path} was made by a newer version of this server')
            if version == 0:
                # Lets the pages read while the collector writes. The file remembers it.
                db.execute('PRAGMA journal_mode = WAL')
            for n in range(version, VERSION):
                db.executescript(f'BEGIN; {_UPGRADES[n]} PRAGMA user_version = {n + 1}; COMMIT;')

    @contextmanager
    def _open(self):
        db = sqlite3.connect(self.path, timeout=30, autocommit=True)
        db.row_factory = sqlite3.Row
        try:
            yield db
        finally:
            db.close()

    @contextmanager
    def _write(self):
        """Everything inside is stored, or nothing."""
        with self._open() as db:
            db.execute('BEGIN IMMEDIATE')
            try:
                yield db
            except BaseException:
                db.execute('ROLLBACK')
                raise
            db.execute('COMMIT')

    # --- Collecting ---

    def position(self, name=None):
        """The name of a log and its newest stored number. Without a name: the present log."""
        with self._open() as db:
            log = db.execute(
                'SELECT id, name FROM logs WHERE name = :name OR :name IS NULL '
                'ORDER BY last_used DESC LIMIT 1',
                {'name': name},
            ).fetchone()
            return (log['name'], _last(db, log['id'])) if log else (name, 0)

    def add(self, head, entries) -> Added:
        """Stores one answer of the ESP32. What is there already stays as it is."""
        with self._write() as db:
            db.execute('INSERT OR IGNORE INTO logs (name) VALUES (?)', (head['name'],))
            db.execute(
                'UPDATE logs SET last_used = (SELECT max(last_used) FROM logs) + 1 WHERE name = ?',
                (head['name'],),
            )
            log = db.execute('SELECT id FROM logs WHERE name = ?', (head['name'],)).fetchone()[0]
            previous = _last(db, log)
            entries = [e for e in entries if e.number > previous]
            runs = _add_runs(db, log, head, {e.run for e in entries if e.run})
            _add_gaps(db, log, previous, head['oldest'], [e.number for e in entries])
            db.executemany(
                'INSERT INTO entries (log, number, time, boot, run, type, raw) '
                'VALUES (?, ?, ?, ?, ?, ?, ?)',
                (
                    (log, e.number, e.time if e.clock_set else None, e.boot, runs.get(e.run))
                    + (e.type, e.raw)
                    for e in entries
                ),
            )
            spans = {}
            for e in entries:
                if e.run:
                    spans[e.run] = (spans.get(e.run, (e.number,))[0], e.number)
            for number, (first, last) in spans.items():
                db.execute(
                    'UPDATE runs SET first_entry = coalesce(first_entry, ?), last_entry = ? '
                    'WHERE id = ?',
                    (first, last, runs[number]),
                )
            for e in entries:
                if e.type == CLOCK:
                    _set_times(db, log, e.boot, started=e.time - e.values['uptime'])
            return Added(entries[-1].number if entries else previous, len(entries))

    def add_plug(self, time, watts):
        with self._write() as db:
            db.execute('INSERT OR REPLACE INTO plug VALUES (?, ?)', (int(time), watts))

    # --- Alerts ---

    def add_alert(self, kind, key, time, title, text, since=None, urgent=False):
        """Does nothing if there is one of this kind with the same key."""
        with self._write() as db:
            db.execute(
                'INSERT OR IGNORE INTO alerts (kind, key, time, since, title, text, urgent) '
                'VALUES (?, ?, ?, ?, ?, ?, ?)',
                (kind, key, int(time), since, title, text, urgent),
            )

    def alerts(self, count):
        """The newest first."""
        with self._open() as db:
            rows = db.execute(
                'SELECT time, title, text, sent FROM alerts ORDER BY id DESC LIMIT ?', (count,)
            )
            return [dict(r) for r in rows]

    def unsent_alerts(self, after):
        with self._open() as db:
            return db.execute(
                'SELECT * FROM alerts WHERE sent IS NULL AND time > ? ORDER BY id', (after,)
            ).fetchall()

    def alert_sent(self, id, time):
        with self._write() as db:
            db.execute('UPDATE alerts SET sent = ? WHERE id = ?', (int(time), id))

    def silent_since(self):
        """If there was an alert about a silent ESP32 and it hasn't answered since."""
        with self._open() as db:
            row = db.execute(
                "SELECT kind, since FROM alerts WHERE kind IN ('silent', 'answers') "
                'ORDER BY id DESC LIMIT 1'
            ).fetchone()
            return row['since'] if row and row['kind'] == 'silent' else None

    def untold_losses(self):
        """Overwritten entries without an alert, with the times of their neighbors."""
        with self._open() as db:
            return db.execute(
                """SELECT gaps.log || ':' || first AS key, last - first + 1 AS count,
                       a.time AS start, b.time AS end
                   FROM gaps
                   LEFT JOIN entries a ON a.log = gaps.log AND a.number = first - 1
                   LEFT JOIN entries b ON b.log = gaps.log AND b.number = last + 1
                   -- Number 1: from before the server knew this log.
                   WHERE lost AND NOT told AND first > 1 AND NOT EXISTS (
                       SELECT 1 FROM alerts WHERE kind = 'lost' AND key = gaps.log || ':' || first
                   )"""
            ).fetchall()

    def present_run(self):
        """The run that the newest entry belongs to, or None."""
        with self._open() as db:
            return db.execute(
                """SELECT runs.id, runs.number, runs.name
                   FROM runs JOIN entries e ON e.run = runs.id
                   WHERE e.log = (SELECT id FROM logs ORDER BY last_used DESC LIMIT 1)
                   AND e.number = (SELECT max(number) FROM entries WHERE log = e.log)"""
            ).fetchone()

    # --- What you write down ---

    def expect_run(self, time, name, sheet):
        """Before a run is started: its name and sheet, for when its first entry arrives."""
        with self._write() as db:
            db.execute(
                'INSERT OR REPLACE INTO expected VALUES (1, ?, ?, ?)',
                (int(time), name, json.dumps(sheet)),
            )

    def expect_nothing(self):
        with self._write() as db:
            db.execute('DELETE FROM expected')

    def describe_run(self, id, name, sheet):
        with self._write() as db:
            db.execute(
                'UPDATE runs SET name = ?, sheet = ? WHERE id = ?', (name, json.dumps(sheet), id)
            )

    def saved(self, kind):
        """Name -> content."""
        with self._open() as db:
            rows = db.execute(
                'SELECT name, content FROM saved WHERE kind = ? ORDER BY name', (kind,)
            )
            return {r['name']: json.loads(r['content']) for r in rows}

    def save(self, kind, name, content):
        """Replaces what has the same name. Without content, it is deleted."""
        with self._write() as db:
            db.execute('DELETE FROM saved WHERE kind = ? AND name = ?', (kind, name))
            if content is not None:
                db.execute('INSERT INTO saved VALUES (?, ?, ?)', (kind, name, json.dumps(content)))

    # --- Reading ---

    def runs(self):
        """All runs, the newest first."""
        with self._open() as db:
            rows = db.execute(
                """SELECT runs.*, a.time AS start, b.time AS end,
                       (SELECT coalesce(sum(last - first + 1), 0) FROM gaps WHERE lost
                        AND gaps.log = runs.log AND gaps.last >= runs.first_entry - 1
                        AND gaps.first <= runs.last_entry + 1) AS lost
                   FROM runs JOIN logs ON logs.id = runs.log
                   LEFT JOIN entries a ON a.log = runs.log AND a.number = runs.first_entry
                   LEFT JOIN entries b ON b.log = runs.log AND b.number = runs.last_entry
                   ORDER BY logs.last_used DESC, runs.id DESC"""
            )
            return [_run(row) for row in rows]

    def run(self, id):
        """None if there is no such run."""
        return next((r for r in self.runs() if r['id'] == id), None)

    def tables(self, run_ids):
        """Run -> how its controller divides its 6 bytes."""
        with self._open() as db:
            rows = db.execute('SELECT id, controller_data FROM runs')
            return {
                r['id']: json.loads(r['controller_data'] or '[]')
                for r in rows
                if r['id'] in run_ids
            }

    def runs_between(self, start, end):
        """The ids of the runs with entries in this time."""
        with self._open() as db:
            rows = db.execute(
                'SELECT DISTINCT run FROM entries WHERE time BETWEEN ? AND ? AND run IS NOT NULL',
                (start, end),
            )
            return {r['run'] for r in rows}

    def entries_of_run(self, id):
        """(entry, run) in order. An entry whose time was never known has clock_set = False."""
        return self._entries(
            'SELECT e.* FROM runs JOIN entries e ON e.log = runs.log '
            'AND e.number BETWEEN runs.first_entry AND runs.last_entry '
            'WHERE runs.id = ? AND e.run = runs.id ORDER BY e.number',
            (id,),
        )

    def entries_between(self, start, end):
        return self._entries(
            'SELECT * FROM entries WHERE time BETWEEN ? AND ? ORDER BY time, log, number',
            (start, end),
        )

    def _entries(self, query, values):
        with self._open() as db:
            for row in db.execute(query, values):
                entry = decode(row['raw'])
                if row['time'] is not None:
                    entry.time, entry.clock_set = row['time'], True
                yield entry, row['run']

    def raw_entries(self, run=None, start=None, end=None):
        """(time, run, the 32 bytes) of every entry whose time is known, for the plots."""
        query, values = 'SELECT e.time, e.run, e.raw FROM entries e', {}
        if run is not None:
            query += (
                ' JOIN runs r ON r.id = :run AND e.log = r.log'
                # A restart during the run is logged before the run goes on.
                f' AND (e.run = r.id OR e.type = {START})'
                ' AND e.number BETWEEN r.first_entry AND r.last_entry'
            )
            values['run'] = run
        query += ' WHERE e.time IS NOT NULL'
        if start is not None:
            query += ' AND e.time >= :start'
            values['start'] = start
        if end is not None:
            query += ' AND e.time <= :end'
            values['end'] = end
        with self._open() as db:
            db.row_factory = None
            return db.execute(query, values).fetchall()

    def plug_between(self, start, end):
        """(time, watts) in order."""
        with self._open() as db:
            yield from map(
                tuple,
                db.execute(
                    'SELECT time, watts FROM plug WHERE time BETWEEN ? AND ? ORDER BY time',
                    (start, end),
                ),
            )


def _last(db, log):
    return db.execute('SELECT max(number) FROM entries WHERE log = ?', (log,)).fetchone()[0] or 0


def _run(row):
    record = json.loads(row['record'] or '{}')
    return {
        'id': row['id'],
        'number': row['number'],
        'name': row['name'],
        'sheet': json.loads(row['sheet']),
        'controller': record.get('controller'),
        'settings': record.get('settings', {}),
        'pieces': record.get('pieces', []),
        'start': row['start'],
        'end': row['end'],
        'lost_readings': row['lost'],
    }


def _text(value):
    return None if value is None else json.dumps(value)


def _add_runs(db, log, head, numbers):
    """Stores the runs these entries belong to. Returns run number -> id in the database."""
    tables = {(c['name'], c['layout']): c['controller_data'] for c in head['controllers']}
    # If numbers started again at 1, the run that started last is the one that is meant.
    records = {r['number']: r for r in sorted(head['runs'], key=lambda r: r['start_time'])}
    ids = {}
    for number in numbers:
        record = records.get(number)
        start = record['start_time'] if record else -1
        if record is None:
            # The ESP32 only remembers its last 8 runs, but perhaps we met this one before.
            known = db.execute(
                'SELECT id FROM runs WHERE log = ? AND number = ? ORDER BY id DESC', (log, number)
            ).fetchone()
            if known:
                ids[number] = known['id']
                continue
        new = not db.execute(
            'SELECT 1 FROM runs WHERE log = ? AND number = ? AND start_time = ?',
            (log, number, start),
        ).fetchone()
        table = tables.get((record['controller'], record['layout'])) if record else None
        ids[number] = db.execute(
            # The settings in the record are those of now. If the firmware has another table now,
            # the one that the readings were logged with stays.
            'INSERT INTO runs (log, number, start_time, record, controller_data) '
            'VALUES (?, ?, ?, ?, ?) ON CONFLICT DO UPDATE SET record = excluded.record, '
            'controller_data = coalesce(excluded.controller_data, controller_data) RETURNING id',
            (log, number, start, _text(record), _text(table)),
        ).fetchone()[0]
        if new and record:
            _take_expected(db, ids[number], start)
    return ids


def _take_expected(db, run, start_time):
    """Gives a new run the name and sheet that were entered when it was started."""
    expected = db.execute('SELECT * FROM expected').fetchone()
    # Otherwise it is another run, for example one from while the server was off.
    if expected and (start_time == 0 or -120 <= start_time - expected['time'] <= 600):
        db.execute(
            'UPDATE runs SET name = ?, sheet = ? WHERE id = ?',
            (expected['name'], expected['sheet'], run),
        )
        db.execute('DELETE FROM expected')


def _add_gaps(db, log, previous, oldest, numbers):
    """Notes every number after `previous` that didn't arrive."""
    for number in numbers:
        first = previous + 1
        if first < oldest <= number:
            db.execute(
                'INSERT INTO gaps (log, first, last, lost) VALUES (?, ?, ?, 1)',
                (log, first, oldest - 1),
            )
            first = oldest
        if first < number:
            db.execute(
                'INSERT INTO gaps (log, first, last, lost) VALUES (?, ?, ?, 0)',
                (log, first, number - 1),
            )
        previous = number


def _set_times(db, log, boot, started):
    """Gives the entries from before the clock was set their real time."""
    rows = db.execute(
        'SELECT number, raw FROM entries WHERE log = ? AND boot = ? AND time IS NULL', (log, boot)
    ).fetchall()
    db.executemany(
        'UPDATE entries SET time = ? WHERE log = ? AND number = ?',
        [(started + decode(r['raw']).time, log, r['number']) for r in rows],
    )
