# Log server

Collects the ESP32's log, keeps it for good in a database, shows it as plots, and gives it back as CSV files that the simulator opens. The ESP32 doesn't need it to finish a run. If the server was off, it fetches what it missed: everything from the last 9 hours, or from more than 2 days if nobody collected the log in between.

## Start it

You need [uv](https://docs.astral.sh/uv/getting-started/installation/), which also brings the right Python. On Windows, use PowerShell and not WSL, because other devices can't easily reach a server in WSL.

```bash
cd server
cp bath.example.toml bath.toml
uv run bathserver
```

Then open `http://localhost:8000`. For your phone, use the computer's address instead of `localhost`, and allow Python in the Windows firewall, for private networks only. Everyone on the home network can look at the page. Don't make it reachable from the internet.

If the ESP32 isn't found, write its address instead of `bath.local` in `bath.toml`. That file and the folder `data` stay out of Git.

## Try it without the ESP32

```bash
uv run python tests/fake_esp32.py --speed 60
```

This pretends to be the ESP32 with a run going on, 60 times as fast as real time. In a second terminal, make a file `data/try.toml` with the lines `esp32 = "http://localhost:8001"` and `data = "try"`, and start `uv run bathserver data/try.toml`. Its database stays apart from the real one.

## The pages

- **Live:** the present values, and plots of the last hours or of the run that is going on. The ESP32 is only asked for these while someone has the page open.
- **Past runs:** tick one run to see its plots, its recipe and settings, and what happened, such as restarts, holds and changed settings. Tick several to lay them over each other, each from its own start. Any time between two dates can be shown too, also without a run.

Drag in a plot to zoom, drag with the right button or with Shift to move, and double-click to see everything again. This is the same as in the simulator. The dotted lines are the events of the list. A curve has about 1,500 points at most. When there are more readings, each step keeps its lowest and highest value, so a short spike stays visible, and zooming in loads finer steps. Nothing is averaged.

## The CSV files

The columns are the same as those of `tools/bath_log.py`, and `heater_watts` from the smart plug at the end. That is what the whole hot plate takes, with its stirrer. It is empty if the plug didn't answer in the 15 seconds before.

Readings whose time was never known are left out, because they can't be placed in a plot. That only happens if the ESP32 restarts and has no internet until its next restart. The database still has them.

"Readings lost" on the page means that the ESP32 had overwritten entries before the server came back.

## How it works

Every 5 seconds the server asks for all entries after the last one it has. An answer is stored completely or not at all, so a crash costs nothing. Without an answer it waits longer each time, up to 30 seconds.

- `log_format.py`: what the ESP32 sends. `tools/bath_log.py` uses it too
- `device.py`: the requests to the ESP32 and the smart plug
- `collector.py`: when to ask, and what to do if there is no answer
- `store.py`: the database, one SQLite file. Its tables are explained at the top
- `export.py`: CSV files
- `curves.py`: the plots' curves and the list of events
- `web.py`, `static/`: the pages. The plots are drawn by [uPlot](https://github.com/leeoniya/uPlot), which is in `static/vendor/`
- `config.py`: reads `bath.toml`

Three days at full rate take about 19 MB. Nothing is deleted.

## Tests

```bash
uv run pytest
uv run ruff check .
uv run ruff format .
```

GitHub runs them on Windows and Linux for every pull request.
