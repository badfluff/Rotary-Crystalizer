"""Talks to the ESP32 and to the smart plug. Every failure is an OSError or a ValueError."""

import json
from http.client import HTTPException
from urllib.error import HTTPError, URLError
from urllib.request import ProxyHandler, build_opener

from .log_format import split

# Both are in the home network, so never go through a proxy.
_opener = build_opener(ProxyHandler({}))


def _get(url, timeout):
    try:
        with _opener.open(url, timeout=timeout) as response:
            return response.read()
    except HTTPError as error:
        reason = error.read(200).decode(errors='replace').strip()
        raise OSError(f'refused: {reason or error.reason}') from error
    except URLError as error:
        raise OSError(f'no connection ({error.reason})') from error
    except HTTPException as error:  # for example an answer that was cut off
        raise OSError(f'the answer was incomplete ({type(error).__name__})') from error


class Device:
    def __init__(self, address):
        self.address = address

    def log(self, after):
        """What the log says about itself and its runs, and its entries after that number."""
        return split(_get(f'{self.address}/api/log?after={after}', timeout=30))

    def status(self):
        return json.loads(_get(f'{self.address}/api/status', timeout=5))


def plug_watts(address):
    """What the hot plate takes at this moment, with its stirrer. For a Shelly, generation 2 on."""
    return float(json.loads(_get(f'http://{address}/rpc/Switch.GetStatus?id=0', 5))['apower'])
