"""Talks to the ESP32 and to the smart plug. Every failure is an OSError or a ValueError."""

import json
from http.client import HTTPException
from urllib.error import HTTPError, URLError
from urllib.parse import quote
from urllib.request import ProxyHandler, Request, build_opener

from .log_format import split

# Both are in the home network, so never go through a proxy.
_opener = build_opener(ProxyHandler({}))


class Refused(OSError):
    """The ESP32 answered, but said no."""

    def __init__(self, code, reason):
        super().__init__(f'refused: {reason}')
        self.code = code
        self.reason = reason


def _ask(request, timeout):
    try:
        with _opener.open(request, timeout=timeout) as response:
            return response.read()
    except HTTPError as error:
        reason = error.read(500).decode(errors='replace').strip()
        raise Refused(error.code, reason or str(error.reason)) from error
    except URLError as error:
        raise OSError(f'no connection ({error.reason})') from error
    except HTTPException as error:  # for example an answer that was cut off
        raise OSError(f'the answer was incomplete ({type(error).__name__})') from error


class Device:
    def __init__(self, address, password=''):
        self.address = address
        self._password = password

    def log(self, after):
        """What the log says about itself and its runs, and its entries after that number."""
        return split(_ask(f'{self.address}/api/log?after={after}', timeout=30))

    def get(self, what):
        """For example 'status'. See the README of the firmware for all of them."""
        return json.loads(_ask(f'{self.address}/api/{what}', timeout=5))

    def status(self):
        return self.get('status')

    def post(self, command, content):
        """Asks for a change. It isn't repeated, because the ESP32 may have done it already."""
        headers = {
            'Content-Type': 'application/json',
            'X-Password': quote(self._password, safe=''),
        }
        request = Request(
            f'{self.address}/api/{command}', json.dumps(content).encode(), headers, method='POST'
        )
        _ask(request, timeout=10)


def plug_watts(address):
    """What the hot plate takes at this moment, with its stirrer. For a Shelly, generation 2 on."""
    return float(json.loads(_ask(f'http://{address}/rpc/Switch.GetStatus?id=0', 5))['apower'])
