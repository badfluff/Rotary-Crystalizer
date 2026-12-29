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


def run_from_scenario(scenario):
    """What POST /api/run takes. ValueError if the ESP32 can't do this scenario."""
    setpoint = dict(scenario.get('setpoint', {}))
    kind = setpoint.pop('kind', None)
    if kind == 'recipe':
        run = {'segments': setpoint['segments']}
    elif kind == 'constant':
        run = {'target': setpoint['T_C']}
    elif kind == 'points' and 'file' not in setpoint:
        run = {'points': {'t_h': setpoint['t_h'], 'T_C': setpoint['T_C']}}
    else:
        raise ValueError('[setpoint] must be a recipe, a constant, or points without a file')

    controller = scenario.get('controller', {})
    if 'file' in controller or 'param_set' in controller:
        raise ValueError('[controller] must have a name, and its settings in [controller.params]')
    if 'name' in controller:
        run['controller'] = controller['name']
    run['settings'] = controller.get('params', {})
    return run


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
        run = run_from_scenario(tomllib.loads(args.scenario.read_text(encoding='utf-8')))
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
