"""Starts the server: uv run bathserver [bath.toml]. With --install, it starts with the computer."""

import argparse
import logging
import logging.handlers
import sys
import tomllib
from pathlib import Path

import uvicorn

from . import autostart, config
from .alerts import Sender, Watch
from .backup import Backups
from .collector import Background, Collector, Live, PlugReader
from .control import add_control
from .device import Device
from .store import Store
from .web import add_pages, make_app


def log_to_file(path):
    """What the console shows goes into a file too. Two older files of 1 MB are kept."""
    handler = logging.handlers.RotatingFileHandler(path, 'a', 1_000_000, 2, encoding='utf-8')
    handler.setFormatter(logging.getLogger().handlers[0].formatter)
    logging.getLogger().addHandler(handler)


def main():
    parser = argparse.ArgumentParser(description='Collects the log of the crystallizer.')
    parser.add_argument('config', type=Path, nargs='?', default='bath.toml')
    choice = parser.add_mutually_exclusive_group()
    choice.add_argument('--install', action='store_true', help='start with the computer, and now')
    choice.add_argument('--uninstall', action='store_true', help='stop, and no longer do that')
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format='%(asctime)s %(message)s')
    try:
        if args.uninstall:
            removed = autostart.uninstall()
            print('Stopped and removed. The data stays.' if removed else 'It was not installed.')
            return
        settings = config.load(args.config)
        if args.install:
            autostart.install(args.config, settings.port)
            print('The server was started, and from now on starts with the computer.')
            print(f'The page is at http://localhost:{settings.port}')
            print(f'Its messages are in {settings.data / "server.log"}')
            return
        store = Store(settings.data / 'bath.db')
        log_to_file(settings.data / 'server.log')
    except FileNotFoundError:
        sys.exit(f'{args.config} is missing. Copy bath.example.toml to {args.config} first.')
    except (OSError, ValueError, tomllib.TOMLDecodeError) as error:
        sys.exit(f"Can't start: {error}")

    device = Device(settings.esp32, settings.esp32_password)
    collector = Collector(device, store)
    live = Live(device)
    sender = Sender(store, settings.ntfy_channel)
    backups = Backups(store.path, settings.backup)
    background = [
        Background(collector.collect, 'collector'),
        Background(PlugReader(device, store).collect, 'plug'),
        Background(Watch(store, collector, live).collect, 'watch'),
        Background(sender.collect, 'sender'),
        Background(backups.collect, 'backup'),
    ]
    logging.info('Collecting from %s into %s', settings.esp32, store.path)
    logging.info('The page is at http://localhost:%d', settings.port)
    if not settings.password:
        logging.info('bath.toml has no password, so nothing can be changed on the pages')
    if not settings.ntfy_channel:
        logging.info('bath.toml has no ntfy_channel, so no alerts are sent')
    app = make_app(store, collector, live, background, backups)
    add_control(app, settings.password, device, store, collector, live, sender)
    add_pages(app)
    # Without a log_config, its errors go where ours go.
    uvicorn.run(app, host='0.0.0.0', port=settings.port, log_level='warning', log_config=None)


if __name__ == '__main__':
    main()
