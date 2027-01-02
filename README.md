# Rotary Crystalizer

ESP32-based hot-plate temperature controller for a small crystallization system.

The project contains the firmware, the ESP32's own web page, and a [server](server/README.md) for your computer that keeps the log for good.

## Features

- ESP32 firmware with PID temperature control
- Rolling-window derivative smoothing for stable D-term behavior
- Asymmetric derivative gains for rising/falling temperature response
- Banded integrator so the integral term only learns near the setpoint
- Web UI served from LittleFS for live monitoring and setpoint control
- A log of about 9 hours in the ESP32's own flash, which survives restarts
- A web API for the log server and other programs

## Repository Layout

- `platformio.ini` - PlatformIO configuration for `esp32doit-devkit-v1`
- `partitions.csv` - how the ESP32's flash is divided. A change only takes effect with an upload over USB
- `src/` - Firmware source code
  - `main.cpp` - pins and start-up
  - `ControlTask.hpp/.cpp` - reads the probes, chooses the power and switches the relay in its own task
  - `WebApi.hpp/.cpp` - the page and the addresses under `/api`
  - `RestartLog.hpp/.cpp` - remembers why the board restarted
  - `LogStore.hpp/.cpp` - keeps every reading in the flash
  - `RunStore.hpp/.cpp` - keeps the controller, settings and recipe of the last 8 runs
  - `SmartPlug.hpp/.cpp` - keeps the hot plate's smart plug on, or cuts it
  - `Alerts.hpp/.cpp` - sends messages to your phone
  - `Updates.hpp/.cpp` - takes new firmware over Wi-Fi, and goes back if it doesn't work
  - `WiFiLink.hpp/.cpp` - connects to the Wi-Fi without waiting for it, and answers at `bath.local`
  - `ProbeBus.hpp/.cpp` - reads all probes once per second, keeps their roles and offsets
  - `Secrets.hpp` - excluded credentials and network secrets
  - `Secrets.example.hpp` - template for `Secrets.hpp`
- `lib/bathcore/` - the parts that decide something, in plain C++17 without Arduino
- `lib/controllers/` - your own controllers and the list of all of them
- `test/` - tests of `bathcore` that run on a PC
- `data/` - Web dashboard assets
  - `index.html` - dashboard UI
  - `style.css` - dashboard styling
  - `script.js` - live values and commands
- `tools/bath_log.py` - saves the ESP32's own log as CSV
- `tools/start_run.py` - starts a run from a simulator scenario file
- `server/` - collects the log on a computer. It has its own [README](server/README.md)
- `analyze/` - analysis tools and logs

## Setup

### 1. Fill in secrets

