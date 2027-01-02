"""Copies the database once a day, while everything goes on."""

import logging
import re
import shutil
import sqlite3
import threading
import time
from contextlib import closing
from datetime import date
from pathlib import Path

KEEP = 14
CHECK_S = 3600
_NAME = re.compile(r'bath_\d{4}-\d\d-\d\d\.db')

say = logging.getLogger('bathserver')


def _copies(folder):
    """The backups in a folder, the oldest first. Anything else there is left alone."""
    return sorted(f for f in folder.glob('bath_*.db') if _NAME.fullmatch(f.name))


class Backups:
    """In the folder `backups` beside the database, and in a second one if bath.toml has it."""

    def __init__(self, database: Path, second: Path | None = None, clock=time.time):
        self.folder = database.parent / 'backups'
        self._database = database
        self._second = second
        self._clock = clock
        self._lock = threading.Lock()
        self.problem = ''  # empty if the last try worked

    def collect(self):
        """Makes the copies of today that are still missing."""
        with self._lock:
            name = f'bath_{date.fromtimestamp(self._clock())}.db'
            first = self.folder / name
            problem = ''
            try:
                self.folder.mkdir(exist_ok=True)
                if not first.exists():
                    self._store(first, self._copy_database)
                    say.info('Backup: %s', first)
                if self._second:
                    if not self._second.is_dir():
                        # Not created here: perhaps a drive isn't connected.
                        raise OSError(f"the folder {self._second} isn't there")
                    if not (self._second / name).exists():
                        self._store(self._second / name, lambda to: shutil.copyfile(first, to))
            except (OSError, sqlite3.Error) as error:
                problem = str(error) or type(error).__name__
                if problem != self.problem:
                    say.warning('The backup failed: %s', problem)
            self.problem = problem
        return CHECK_S

    def _store(self, file, write):
        """A copy gets its name only when it is complete. Then the oldest ones go."""
        unfinished = file.with_suffix('.unfinished')
        try:
            write(unfinished)
            unfinished.replace(file)
        finally:
            unfinished.unlink(missing_ok=True)
        for old in _copies(file.parent)[:-KEEP]:
            old.unlink()

    def _copy_database(self, to):
        to.unlink(missing_ok=True)
        with closing(sqlite3.connect(self._database)) as source, closing(sqlite3.connect(to)) as db:
            source.backup(db)
            # One file without companions, so it can be copied by hand.
            db.execute('PRAGMA journal_mode = DELETE')
            if db.execute('PRAGMA quick_check').fetchone()[0] != 'ok':
                raise OSError('the copy of the database is damaged')

    def state(self):
        folders = [self.folder] + ([self._second] if self._second else [])
        return {'problem': self.problem, 'folders': [self._describe(f) for f in folders]}

    @staticmethod
    def _describe(folder):
        try:
            copies = _copies(folder)
            last = copies[-1].stat() if copies else None
        except OSError:
            copies, last = [], None
        return {
            'folder': str(folder),
            'copies': len(copies),
            'last': last and last.st_mtime,
            'bytes': last and last.st_size,
        }
