"""Lets the system start the server with the computer, and again if it ever stops.

Windows: a task of the Task Scheduler. It runs without a window and before anyone logs in, which
only an administrator can set up. Linux: a service of systemd for your user, without sudo.
"""

import getpass
import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from xml.sax.saxutils import escape

TASK = 'Crystallizer log server'
SERVICE = 'bathserver.service'

# Without PT0S, Windows would stop the task after three days.
_TASK_XML = """<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <Triggers><BootTrigger><Enabled>true</Enabled></BootTrigger></Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>{user}</UserId>
      <LogonType>S4U</LogonType>
      <RunLevel>LeastPrivilege</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Priority>5</Priority>
    <RestartOnFailure><Interval>PT1M</Interval><Count>999</Count></RestartOnFailure>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>{python}</Command>
      <Arguments>-m bathserver "{config}"</Arguments>
      <WorkingDirectory>{folder}</WorkingDirectory>
    </Exec>
  </Actions>
</Task>
"""

_UNIT = """[Unit]
Description=Log server of the crystallizer

[Service]
ExecStart="{python}" -m bathserver "{config}"
Restart=always
RestartSec=10

[Install]
WantedBy=default.target
"""


def task_xml(python, config, user):
    values = {'python': python, 'config': config, 'folder': Path(config).parent, 'user': user}
    return _TASK_XML.format(**{k: escape(str(v)) for k, v in values.items()})


def unit(python, config):
    # In a unit, % begins a placeholder and $ a variable.
    python, config = (str(v).replace('%', '%%').replace('$', '$$') for v in (python, config))
    return _UNIT.format(python=python, config=config)


def _run(*command):
    """Raises an OSError with what the command said."""
    options = {'stdin': subprocess.DEVNULL, 'capture_output': True, 'timeout': 60}
    try:
        result = subprocess.run(command, text=True, errors='replace', **options)
    except subprocess.TimeoutExpired as error:
        raise OSError(f'{" ".join(command)} did not finish') from error
    if result.returncode:
        said = (result.stderr or result.stdout).strip()
        raise OSError(f'{command[0]} failed: {said}')


def _unit_path():
    return Path.home() / '.config/systemd/user' / SERVICE


def _administrator():
    import ctypes

    return ctypes.windll.shell32.IsUserAnAdmin()


def _in_use(port):
    try:
        with socket.create_connection(('127.0.0.1', port), timeout=2):
            return True
    except OSError:
        return False


def _wait_until_free(port):
    """Windows takes a moment to stop a server."""
    for _ in range(30):
        if not _in_use(port):
            return
        time.sleep(1)
    raise OSError(f'another program uses port {port}, perhaps a server that you started by hand')


def install(config: Path, port: int):
    """Also starts the server now. If it is installed already, it is replaced and restarted."""
    config = config.resolve()
    uninstall()
    _wait_until_free(port)
    if sys.platform == 'win32':
        user = f'{os.environ["USERDOMAIN"]}\\{os.environ["USERNAME"]}'
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / 'task.xml'
            file.write_text(task_xml(sys.executable, config, user), encoding='utf-16')
            _run('schtasks', '/create', '/tn', TASK, '/xml', str(file))
        _run('schtasks', '/run', '/tn', TASK)
    else:
        _unit_path().parent.mkdir(parents=True, exist_ok=True)
        _unit_path().write_text(unit(sys.executable, config), encoding='utf-8')
        _run('systemctl', '--user', 'daemon-reload')
        _run('systemctl', '--user', 'enable', '--now', SERVICE)
        # Otherwise the services of a user only run while that user is logged in.
        _run('loginctl', 'enable-linger', getpass.getuser())


def uninstall():
    """Also stops the server. Returns whether there was something to remove."""
    if sys.platform == 'win32':
        if not _administrator():
            raise OSError('open PowerShell with "Run as administrator" for this')
        try:
            _run('schtasks', '/query', '/tn', TASK)
        except OSError:
            return False
        _run('schtasks', '/end', '/tn', TASK)
        _run('schtasks', '/delete', '/tn', TASK, '/f')
        return True
    if not _unit_path().exists():
        return False
    _run('systemctl', '--user', 'disable', '--now', SERVICE)
    _unit_path().unlink()
    _run('systemctl', '--user', 'daemon-reload')
    return True
