# ESP32 IMU Recorder

[![View on GitHub](https://img.shields.io/badge/GitHub-Firmware-181717?logo=github&logoColor=white)](https://github.com/jacksalici/SmarterCanes/tree/main/Firmware)
[![Download folder](https://img.shields.io/badge/Download-Firmware_folder-blue?logo=github&logoColor=white)](https://minhaskamal.github.io/DownGit/#/home?url=https://github.com/jacksalici/SmarterCanes/tree/main/Firmware)
[![Back to project](https://img.shields.io/badge/%E2%86%90-Project_overview-lightgrey)](../README.md)

A firmware for recording 6-axis IMU data (accel + gyro) plus distance-to-ground/obstacle to SD card, with button-based session control, an LED that blinks while recording (and idle-heartbeats/solid-faults/gesture-signals otherwise), and a WiFi dashboard to download and clear recordings.

## Hardware

- **Lolin32 Lite** (ESP32): Main controller
- **ISM330DLC IMU** (I2C, SDA=GPIO26, SCL=GPIO25): 3-axis accelerometer + 3-axis gyroscope
- **Modulino Distance** (VL53L4CD, I2C — shared bus with the IMU, SDA=GPIO26, SCL=GPIO25, address `0x29`): time-of-flight distance sensor
- **microSD card module** (SPI, CS=GPIO5, SCK=GPIO18, MOSI=GPIO23, MISO=GPIO19): Data storage
- **Push button** (GPIO12, active-low with internal pull-up): Gesture control - click to start/mark, double-click/long-press to stop
- **Status LED** (GPIO32, through a series resistor to GND): 3 fast blinks on boot, then blinks once/sec while recording, a brief heartbeat flash every 30s while idle, solid on if a fault occurs (SD card/IMU stuck at boot, or an SD write failure mid-recording), a one-shot blink pattern after a button gesture (triple blink to confirm a stop, quick double blink to confirm an event mark)
  - Note: the Lolin32 Lite's onboard blue LED is hardwired to GPIO22 (active-low) — GPIO32 avoids sharing that pin.

## Architecture

Five-layer design:

1. **Button** (`Button.h/.cpp`): Non-blocking gesture detection
   - Debounce (30 ms), click/double-click/long-press (800 ms threshold)
   - Emits one event per `update()` call

2. **StatusLed** (`StatusLed.h/.cpp`): Non-blocking LED blinker
   - 3 fast blinks at boot; once-per-second blink while recording; a brief heartbeat flash every 30 s while idle
   - Solid on whenever a fault is active (SD write/open failure, or IMU/SD not responding at boot), regardless of active/idle state
   - `signal(Signal)` queues a one-shot pattern that preempts the idle/active visual: `StopBlink` (3 blinks) after a recording stops, `EventBlink` (2 quick blinks) after a mid-recording event mark — a fault still takes priority

3. **ImuRecorder** (`ImuRecorder.h/.cpp`): IMU + distance sampling + file management
   - Fixed 10 ms sample interval; samples are batched in a 2 KB RAM buffer and flushed to SD at most every 250 ms
   - A session is split into 30-second segment files, so an SD fault only costs the segment in progress
   - A failed write or file-open marks the segment dead and retries into a fresh one on a 500 ms backoff
   - Distance is read opportunistically (VL53L4CD updates slower than the sample rate); `-1` is written if no reading is available
   - `annotateEvent()` flags the next sampled row's `event` column instead of interrupting the recording
   - Auto-numbered sessions via index file (`/rec_index.txt`); on stop, every segment is renamed with the annotation suffix (`_ann-1.csv`, `_ann0.csv`, `_ann1.csv`)
   - Periodic flush (1 s) to bound data loss on power failure

4. **Dashboard** (`Dashboard.h/.cpp`): WiFi + NTP + web UI for offloading recordings
   - Connects to WiFi at boot using credentials read from `/.env` on the SD card; missing file or failed connection is non-fatal — the device keeps recording standalone
   - On connect, syncs time via NTP (`configTzTime`, Europe/Rome) so SD file timestamps are meaningful
   - Serves a single-page dashboard (`WebServer`, no auth) listing every recorded file, with per-file download, a streamed "Download all" `.zip`, and a two-step "Delete all"
   - Every route refuses (503) while recording, since a blocking HTTP request would otherwise stall the 10 ms sample loop

5. **Main** (`main.cpp`): Event loop
   - Single click: start recording if idle; if already recording, mark an event on the CSV instead (LED: quick double blink)
   - Double-click: stop with annotation 1 (LED: triple blink)
   - Long-press: stop with annotation 0 (LED: triple blink)

## Build & Deploy

`cane` is the default PlatformIO environment (see `platformio.ini`), so `-e cane` can be omitted below.

**Build:**
```bash
cd Firmware
pio run -e cane
```

**Upload:**
```bash
pio run -e cane -t upload
```

**Monitor serial output (115200 baud):**
```bash
pio device monitor -e cane -b 115200
```

**Clean build:**
```bash
pio run -e cane --target clean
pio run -e cane
```

## Power

See [POWER_ANALYSIS.md](POWER_ANALYSIS.md) for the component-by-component current budget, estimated
battery life per scenario, and power-saving opportunities not yet implemented.

## Dashboard

WiFi credentials are read from a plain-text file at the SD card root, `/.env` — not hardcoded, so they can be changed without reflashing. Create it on the card before inserting:

```
WIFI_SSID=YourNetworkName
WIFI_PASSWORD=YourPassword
```

(Blank lines and lines starting with `#` are ignored.) This file is excluded from the dashboard's file listing and from "Download all"/"Delete all" — it's never treated as a recording, and `/clear` never removes it.

If `/.env` is missing or has no `WIFI_SSID`, boot skips WiFi entirely (logged, non-fatal) and the device just records standalone.

On boot, the serial log shows the WiFi connect attempt and either the dashboard URL (`http://<ip>/`) on success, or a warning that it's continuing without the dashboard (recording still works normally either way).

Once connected, open that URL in a browser on the same network:
- `/` — lists every recorded session (name, size, timestamp) with a **Download** link each
- **Download all (.zip)** — streams every recorded session as a single uncompressed `.zip` (built on the fly, not buffered in RAM or written to the SD card)
- **Delete all recordings** — a confirmation page, then one button that wipes every session file and resets the session counter back to 0

The dashboard is unavailable (503) while a recording is in progress — stop the recording via the button first.

## Serial Output

Firmware logs all events with prefixes:
- `[Main]` — initialization, status
- `[Button]` — gesture detection
- `[Recorder]` — IMU/SD operations
- `[Dashboard]` — WiFi/NTP status

## CSV Format

See [Dataset/README.md](../Dataset/README.md) for the recording filename convention, the CSV column
layout, and the `annY` annotation.

## Live dashboard (`live`)

A separate PlatformIO environment, independent of the recorder (no SD logging), that streams the IMU over WiFi to a real-time plotting page and lets the push button drive recording sessions that the page captures:

```bash
pio run -e live -t upload
```

- **WiFi**: joins the network in `/.env` on the SD card (same file as above). If the card, the file or the network is unavailable, it starts its own access point **`SmartCane-Live`** (password `smartcane`, or `LIVE_AP_PASSWORD=...` in `/.env`, min. 8 chars) at `http://192.168.4.1`. Also announced as `http://smartcane.local` (mDNS). The ESP32 is 2.4 GHz only: a 5 GHz-only network shows up in the serial log as `wl_status 1` (SSID not found).
- **Sampling**: 100 Hz (10 ms) on a dedicated FreeRTOS task (`vTaskDelayUntil`), with the same sensor configuration as the recorder (ISM330DLC ODR 104 Hz, ±2 g, ±2000 dps; distance held at its last reading, `-1` if none). HTTP handling can never delay a sample; late wake-ups are counted as *overruns*. The six axes are read in one 12-byte I2C burst (~2 ms) instead of the driver's `Get_X_Axes()`/`Get_G_Axes()`, which issue one transaction per byte (~8 ms per sample, measured), using the same conversion as the driver so values are bit-identical to the recorder's. Measured over 120 s on the device: 100.000 Hz, Δt SD 0.27 ms, 0 overruns, 0 lost samples.
- **Transport**: HTTP polling, not a push stream, because the radio link can drop. The device keeps the last 1024 samples (~10.2 s) in a sequence-numbered ring buffer. The page asks for `/samples?since=<seq>` about every 100 ms, so after a dropout it resumes from the last sample it received. **An outage shorter than ~10 s loses no data**; anything longer loses only what was overwritten, which the page counts and draws as a break in the line, never interpolated.
- **Time axis**: the device's microsecond timestamps, not packet arrival times, so WiFi jitter does not distort the plotted signal.
- **Page**: accelerometer (g), gyroscope (°/s) and distance (mm) strip charts (5/10/30 s window, auto or full-scale y). A hover crosshair is shared across the charts. The page also shows per-channel window statistics (mean/SD/min/max, plus |a|) and link health: effective sample rate, Δt jitter, round-trip time, lost samples, RSSI and sampler overruns. Keys: Space = pause, M = mark. `/?win=30` opens with a 30 s window.
- **Recording, synced with the button**: the push button uses the recorder's gestures. A click starts a session, or marks an event while recording. A double-click stops with annotation 1, a long press with annotation 0. The page's **Start / Stop / Mark** buttons send the same commands (`POST /control`; a Stop from the page carries annotation −1). The recording state lives on the device, in the sampling task, so the button and every open page always agree. It travels in the stream as a per-sample `rec` flag plus start/stop/mark events anchored to sample sequence numbers, so after a reconnect the page resyncs exactly. The timeline shades recording sessions and draws numbered marks. When a session stops, the page downloads it as a CSV in the recorder's format (`t_ms,ax_mg,…,dist_mm,event`, with `event=1` on marked samples), so it can go straight into the Analyzer, and lists any lost samples. Nothing is written to SD: a session is captured only by a page that is open while it runs.
- **Status LED**: same meaning as in the recorder (the `StatusLed` class is shared): 3 blinks at boot, a short flash every 30 s while idle, one blink per second while recording, a quick double blink on a mark, a triple blink on stop, solid on only for a fault (IMU not responding). It does not indicate WiFi or page connections.
- **Mark timing**: a click is only recognised once the double-click window (350 ms) after release has expired. The mark is therefore placed on the sample taken when the button went down, using the interrupt timestamp, not on the sample current when the click is recognised. (The `cane` recorder flags the next sample after recognition, i.e. ~0.4 s or more after the press.)

HTTP API, for scripts (e.g. `curl http://smartcane.local/samples`):

| Route | Response |
|---|---|
| `GET /samples?since=<seq>&ev=<id>` | `#boot=<hex>,first=<seq>,next=<seq>,cap=1024,period_us=10000,overruns=<n>,acq_max_us=<us>,rssi=<dBm>,dist=<0\|1>,rec=<0\|1>,session=<n>,rec_start=<seq>,ev=<last event id>`, then one `!id,seq,type,session,ann` line per event with id > `ev` (type 1 start, 2 stop, 3 mark), then one row per sample: `seq,t_us,ax_mg,ay_mg,az_mg,gx_mdps,gy_mdps,gz_mdps,dist_mm,rec`. Pass the previous `next`/`ev` back. `first > since` means samples were lost. A changed `boot` means the device rebooted and `seq` and event ids restarted. |
| | `acq_max_us` is the longest single acquisition since the previous request. A session spans samples [start seq, stop seq). |
| `POST /control?cmd=start\|stop\|mark` | Same as the button gestures (stop → annotation −1); `202`, applied on the next sample |
| `GET /info` | JSON with the sensor configuration, buffer size, units and network mode |

The `live` and `cane` environments flash the same board: to go back to recording, run `pio run -e cane -t upload`.

## Related: `distance_test`

A separate, standalone project under `Firmware/src/distance_test/` — just the
Modulino Distance sensor, printing one reading per line for the Serial
Plotter, independent of the rest of this firmware. Useful for checking
sensor wiring/mounting without recording a full session:

```bash
pio run -e distance_test -t upload
```
