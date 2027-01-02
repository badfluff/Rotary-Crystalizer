"""The addresses under /api that change something. All of them need the password.

The server only passes requests on. The ESP32 decides, and its reason for a no goes to the page.
"""

import asyncio
import hmac
import time
from typing import Annotated, Any, Literal
from urllib.parse import unquote

from fastapi import Body, Depends, Header, HTTPException
from pydantic import BaseModel, ConfigDict, Field

from . import recipes
from .device import Refused

# What the pages may ask the ESP32 for, and what they may ask it to do.
QUESTIONS = {'controllers', 'run', 'probes'}
COMMANDS = {
    'run/settings',
    'run/hold',
    'run/continue',
    'run/reheat',
    'stop',
    'manual',
    'fault/reset',
    'probes',
    'plug',
    'alerts/test',
}
NEAR_C = 2
COLLECTED_S = 60

Text = Annotated[str, Field(max_length=200)]
Mass = Annotated[float | None, Field(ge=0, le=100_000)]
Name = Annotated[str, Field(min_length=1, max_length=80)]
Json = Annotated[dict[str, Any], Body()]


class Sheet(BaseModel):
    """What you write down about a run. Everything can stay empty."""

    model_config = ConfigDict(extra='forbid')
    salt: Text = ''
    water_before_g: Mass = None
    water_after_g: Mass = None
    seed_g: Mass = None
    crystal_g: Mass = None
    beaker_lid: Literal['', 'on', 'off'] = ''
    tote_lid: Literal['', 'on', 'off'] = ''
    stirrer: Text = ''
    probe_depth: Text = ''
    notes: Annotated[str, Field(max_length=10_000)] = ''


class Description(BaseModel):
    name: Annotated[str, Field(max_length=80)] = ''
    sheet: Sheet = Sheet()


class Start(Description):
    run: dict[str, Any]


def _ask(action):
    """Does something with the ESP32, and turns its no into an answer for the page."""
    try:
        return action()
    except Refused as error:
        if error.code == 401:
            # Not 401 here: the password of the page was right.
            reason = "The ESP32 doesn't accept esp32_password from bath.toml"
            raise HTTPException(502, reason) from error
        raise HTTPException(error.code, error.reason) from error
    except (OSError, ValueError) as error:
        raise HTTPException(504, f"The ESP32 doesn't answer: {error}") from error


def _recipe(action):
    try:
        return action()
    except ValueError as error:
        raise HTTPException(400, str(error)) from error


