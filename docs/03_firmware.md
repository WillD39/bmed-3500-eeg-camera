# 3. Firmware: the four board programs

The board runs **one program at a time**. Each program is a PlatformIO
**environment** in `platformio.ini`:

| Environment | Code | Stage | Use it when | Commands |
|---|---|---|---|---|
| `env:eeg_test` | `src/stage6_eeg_test/` | 6 | Testing the amp boards on the bench or on a head | single letters |
| `env:stream` | `src/stage7_eeg_stream/` | 7 | Recording with the stress-study app or Capture mode (Phase 1) | words + Enter |
| `env:live_stress` | `src/stage8_live_stress/` + `src/camera_common/` | 8 | The finished device: camera + live stress detection (Phase 2) | words + Enter |
| `env:camera` | `src/stage5_main/` + `src/camera_common/` | 5 | Testing or tuning the camera without any EEG | single letters |

All four share `include/hardware_config.h` (pins, sample rate, divider,
`AMP_GAIN`) and the filters in `include/`. The camera code (`src/camera_common/`)
is shared by `env:camera` and `env:live_stress`.

## Picking a program

**In VS Code (PlatformIO extension):**

1. In the **blue bar at the bottom**, click the environment box. It reads
   `Default (BMED3500_Project)` or `env:... (BMED3500_Project)`.
2. Pick the environment from the list at the top of the window, e.g.
   `env:stream`.
3. Click **Upload** (the → arrow in the blue bar), then **Serial Monitor**
   (the plug icon). Both now act on the picked program only.

"Default" means `default_envs` in `platformio.ini`, which is `live_stress`.

**From a terminal** (the PlatformIO terminal, or any terminal where `pio` works):

```
pio run -e stream                       build only
pio run -e stream -t upload             build + upload
pio run -e stream -t upload -t monitor  build + upload + open the Serial Monitor
pio run -e camera -e eeg_test -e stream -e live_stress    build all four (no upload)
```

Each environment keeps its own build folder (`.pio/build/<env>/`), so switching
back and forth is fast after the first build. The first build of `env:camera`
or `env:live_stress` downloads ArduinoJson, and of `env:eeg_test` arduinoFFT,
so it needs internet once.

**Only one program can use the USB port at a time:** close the Serial Monitor,
Teleplot, the live plot page or the stress-study app before uploading.

> **Missed the start-up messages?** The XIAO uses native USB, so anything it
> prints before the monitor opens is lost. eeg_test: type `h` · stream: type
> `info` + Enter · live_stress: `s` + Enter · camera: `s` (RECORDING) or `i`
> (BROWSER) · or press RESET.

---

## env:eeg_test (Stage 6): amp test bench

