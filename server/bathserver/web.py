"""The pages, and the addresses under /api that only show something."""

import mimetypes
import time
from contextlib import asynccontextmanager
from datetime import datetime
from pathlib import Path

from fastapi import FastAPI, HTTPException
from fastapi.responses import FileResponse, StreamingResponse
from fastapi.staticfiles import StaticFiles

from . import export
from .curves import view

# Windows lets other programs change these, and a browser refuses a script of the wrong type.
mimetypes.add_type('text/javascript', '.js')
mimetypes.add_type('text/css', '.css')


STATIC = Path(__file__).parent / 'static'


def _file(text, name):
    return StreamingResponse(
        text,
        media_type='text/csv',
        headers={'Content-Disposition': f'attachment; filename="{name}"'},
    )


def make_app(store, collector, live, background=(), backups=None):
    @asynccontextmanager
    async def lifespan(_):
        for task in background:
            task.start()
        yield
        for task in background:
            task.stop()

    app = FastAPI(title='Crystallizer', lifespan=lifespan)

    def find(id):
        run = store.run(id)
        if run is None:
            raise HTTPException(404, 'There is no such run')
        return run

    @app.get('/api/collector')
    def collector_state():
        return collector.state()

    started = time.time()

    @app.get('/api/server')
    def server_state():
        return {
            'started': started,
            'database': {'file': str(store.path), 'bytes': store.path.stat().st_size},
            'collector': collector.state(),
            'backups': backups and backups.state(),
        }

    @app.get('/api/live')
    def live_state():
        return live.state()

    @app.get('/api/view')
    def curves(run: int | None = None, start: int | None = None, end: int | None = None):
        """Curves and events. Times are in seconds since 1970."""
        if run is None and (start is None or end is None):
            raise HTTPException(400, 'Give a run, or a start and an end')
        return view(store, None if run is None else find(run), start, end)

    @app.get('/api/runs')
    def runs():
        return store.runs()

    @app.get('/api/runs/{id}.csv')
    def run_csv(id: int):
        run = find(id)
        started = f'{datetime.fromtimestamp(run["start"]):_%Y-%m-%d_%H-%M}' if run['start'] else ''
        return _file(export.run_csv(store, run), f'run_{run["number"]}{started}.csv')

    @app.get('/api/readings.csv')
    def readings_csv(start: datetime, end: datetime):
        """Times without a zone are in the zone of this computer."""
        if start.timestamp() > end.timestamp():
            raise HTTPException(400, 'The start must be before the end')
        text = export.time_csv(store, int(start.timestamp()), int(end.timestamp()))
        return _file(text, f'bath_{start.astimezone():%Y-%m-%d_%H-%M}.csv')

    return app


def add_pages(app):
    """Last, because it takes every address that is left."""

    def page(name):
        return lambda: FileResponse(STATIC / f'{name}.html')

    for name in ('new', 'manual', 'runs', 'settings'):
        app.get(f'/{name}', include_in_schema=False)(page(name))
    app.mount('/', StaticFiles(directory=STATIC, html=True))
