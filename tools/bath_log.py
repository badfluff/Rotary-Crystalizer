"""Downloads the log from the ESP32's flash and writes it as a CSV file.

Usage: python tools/bath_log.py [host] [file.csv] [--follow]

With --follow it goes on, and adds new readings to the file every 10 seconds until you press Ctrl+C.

The log holds about the last 9 hours, also from before a restart. No browser or logger needs to have
been running. The download begins with a line of JSON about the runs and their controllers. The layout
of the entries after it is explained in lib/bathcore/src/bathcore/log_entry.hpp.
"""
import argparse
import csv
import sys
import time
from datetime import datetime
from pathlib import Path
from urllib.request import urlopen

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'server'))
from bathserver.log_format import CHANGE, CLOCK, READING, START, ReadingRows, split  # noqa: E402

FOLLOW_S = 10


class Converter:
    """Turns entries into CSV rows. It remembers what later entries need, so call it in order."""

    def __init__(self, head):
        self.started = {}  # restart count -> when the board started, in seconds since 1970
        self.runs = {}
        self.tables = {}
        self.learn(head)
        self.reading_rows = ReadingRows(self.tables.values())
        self.columns = self.reading_rows.columns

    def learn(self, head):
        """Call with the head of each download, before its entries."""
        self.runs.update((r['number'], r) for r in head['runs'])
        self.tables = {(c['name'], c['layout']): c['controller_data'] for c in head['controllers']}

    def table(self, entry):
        """Empty if the run isn't known, or if the firmware's table has changed since."""
        run = self.runs.get(entry.run)
        return run and self.tables.get((run['controller'], run['layout'])) or []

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
        self.set_times(entries)
        for e in entries:
            if e.type == READING:
                yield self.reading_rows.row(e, self.table(e))


def download(host, after=0):
    """What the log says about itself and its runs, and its entries after that number."""
    with urlopen(f'{host}/api/log?after={after}', timeout=30) as response:
        return split(response.read())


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