Tests the two amp boards on their own. No camera, SD card or WiFi. It samples
exactly like the other EEG programs: the ADC reads each channel 2000 times per
second, an 80 Hz anti-aliasing filter runs, and every 8th value is kept, which
gives **250 samples/s** per channel (see [09_decisions.md](09_decisions.md#oversampling-x8-with-an-80-hz-low-pass)).

At start-up it prints the first reading of each pin (with amp boards
connected and the amp switch on, expect about 1650 mV), then the menu. **It prints nothing more until
you type a command** (a reminder every 15 s).

| Type | What it does |
|---|---|
| `p` | **PLOT**: both channels for a serial plotter (Teleplot), mV with the DC average subtracted |
| `f` | **FREQUENCY**: every 0.5 s, band powers (µV²), relative powers, beta/alpha and peak frequency of the last 2 s, plus a signal check (`OK`, `!! FLAT LINE`, `!! SATURATED HIGH`, `!! AT 0 V`, `!! STRONG 60 Hz NOISE`) |
| `n` | **NOISE TEST**: records 10 s, then prints RMS and peak-to-peak noise (mV at the ADC and µV at the electrodes) |
| `x` | stops the output |
| `g` | **FAKE SIGNAL** on/off: 1670 mV + a 10 Hz sine (30 mV CH1, 15 mV CH2) + noise, instead of the pins |
| `s` | fake sine 10 Hz ↔ 20 Hz |
| `h` | the menu again, with the measured sample rate, lost samples and the level of each pin |
| `b 0.5 40 4 60` + Enter | **FILTER** for plot mode: band-pass low Hz, high Hz, order (0 = off), optional notch Hz |

**Quick self-test without amp boards:** `g`, then `f`. After 2 s: alpha is
about 114 µV² on CH1 and 28 µV² on CH2, more than 90% relative, peak 10.0 Hz
(the fake sine is defined in mV at the pin, so its µV follow `TOTAL_GAIN`).
`s` moves it to beta (peak 20.0 Hz). `n` gives about 21.8 mV / 11.7 mV RMS.
`g` again goes back to the real pins.

**Noise test (`n`):** hold the input at a fixed voltage, either
- **ADC only:** amp disconnected, the pin on a steady voltage below 3.1 V (an
  AA battery: + to A0/A1, − to GND), or
- **whole chain:** amp connected with its **inputs shorted together**.

The **RMS noise at the electrodes** is the smallest EEG the system can see.
Scalp EEG is tens of µV, so you want the noise well below that. Readings are
whole mV, so the smallest step is 0.50 µV at the electrodes (1000 / `TOTAL_GAIN`).

**Plot with Teleplot** (VS Code extension `alexnesnes.teleplot`): close the
Serial Monitor, open Teleplot from the status bar, pick the COM port, 115200,
**Open**, then send `p`. Graphs `CH1_mV`/`CH2_mV` appear (with the filter on, also
`CH1_filt_mV`/`CH2_filt_mV`). Press **Clear** after a board restart, and
**Close** before uploading.

**Live plot page with filter sliders** (`tools/live_plot/`):
1. Upload env:eeg_test. Close the Serial Monitor and Teleplot.
2. Double-click `tools/live_plot/start_live_plot.bat` (or run it in the
   terminal). A black window opens (leave it open), then the page opens at
   `http://localhost:8765/stage6_live_plot.html` in **Chrome or Edge**.
3. **Connect to XIAO**, choose the XIAO's port. The page sends the filter and
   starts plot mode by itself.
4. Controls: band-pass on/off, 60 Hz notch, **Clean EEG** preset (0.5–40 Hz,
   order 4, notch), cutoff and order sliders, band presets, the board's
   letters as buttons, the view, and an **FFT** next to each plot.
5. **Disconnect** before uploading or opening another program on the port.
   Without a board: `http://localhost:8765/stage6_live_plot.html?demo`.

The page remembers your settings in the browser. Its notch width must match
`NOTCH_Q` in Stage 6 (both 10).

**Sleep switch:** turned off (D3 is tied to GND on the central board); see [02](02_hardware_and_wiring.md#sleep-switch-enveeg_test).

Settings: the top of `stage6_eeg_test.cpp` (plot, filter defaults, FFT,
checks, fake signal, sleep switch) and `include/hardware_config.h` (pins,
sampling, gain). All are listed in [07_settings_guide.md](07_settings_guide.md).

---

## env:stream (Stage 7): EEG to the laptop

Streams both channels to the stress-study app (and its Capture and Calibration
modes). It
samples exactly like Stage 6 and does no filtering after the anti-aliasing
low-pass, so the laptop gets the raw signal. No camera, SD card or WiFi.

Commands (the app sends them for you; to try them, type them in the Serial
Monitor and press Enter):

| Command | What it does |
|---|---|
| `start` | starts streaming; `sample_index` starts again at 0 |
| `stop` | stops streaming |
| `info` | one line of JSON: firmware, version, sample rate, pins, electrodes, divider ratio, gains, streaming/fake on or off |
| `fake` (`fake on`, `fake off`) | made-up EEG instead of the pins: 1/f background + alpha (~10 Hz) + some beta |
| `fake_stress on` / `off` | fake signal only: half the alpha, twice the beta, like stress |
| `help` | lists the commands |

While streaming, one line per sample, 250 per second:

```
1234,1672.41,1658.03          sample_index, ch1 mV, ch2 mV
```

- Values are **mV at the ADC pin, DC level not removed** (about 1650 mV).
- `sample_index` comes from the hardware timer, so it goes up by exactly 1
  every 4 ms. **A lost sample is a missing number**, which the laptop sees.
- Every other line starts with `#` (messages, `# WARNING: ...`), except the
  answer to `info`, which starts with `{`. A line starting with a digit is
  always data.
- About 6 KB/s. The baud rate is ignored (native USB). An 8 KB buffer covers
  short pauses on the laptop's side.

Settings: the top of `stage7_eeg_stream.cpp` (firmware name, fake signal) and
`include/hardware_config.h`.

---

## env:live_stress (Stage 8): camera + live stress detection

The finished device: **env:camera's whole camera program, plus the stress
detector**. How the detector works is in [06_live_detection.md](06_live_detection.md).

At start-up: RECORDING mode (WiFi off), camera and SD card, then the EEG. A
5 s countdown, a 60 s baseline (one line per 4-s section), `DONE`, then one
line per second:

```
[EEG]   312.0 s  p=0.81 [########--] 2/3 high | Fp1 th +0.12 al -0.45 be +0.33 | Fp2 th +0.10 al -0.41 be +0.36
```

**Commands: type them and press Enter.**

| Command | What it does |
|---|---|
| `t` | trigger a camera event (like the BOOT or Trigger button) |
| `s` | status, including the EEG: phase, baseline, last probability, triggers, lost samples |
| `selftest` | runs the board's stress math on the test section from Python; **PASS/FAIL** with the largest differences |
| `rebaseline` | records a new 60 s baseline |
| `fake` (`fake on`, `fake off`) | fake EEG instead of the pins (starts a new baseline) |
| `fake_stress on` / `off` | fake EEG "stressed" (less alpha, more beta) / relaxed |
| `w`, `a`, `b`, `help` | BROWSER mode, BROWSER mode on the board's own WiFi, BOOT and Trigger button state, all commands |

BROWSER mode is the same as env:camera's (below), with no EEG.

**Saved per session** (`/session_NNN/` on the card):
- `events.csv`: `event, trigger_ms, source (button / serial / eeg), score, file_a … file_d`.
  A button press or `t` that the camera **ignored** (cooldown, or an event
  still saving) also gets a row, with no photos:
  `ignored,188182,button,1.00,cooldown,none,none,none` (`file_a` = the reason,
  `cooldown` or `busy`), so a wearer's button marks are never lost. Rows are
  added as they happen: sort by `trigger_ms`. Ignored EEG triggers get no row
  (`stress_log.csv` has every prediction).
- `event_NN_a … d.jpg`: 2 photos before + 2 after each trigger
- `stress_log.csv`: one row per baseline section and per prediction (see [06](06_live_detection.md#the-stress-log))

Settings: the top of `eeg_stress.cpp` (countdown, baseline length, trigger
rule, fake start), the camera settings as in env:camera, and the **model
itself in `include/stress_model.h`** (generated, never edited by hand).

---

## env:camera (Stage 5): the camera alone

Two modes, one at a time, so the SD card is never used by two tasks at once:

| Mode | What it does | WiFi |
|---|---|---|
| **RECORDING** (default) | a photo every 2 s into a 2-photo ring buffer in PSRAM; a trigger saves 2 photos before + 2 after, plus a line in `events.csv`; new triggers ignored for 10 s | **OFF** |
| **BROWSER** | a web page to browse/download/delete SD files and tune the camera; nothing is recorded | ON |

**RECORDING commands** (single letters): `t` trigger · `s` status · `w` switch to
BROWSER · `a` BROWSER on the board's own WiFi · `b` BOOT and Trigger button state.
Pressing **BOOT** or the central board's **Trigger** button (D4) also triggers. A fresh power-up, RESET or upload **always starts in
RECORDING** (`POWER_UP_ALWAYS_RECORDS`), so WiFi can't come on by surprise next
to the electrodes.

```
  time ──────────[a]──────[b]────TRIGGER────[c]──────[d]──────────▶
                 2–4 s    0–2 s    before    0–2 s    2–4 s after
```

**On the card:** every start makes `/session_001`, `/session_002`, … with
`events.csv` (`event, trigger_ms, file_a … file_d`) and `event_NN_a … d.jpg`.
`trigger_ms` = milliseconds since power-up. A photo that couldn't be saved says
`failed`; one that didn't exist yet (just after power-up) says `none`.

**BROWSER mode** (`w` or `a`): the board tries your home WiFi
(`include/wifi_secrets.h`, copied from `wifi_secrets_example.h`; 2.4 GHz only)
for 10 s, otherwise it makes its own network **`EEGCam`** (password `eegcam123`).
Open the address it prints (`http://192.168.4.1` on its own network, or the
printed IP / `http://eegcam.local` on home WiFi). Pages:
- **SD card files**: browse, view photos, download, delete one file/folder, or all session folders
- **Camera settings**: change a setting, **Take test photo**, **Save settings**
  (writes `/camera_settings.json`), **Return to recording mode**

BROWSER commands: `i` address again · `r` back to RECORDING · `a` switch to the
board's own network now · `b` BOOT and Trigger state.

**Camera settings (defaults):** VGA 640×480, JPEG quality 12 (lower = better),
brightness +1, contrast 0, saturation 0, auto exposure on (AE level +1), auto
gain on (ceiling 16×), auto white balance on (Auto), lens correction on, no
flip/mirror. Photos too dark or brownish: raise AE level, raise the gain
ceiling to 32×, set white balance mode to Home or Office, add light.

**Without an SD card** both camera programs keep running: events are printed
instead of saved (`[EVENT 01] NOT saved (no SD card)...`), the camera uses its
default settings, and the board looks for a card every 10 s. A card pushed
in gets a new session folder.

**The BOOT button** is watched every 5 ms in every mode and every press is
printed (`[BUTTON] B pressed (count 3) ...`). Type `b` while holding BOOT to see
`digitalRead(0) = 0 = LOW = pressed`. Don't hold BOOT while plugging in or
pressing RESET (that enters download mode).

**The Trigger button** (D4, on the central board) is watched the same way and
does the same thing (`[BUTTON] Trigger pressed (count 1) -> sending trigger to
the queue`; `source = button` in `events.csv`). At start-up the board prints
what D4 reads: `LOW` means the button is held or nothing pulls the pin up
(check the amp switch, which seems to feed the button's pull-up, and the wiring).
With the XIAO off the central board, D4 just reads HIGH (no false presses).

Settings: the top of `recording_mode.cpp` (photo interval, cooldown, ring size),
`stage5_main.cpp` (power-up mode, debounce), `src/camera_common/camera.cpp`
(warm-up, default camera settings) and `browser_mode.cpp` (WiFi, access point).

---

## Rules every program follows

- **WiFi is off in RECORDING mode** (camera, live_stress) and never used by
  eeg_test or stream: the radio adds noise to the EEG.
- **Only one task writes to the SD card** (the camera task in RECORDING mode,
  loop() in BROWSER mode). Stage 8's EEG task hands its log lines to the
  camera task through a queue.
- Sampling uses a hardware timer, so the sample numbers come from time, not
  from a counter: a lost sample leaves a gap you can see.

Next: [04_stress_app.md](04_stress_app.md).