def add_control(app, password, device, store, collector, live, sender, clock=time.time):
    async def check_password(x_password: Annotated[str, Header()] = ''):
        if not password:
            raise HTTPException(403, 'bath.toml has no password, so nothing can be changed here')
        if not hmac.compare_digest(unquote(x_password).encode(), password.encode()):
            if x_password:
                await asyncio.sleep(1)  # makes guessing slow
            raise HTTPException(401, 'Wrong password')

    locked = [Depends(check_password)]

    def command(name, content):
        try:
            _ask(lambda: device.post(name, content))
        except HTTPException as error:
            if error.status_code == 504:
                error.detail += '. It may have happened anyway, so look at the Live page'
            raise
        finally:
            live.forget()

    # --- The ESP32 ---

    @app.get('/api/esp32/{what}')
    def question(what: str):
        if what not in QUESTIONS:
            raise HTTPException(404)
        return _ask(lambda: device.get(what))

    @app.post('/api/esp32/{name:path}', dependencies=locked)
    def pass_on(name: str, content: Json):
        if name not in COMMANDS:
            raise HTTPException(404)
        command(name, content)

    @app.post('/api/target', dependencies=locked)
    def change_target(target: Annotated[float, Body(embed=True)]):
        """For a run that holds one temperature."""
        run = _ask(device.status).get('run')
        if not run or run['end_s'] > 0:
            # The ESP32 would start a new run with this.
            raise HTTPException(409, 'No run with a single target is going on')
        command('run', {'target': target})

    # --- Starting a run ---

    @app.post('/api/recipe')
    def preview(run: Json):
        return _recipe(lambda: recipes.preview(run))

    @app.post('/api/scenario')
    def scenario(text: Annotated[str, Body(embed=True)]):
        run = _recipe(lambda: recipes.from_scenario_text(text))
        _recipe(lambda: recipes.pieces(run))
        return run

    @app.post('/api/checks')
    def checks(run: Json):
        first_C = _recipe(lambda: recipes.preview(run))['first_C']
        live.forget()
        return start_checks(live.state(), collector.state(), first_C, clock())

    @app.post('/api/start', dependencies=locked)
    def start(wanted: Start):
        _recipe(lambda: recipes.pieces(wanted.run))
        store.expect_run(clock(), wanted.name.strip(), wanted.sheet.model_dump())
        try:
            command('run', wanted.run)
        except HTTPException as error:
            # Without an answer, the run may have started.
            if error.status_code != 504:
                store.expect_nothing()
            raise

    # --- Alerts of this server ---

    @app.get('/api/alerts')
    def alerts():
        return {**sender.state(), 'last': store.alerts(20)}

    @app.post('/api/alerts/test', dependencies=locked)
    def test_alert():
        problem = sender.test()
        if problem:
            raise HTTPException(502, problem)

    # --- The database ---

    @app.post('/api/runs/{id}', dependencies=locked)
    def describe(id: int, description: Description):
        if store.run(id) is None:
            raise HTTPException(404, 'There is no such run')
        store.describe_run(id, description.name.strip(), description.sheet.model_dump())

    @app.get('/api/saved/{kind}')
    def saved(kind: Literal['recipe', 'settings']):
        return store.saved(kind)

    @app.post('/api/saved/{kind}', dependencies=locked)
    def save(
        kind: Literal['recipe', 'settings'],
        name: Annotated[Name, Body()],
        content: Annotated[dict[str, Any] | None, Body()],
    ):
        """Without content, it is deleted."""
        store.save(kind, name.strip(), content)


def start_checks(live, collecting, first_C, now):
    """What to look at before a run starts. `needed`: the ESP32 would refuse without it."""
    status = live['status']
    result = []

    def check(ok, good, bad, needed=False):
        result.append({'ok': bool(ok), 'text': good if ok else bad, 'needed': needed})

    check(
        not live['problem'],
        'The ESP32 answers',
        f"The ESP32 doesn't answer: {live['problem']}",
        True,
    )
    if live['problem']:
        return result
    check(status['fault'] == 'none', 'The heater is not locked', 'The heater is locked', True)
    check(status['control_mode'] == 'idle' or status['fault'] != 'none', 'Nothing else is going on',
          'A run or manual mode is going on. Stop it first', not _manual(status))  # fmt: skip
    check(status['sensor_valid'], 'The water probe answers', "The water probe doesn't answer", True)
    for key, name in (('T_tote', 'tote'), ('T_room', 'room')):
        check(
            status[key] is not None, f'The {name} probe answers', f"The {name} probe doesn't answer"
        )
    plug = status.get('plug')
    if plug:
        problem = plug['problem'] or 'The smart plug is off'
        check(plug['powered'] and not plug['problem'], 'The smart plug answers', problem,
              not plug['powered'])  # fmt: skip
    else:
        check(False, '', 'There is no smart plug, so nothing can cut the power if the relay fails')
    last = collecting['last_answer']
    check(
        not collecting['problem'] and last is not None and now - last < COLLECTED_S,
        'The log is being collected',
        f"The log isn't being collected: {collecting['problem'] or 'no answer yet'}",
    )
    check(status['time'], 'The ESP32 knows the time',
          "The ESP32 doesn't know the time, so a power cut would delay the recipe")  # fmt: skip
    check(
        status['alerts']['configured'], 'Alerts are set up', 'Alerts are not set up in Secrets.hpp'
    )
    if status['sensor_valid']:
        water = status['temperature']
        check(
            abs(water - first_C) <= NEAR_C,
            f'The bath is near the first temperature, at {water:.1f} °C',
            f'The bath is at {water:.1f} °C and the recipe starts at {first_C:g} °C. '
            'The first step must be long enough to get there',
        )
    return result


def _manual(status):
    """The ESP32 accepts a run in manual mode, which then ends."""
    return status['control_mode'] == 'manual'
