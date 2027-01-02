"""CSV files in the format that the simulator opens."""

import csv
import io

from .log_format import READING, ReadingRows

PLUG_AGE_S = 15  # an older reading of the plug says nothing about this moment


def run_csv(store, run):
    """The readings of one run, in pieces of text."""
    span = run['start'] or 0, run['end'] or 0
    return _csv(store, store.entries_of_run(run['id']), {run['id']}, *span)


def time_csv(store, start, end):
    """Everything between two times, also without a run."""
    return _csv(
        store, store.entries_between(start, end), store.runs_between(start, end), start, end
    )


def _csv(store, entries, run_ids, start, end):
    tables = store.tables(run_ids)
    rows = ReadingRows(tables.values())
    watts = _Watts(store.plug_between(start - PLUG_AGE_S, end))
    text = io.StringIO()
    writer = csv.writer(text, lineterminator='\n')
    writer.writerow([*rows.columns, 'heater_watts'])
    for entry, run in entries:
        # Without a time, a reading can't be put in a plot. The database still has it.
        if entry.type == READING and entry.clock_set:
            writer.writerow([*rows.row(entry, tables.get(run, [])), watts.at(entry.time)])
        if text.tell() > 50_000:
            yield text.getvalue()
            text.seek(0)
            text.truncate()
    yield text.getvalue()


class _Watts:
    """The latest reading of the plug at times that go up."""

    def __init__(self, readings):
        self._readings = readings
        self._now = None
        self._next = next(readings, None)

    def at(self, time):
        while self._next and self._next[0] <= time:
            self._now, self._next = self._next, next(self._readings, None)
        fresh = self._now and 0 <= time - self._now[0] <= PLUG_AGE_S
        return self._now[1] if fresh else ''
