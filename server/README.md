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

To start and control runs from the pages, enter two passwords in `bath.toml`:

- `password` is for the pages. Make one up. Your browser asks for it at the first change and then remembers it. Everyone on the home network can look without it.
- `esp32_password` is the command password from `src/Secrets.hpp`. It never leaves the server, except to the ESP32.

The passwords travel over your Wi-Fi without encryption, so don't use one that you use elsewhere.

If the ESP32 isn't found, write its address instead of `bath.local` in `bath.toml`. That file and the folder `data` stay out of Git.

## Let it start with the computer

First start it by hand once, as above, and open the page from your phone. That way Windows asks about the firewall, which it can't do for a server in the background. Stop it with Ctrl+C, then:

```bash
uv run bathserver --install
```

- **Windows:** open PowerShell with "Run as administrator" for this. It makes a task for the Task Scheduler that starts with Windows, before anyone logs in, and without a window. A PC that sleeps collects nothing, so turn off sleep in the Windows power settings during a run.
- **Linux, Raspberry Pi:** it makes a systemd service for your user, without sudo.

If the server ever crashes, it is started again within about a minute. Its messages are in `data/server.log`. The Settings page shows since when it has been running, and when it last collected the log and made a backup.

After a change in `bath.toml`, run `uv run bathserver --install` again. To stop the server and no longer start it, run `uv run bathserver --uninstall`. The data stays.

**Update:**

```bash
uv run bathserver --uninstall
git pull
uv run bathserver --install
```

The ESP32 keeps the log meanwhile, and a run goes on.

## Backups

Once a day the server copies the database into `data/backups`, and it keeps the last 14 copies. That helps against a damaged file, but not against a broken drive. For that, write a folder on another drive into `bath.toml` as `backup`. It gets the same copies. If the drive isn't connected, the Settings page says so, and the server tries again every hour.

**Go back to a backup:** run `uv run bathserver --uninstall`, rename `data/bath.db`, and delete `data/bath.db-wal` and `data/bath.db-shm` if they are there. Copy the backup to `data/bath.db`, and install again. The server then asks the ESP32 for everything after the backup that it still has.

**Move to another computer:** uninstall the server on the old one, so that only one of them sends alerts. Copy `bath.toml` and the folder `data` into `server/` on the new one, and install it there.

## Try it without the ESP32

```bash
uv run python tests/fake_esp32.py --speed 60
```

This pretends to be the ESP32, 60 times as fast as real time. In a second terminal, make a file `data/try.toml`:

```toml
esp32 = "http://localhost:8001"
data = "try"
password = "try it out"
esp32_password = "fake password"
```

Then start `uv run bathserver data/try.toml`. Its database stays apart from the real one.

## The pages

- **Live:** the present values, and plots of the last hours or of the run that is going on. The ESP32 is only asked for these while someone has the page open. The buttons hold, continue, reheat and end the run. Settings of the controller can be changed during a run, and so can the target if the run has only one.
- **New run:** put a recipe together from steps, ramps and holds, take one temperature, or open a scenario file of the simulator. Pick a controller and its settings. Recipes and settings can be saved for the next time. **Check** looks at the probes, the plug and the log before you can start. Only what the ESP32 would refuse keeps you from starting.
- **Manual:** a fixed heater power, with a temperature limit and a time limit.
- **Past runs:** tick one run to see its plots, its recipe and settings, and what happened, such as restarts, holds and changed settings. Tick several to lay them over each other, each from its own start. Any time between two dates can be shown too, also without a run. Each run has a name and a run sheet for the salt, masses, lids and notes, which you can fill in at any time.
- **Settings:** which probe is which, the smart plug's address, the alerts and a test of them, and the state of the server and its backups.

Drag in a plot to zoom, drag with the right button or with Shift to move, and double-click to see everything again. This is the same as in the simulator. The dotted lines are the events of the list. A curve has about 1,500 points at most. When there are more readings, each step keeps its lowest and highest value, so a short spike stays visible, and zooming in loads finer steps. Nothing is averaged.

If a command gets no answer, it may still have arrived. The page says so, and the Live page shows what is true.

## Alerts

The ESP32 sends the urgent messages to your phone itself: a hold, a locked heater, a silent probe, a hot plate without power and a restart. The server adds what the ESP32 can't know:

- **The ESP32 doesn't answer,** or its log can't be stored, for 5 minutes. It is marked as urgent if a run was going on. Another message comes when it works again.
- **The recipe is finished.** The bath keeps its last temperature until you end the run.
- **Readings were lost,** because the server was off for too long.

Write your channel into `bath.toml` as `ntfy_channel`. It can be the same as `NTFY_CHANNEL` in the firmware; its README explains how to make one up. **Send a test** on the Settings page shows whether it works, and the last 20 messages are listed there.

Each message comes once, also if the server restarts. Without internet they wait for up to a day. If this computer is off or asleep, nobody tells you about a silent ESP32.

## The CSV files

The columns are the same as those of `tools/bath_log.py`, and `heater_watts` from the smart plug at the end. That is what the whole hot plate takes, with its stirrer. It is empty if the plug didn't answer in the 15 seconds before.

Readings whose time was never known are left out, because they can't be placed in a plot. That only happens if the ESP32 restarts and has no internet until its next restart. The database still has them.

"Readings lost" on the page means that the ESP32 had overwritten entries before the server came back.

## How it works

Every 5 seconds the server asks for all entries after the last one it has. An answer is stored completely or not at all, so a crash costs nothing. Without an answer it waits longer each time, up to 30 seconds.

- `log_format.py`: what the ESP32 sends. `tools/bath_log.py` uses it too
- `device.py`: the requests to the ESP32 and the smart plug
- `control.py`: everything that needs the password. It passes commands on, and the ESP32 decides
- `recipes.py`: turns scenario files into recipes, and works out the curve for the preview
- `alerts.py`: what to report, and sending it through ntfy. Messages go through the database, so a restart neither forgets nor repeats one
- `backup.py`: the daily copies
- `autostart.py`: `--install` and `--uninstall`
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

GitHub runs them on Windows and Linux for every pull request. Only there, one more test installs the server for a moment and removes it again.
