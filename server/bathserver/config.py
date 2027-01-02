"""Reads bath.toml."""

import tomllib
from dataclasses import dataclass, fields
from pathlib import Path


@dataclass(frozen=True)
class Config:
    esp32: str = 'http://bath.local'
    data: Path = Path('data')
    port: int = 8000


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
    return Config(
        esp32=(esp32 if '://' in esp32 else f'http://{esp32}').rstrip('/'),
        data=path.resolve().parent / data,
        port=port,
    )
