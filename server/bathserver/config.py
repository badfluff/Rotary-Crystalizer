"""Reads bath.toml."""

import re
import tomllib
from dataclasses import dataclass, fields
from pathlib import Path


@dataclass(frozen=True)
class Config:
    esp32: str = 'http://bath.local'
    data: Path = Path('data')
    backup: Path | None = None  # a second folder for the backups
    port: int = 8000
    password: str = ''  # for changes on the pages. Empty: nobody can change anything
    esp32_password: str = ''
    ntfy_channel: str = ''  # empty: no messages to your phone


def load(path: Path) -> Config:
    """ValueError if something in the file can't be right."""
    content = tomllib.loads(path.read_text(encoding='utf-8'))
    unknown = content.keys() - {f.name for f in fields(Config)}
    if unknown:
        raise ValueError(f'unknown setting: {", ".join(sorted(unknown))}')
    esp32 = content.get('esp32', Config.esp32)
    port = content.get('port', Config.port)
    data = content.get('data', str(Config.data))
    if not isinstance(esp32, str) or not esp32:
        raise ValueError('esp32 must be an address, such as "http://bath.local"')
    if not isinstance(data, str) or not data:
        raise ValueError('data must be the name of a folder')
    if type(port) is not int or not 0 < port < 65536:
        raise ValueError('port must be a number from 1 to 65535')
    passwords = {n: content.get(n, '') for n in ('password', 'esp32_password')}
    for name, value in passwords.items():
        if not isinstance(value, str) or 0 < len(value) < 8:
            raise ValueError(f'{name} must be a text with at least 8 characters, or ""')
    channel = content.get('ntfy_channel', '')
    if not isinstance(channel, str) or not re.fullmatch('[-_A-Za-z0-9]{0,64}', channel):
        raise ValueError('ntfy_channel can only have up to 64 letters, digits, - and _')
    backup = content.get('backup', '')
    if not isinstance(backup, str):
        raise ValueError('backup must be the name of a folder, or ""')
    return Config(
        esp32=(esp32 if '://' in esp32 else f'http://{esp32}').rstrip('/'),
        data=path.resolve().parent / data,
        backup=path.resolve().parent / backup if backup else None,
        port=port,
        ntfy_channel=channel,
        **passwords,
    )
