"""Starts a run on the ESP32 from one of the simulator's scenario files.

Usage: python tools/start_run.py scenario.toml [host]

It takes the recipe from [setpoint] and the controller from [controller]. What the file doesn't
say about the controller comes from the ESP32's defaults, not from the simulator's. The password
comes from the environment variable BATH_PASSWORD, or is asked for.
"""
import argparse
import getpass
import json
import os
import sys
import tomllib
from pathlib import Path
from urllib.error import HTTPError
from urllib.parse import quote
from urllib.request import Request, urlopen

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'server'))
from bathserver.recipes import from_scenario  # noqa: E402


def send(host, path, content, password):
    request = Request(host + path, json.dumps(content).encode(), method='POST', headers={
        'Content-Type': 'application/json', 'X-Password': quote(password, safe='')})
    with urlopen(request, timeout=10) as response:
        return response.read().decode()


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('scenario', type=Path)
    parser.add_argument('host', nargs='?', default='http://bath.local')
    args = parser.parse_args()
    host = (args.host if '://' in args.host else f'http://{args.host}').rstrip('/')
    try:
        run = from_scenario(tomllib.loads(args.scenario.read_text(encoding='utf-8')))
    except (OSError, KeyError, ValueError) as error:
        sys.exit(f'Can\'t use {args.scenario}: {error}')

    password = os.environ.get('BATH_PASSWORD') or getpass.getpass('Password of the ESP32: ')
    try:
        send(host, '/api/run', run, password)
    except HTTPError as error:
        sys.exit(f'The ESP32 refused: {error.read().decode(errors="replace")}')
    except OSError as error:
        sys.exit(f'Could not reach the ESP32: {error}')
    print('Started')


if __name__ == '__main__':
    main()
