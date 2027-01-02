"""Starts the server: uv run bathserver [bath.toml]"""

import argparse
import logging
import sys
import tomllib
from pathlib import Path

import uvicorn

from . import config
from .alerts import Sender, Watch
from .collector import Background, Collector, Live, PlugReader
from .control import add_control
from .device import Device
from .store import Store
from .web import add_pages, make_app


def main():
    parser = argparse.ArgumentParser(description='Collects the log of the crystallizer.')
    parser.add_argument('config', type=Path, nargs='?', default='bath.toml')
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format='%(asctime)s %(message)s')
    try:
        settings = config.load(args.config)
        store = Store(settings.data / 'bath.db')
    except FileNotFoundError:
        sys.exit(f'{args.config} is missing. Copy bath.example.toml to {args.config} first.')
    except (OSError, ValueError, tomllib.TOMLDecodeError) as error:
        sys.exit(f"Can't start: {error}")

    device = Device(settings.esp32, settings.esp32_password)
    collector = Collector(device, store)
    live = Live(device)
    sender = Sender(store, settings.ntfy_channel)
    background = [
        Background(collector.collect, 'collector'),
        Background(PlugReader(device, store).collect, 'plug'),
        Background(Watch(store, collector, live).collect, 'watch'),
        Background(sender.collect, 'sender'),
    ]
    logging.info('Collecting from %s into %s', settings.esp32, store.path)
    logging.info('The page is at http://localhost:%d', settings.port)
    if not settings.password:
        logging.info('bath.toml has no password, so nothing can be changed on the pages')
    if not settings.ntfy_channel:
        logging.info('bath.toml has no ntfy_channel, so no alerts are sent')
    app = make_app(store, collector, live, background)
    add_control(app, settings.password, device, store, collector, live, sender)
    add_pages(app)
    uvicorn.run(app, host='0.0.0.0', port=settings.port, log_level='warning')


if __name__ == '__main__':
    main()
