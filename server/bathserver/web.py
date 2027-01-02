"""The pages, and the addresses under /api that they use. Nothing here changes anything yet."""

from contextlib import asynccontextmanager
from datetime import datetime
from pathlib import Path

from fastapi import FastAPI, HTTPException
from fastapi.responses import StreamingResponse
from fastapi.staticfiles import StaticFiles

from . import export


def _file(text, name):
    return StreamingResponse(
        text,
        media_type='text/csv',
        headers={'Content-Disposition': f'attachment; filename="{name}"'},
    )


def make_app(store, collector, background=()):
    @asynccontextmanager
    async def lifespan(_):
        for task in background:
            task.start()
        yield
        for task in background:
            task.stop()

    app = FastAPI(title='Crystallizer', lifespan=lifespan)

    @app.get('/api/collector')
    def collector_state():
        return collector.state()

    @app.get('/api/runs')
    def runs():
        return store.runs()

    @app.get('/api/runs/{id}.csv')
    def run_csv(id: int):
        run = store.run(id)
        if run is None:
            raise HTTPException(404, 'There is no such run')
        started = f'{datetime.fromtimestamp(run["start"]):_%Y-%m-%d_%H-%M}' if run['start'] else ''
        return _file(export.run_csv(store, run), f'run_{run["number"]}{started}.csv')

    @app.get('/api/readings.csv')
    def readings_csv(start: datetime, end: datetime):
        """Times without a zone are in the zone of this computer."""
        if start.timestamp() > end.timestamp():
            raise HTTPException(400, 'The start must be before the end')
        text = export.time_csv(store, int(start.timestamp()), int(end.timestamp()))
        return _file(text, f'bath_{start:%Y-%m-%d_%H-%M}.csv')

    app.mount('/', StaticFiles(directory=Path(__file__).parent / 'static', html=True))
    return app