Copy `src/Secrets.example.hpp` to `src/Secrets.hpp` and fill in your Wi-Fi name and password, and a command password that you make up (at least 8 characters). `NTFY_CHANNEL` is for [alerts](#alerts) and can stay empty.

`src/Secrets.hpp` is excluded from Git in `.gitignore`, so your credentials stay local.

### 2. Build and upload firmware

Use PlatformIO from the project root:

```bash
pio run -e esp32doit-devkit-v1 --target upload
pio run -e esp32doit-devkit-v1 --target uploadfs
```

The second command uploads the web UI files to LittleFS. When `partitions.csv` has changed, or you update from a version without it, run both over USB once, because the areas in the flash have moved. The log starts again, and the probe roles and offsets stay.

Later versions can come [over Wi-Fi](#updates-over-wi-fi).

### 3. Access the dashboard

Open `http://bath.local` in a browser on the same Wi-Fi. If a device doesn't know that name (some Android phones don't), use the IP address from the serial console.

Everyone on the Wi-Fi can look at the page. Every change, including Stop, needs the command password from `Secrets.hpp`. Type it in the Control panel once; the browser remembers it. It travels unencrypted, so don't use a password you use elsewhere, and don't make the ESP32 reachable from the internet.

The dashboard provides:

- current temperature
- target temperature
- heating power
- the internal values of the controller
- the sensors, and the last restarts

### 4. Give each probe its role

The water, tote and room probes (DS18B20) share one data wire on GPIO 25, with one 4.7 kΩ resistor between that wire and 3V3.

In the Sensors panel of the dashboard, warm one probe in your hand to see which one it is, choose its role and press Save. **The heater stays off until a probe has the water role.** The ESP32 remembers the roles and offsets by each probe's own address, so it doesn't matter how they are plugged in.

If the water probe gives no good reading for 10 seconds, the heater goes off until it answers again.

## When the heater stops by itself

| What happened | What the ESP32 does |
| --- | --- |
| No good water reading for 10 seconds | Heater off until readings return |
| Water above 85 °C | Heater locked |
| Power at 50% or more for 10 minutes, and the water warmed by less than 1 °C | Heater locked |
| The controller returned an invalid number | Heater locked |
| 3 crashes within 10 minutes | Heater locked |
| The bath fell 0.5 °C below the recipe after cooling began | Run on hold, see below |
| Manual mode reached its temperature or time limit | Heater off |

A locked heater stays off until you press Reset on the page. Targets must be between 0 and 80 °C. A restart doesn't unlock it.

## The smart plug

A solid-state relay can fail stuck on, and then the firmware can't stop the heater. So plug the hot plate into a smart plug, and enter the plug's address on the page. It must be a Shelly of generation 2 or later, such as the Plug US Gen4, on the same Wi-Fi. In the Shelly app, set its state after a power cut to off, and don't give it a password.

Once a minute the ESP32 tells the plug to stay on for 15 more minutes. If the ESP32 or the Wi-Fi dies, or the water probe stops answering, the plug switches off by itself. If the heater gets locked, the ESP32 switches the plug off within a few seconds. While the plug is off, the heater waits and a run goes on afterwards.

Everything that depends on the brand is in `carryOut` in `src/SmartPlug.cpp`.

## Updates over Wi-Fi

After the first upload over USB, no cable is needed. Set the environment variable `BATH_PASSWORD` to the command password, then:

```bash
pio run -e wifi --target upload
pio run -e wifi --target uploadfs
```

In PowerShell the variable is set with `$env:BATH_PASSWORD = "..."`. The ESP32 connects back to the computer, so allow Python in the Windows firewall when it asks. From WSL this usually doesn't work, because the ESP32 can't reach it; use Windows itself.

**During a run, in manual mode and in the first minute after an update, the ESP32 doesn't answer,** and PlatformIO reports "No response". Stop the run first.

The flash holds two versions. New firmware is on trial until the control task, the log and the Wi-Fi have worked for 30 seconds. If it crashes or loses power before that, or doesn't manage it within 5 minutes, the ESP32 goes back to the previous version by itself. The ESP32 panel shows which version runs, and whether it went back. This doesn't protect the page's own files, but commands and updates work without the page.

## Without Wi-Fi, and after a restart

Without a smart plug, the bath doesn't need Wi-Fi: it starts, keeps its temperature and watches its limits without it. The blue light blinks fast while there is no connection, and the ESP32 keeps trying.

After a restart or a power cut, a run goes on by itself. Once a minute and at every change, the ESP32 saves how far the recipe is and the average power, as an entry of the log. That spreads the writing over the log's whole 1 MB of flash, so nothing wears out. The recipe and the controller's settings are saved in the settings flash before the run starts. If that fails, the run doesn't start. How long the board was off is only known once the time has arrived over Wi-Fi. Until then the target stays where it was, and after that the recipe is where it would have been without the interruption. If there is no time after 10 minutes, the recipe goes on from where it stopped.

Manual mode doesn't come back after a restart: the heater stays off. A locked heater stays locked. If the board crashes 3 times within 10 minutes, the heater gets locked too. If the control task hangs for 10 seconds, a watchdog restarts the board.

The ESP32 panel on the page lists the last 10 restarts with their reason, how long the board had been running and its lowest free memory. After a crash these are exact to the second. After a power cut they come from a note that is saved every 10 minutes. The chip can't tell a power cut from the reset button or an upload.

## Holds

If the bath falls too far below the recipe, for example after a power cut, heating it up again would dissolve a part of the crystal. So the ESP32 then keeps the bath at the temperature it has, stops the recipe's clock and sends an alert. It waits until you choose on the page:

- **Continue from here:** skips the part of the recipe that is warmer than the bath, and goes on cooling.
- **Reheat:** warms up to where the recipe stopped, at up to 10 °C/h, and goes on from there.
- **End run:** heater off.

The rule applies from the moment the recipe's target begins to fall. Before that there is no crystal yet, so a cold bath simply heats. It is suspended while the target rises. The limit is 0.5 °C, and a run can set another one with `hold_below_C`; 80 means never. **Hold** does the same by hand.

## Alerts

The ESP32 sends messages to your phone through [ntfy.sh](https://ntfy.sh), without the log server. Install the ntfy app, make up a long random channel name, subscribe to it in the app, and write it into `src/Secrets.hpp` as `NTFY_CHANNEL`. Anyone who knows the name can read the messages, so keep it out of Git. **Send a test** on the page shows whether it works.

You hear about a hold, a locked heater, a water probe that is silent for a minute, a hot plate without power for 5 minutes, and a restart during a run. Without internet the last 10 messages wait, but a restart loses them. If the ESP32 itself is dead, or the Wi-Fi, no message can come.

## Recipes

A run follows one temperature, or a recipe of steps, ramps and holds with the same meaning as in the simulator. To start one from a simulator scenario file:

```bash
python3 tools/start_run.py path/to/scenario.toml [host]
```

The recipe follows the clock: a ramp starts on time even if the bath isn't there yet. After its end, the last temperature holds until you press Stop. A recipe can have 64 segments and take 2000 hours. Curves that the segments can't describe can be given as points, see `run_json.hpp`.

## Controllers

The PID is `engine/controllers/firmware_pid.cpp` in the crystal-bath-sim repository, the same file the simulator uses. `platformio.ini` names the exact commit. `bang_bang` is there too. Each run names its controller and settings; without them it gets the PID with the defaults from `lib/controllers/src/controller_list.cpp`. That file also says how to add your own controller. The settings can be changed during a run, but not the controller.

Every reading in the log has 6 bytes for the controller's internal values, called `controller_data`. A table in the same file says how a controller divides them: a name, a type (`int8`, `int16`, `int32` or `float32`) and a scale for each value. The page shows the same values. A controller without a table leaves the bytes empty. If you change a table, the values of older runs can't be read any more, so save the log before you upload.

## Logging

The ESP32 keeps every reading of about the last 9 hours in its own flash, whether or not anything is connected, and also through a restart or a power cut. A power cut costs at most the entry that was being written. If nobody has fetched the log for 3 hours, it keeps one reading in 10 seconds, so it lasts for more than 2 days in all.

The [server](server/README.md) collects the log by itself. To save it as a CSV file without the server:

```bash
python3 tools/bath_log.py [host] [file.csv]
python3 tools/bath_log.py --follow
```

The host is `http://bath.local` unless you give another one. With `--follow`, new readings are added to the file until you press Ctrl+C. If the computer sleeps or the Wi-Fi fails meanwhile, the missing readings are fetched afterwards.

Times from before the clock was set over the internet are worked out afterwards; without internet since the start, they stay empty. All temperatures include the offset. If the water probe doesn't answer, `sensor_valid` is 0 and `temperature` repeats the last good reading. After the columns that are always there come the controller's values, such as `p_term`. They are empty if the ESP32 no longer knows the run or its controller has another table now.

The log only has what happens over time. What describes a run is saved separately, for the last 8 runs: the controller, its settings, the recipe and the start time. `bath_log.py` prints it. If a setting is changed during a run, the log has an entry with the old and the new value.

In `lib/bathcore`, `log_entry.hpp` describes the 32 bytes of an entry, and `run_record.hpp` what is saved about a run.

## Web API

| Address | What it does |
| --- | --- |
| `GET /api/status` | Everything about this moment |
| `GET /api/log?after=N` | A line of JSON with the log's name, the controllers' tables and the runs. Then all entries after number N, 32 bytes each |
| `GET /api/probes`, `GET /api/restarts` | The sensors, and the last restarts |
| `GET /api/controllers` | The controllers, and their settings with limits |
| `GET /api/run` | The run that is going on, with its whole recipe |
| `POST /api/run` | `{"target": 45}` or a recipe, and the controller. See `run_json.hpp` |
| `POST /api/run/settings` | `{"Kp": 0.12}`, for the run that is going on |
| `POST /api/manual` | `{"power": 0.5, "max_temperature": 60, "minutes": 30}` |
| `POST /api/stop`, `POST /api/fault/reset` | Heater off, and unlock the heater after a fault |
| `POST /api/run/hold`, `POST /api/run/continue` | Stop the recipe's clock, and go on from the present temperature |
| `POST /api/run/reheat` | `{"rate_C_per_h": 2}`: warm up to where the recipe stopped, then go on |
| `POST /api/alerts/test` | Sends a test message |
| `POST /api/plug` | `{"address": "192.168.1.50"}`, or an empty address for no plug |
| `POST /api/probes` | `{"address": "28...", "role": "water", "offset": 0.1}` |

Every POST needs the password in the header `X-Password`, with special characters written as `%xx`. If the ESP32 refuses something, the answer says why.

## Tuning notes

The PID controller is tuned for a hot-plate/water system with a relatively slow thermal response. Important design decisions include:

- `Kp` times the integral band (0.1 × 3 °C = 30%) must be more than the power that holds the target. In the simulator 80 °C needs up to 29%. With a smaller `Kp` the water stops warming before the integral starts, and stays about 3 °C too cold.
- `Ki` only integrates inside a band around the setpoint to avoid windup during warm-up.
- The two `Kd` values are separate to reflect the asymmetry between heating and cooling.
- The derivative term is estimated over a rolling 30-second window.
- These settings come from the simulator, where they reach 35, 60 and 80 °C with at most 0.6 °C overshoot. They haven't been tried on the real bath yet.

## Notes

- `src/Secrets.hpp` is intentionally ignored by Git; do not commit your Wi-Fi credentials.

## Development

- Run the PC tests with `pio test -e native`. They need no board, but on Windows they need a C++ compiler (g++) on the PATH
- GitHub runs those tests and a full build for every pull request, and reports the firmware size
- All library versions are fixed in `platformio.ini`; change them there
- Add new web UI features in `data/script.js` and `data/index.html`
- Tune the PID in `lib/controllers/src/controller_list.cpp`. Try new values in the simulator first

## License

This repository does not include a license file. Add one if you want to make the project reusable by others.
