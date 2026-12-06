# 10. Troubleshooting

Find the program or part, then the symptom.

## Uploading and the USB port

| Problem | Fix |
|---|---|
| Upload fails / "No serial data received" / port not found | Bootloader mode: hold **BOOT**, press and release **RESET** (or plug in USB while holding BOOT), release BOOT, upload again, then press **RESET**. |
| "Access is denied" / "Could not open COM3" / the port is busy | Only one program can use the port: close the Serial Monitor, Teleplot, the live plot page (**Disconnect**) or the stress app, then try again. |
| The board doesn't start after holding BOOT | Holding BOOT during a reset enters download mode. Only press BOOT as a trigger *after* the program runs. |
| Opening the monitor resets the board / "waiting for download" | Add `monitor_rts = 0` and `monitor_dtr = 0` under `[env]` in `platformio.ini`. |
| Random "permission denied" / "file in use" build errors | The project is in **OneDrive**: pause syncing, or move the project outside OneDrive (e.g. `C:\Projects\`). |
| Build: `ArduinoJson.h` / `arduinoFFT.h: No such file or directory` | PlatformIO couldn't download the library: connect to the internet and build again. |
| The wrong program is on the board | Check the environment box in the bottom bar before clicking Upload ("Default" = live_stress). |
| The Serial Monitor shows nothing after the upload | The start-up text was printed before the monitor opened: see the "Missed the start-up messages?" note in [03](03_firmware.md#picking-a-program). |
| env:eeg_test: no serial port at all (the board's LEDs are on, nothing in Device Manager → Ports) | An env:eeg_test from **before 2026-11-19** is asleep: its sleep switch reads D3, which the central board ties to GND. Upload the current env:eeg_test (sleep switch turned off): take the XIAO off the central board and upload, or hold BOOT while plugging in USB, upload, then press RESET. |

## Signal problems

| What you see | Meaning | Fix |
|---|---|---|
| A channel reads about **0 mV** (`h` in eeg_test, or FLAT/AT 0 V) | the amp output doesn't reach the pin, or the amp has no power | check the amp switch, the wire from the amp output to A0/A1, the GND wire, and the amp's power |
| About **1650 mV but flat** | the amp is powered but no signal gets through | inputs shorted, a gain stage not working, electrode off |
| Stuck at **~3100 mV or 0 mV**, or clipped tops | the amp output hits a rail | wait 10–30 s after connecting electrodes; check for a loose electrode, big movement, or a wrong reference voltage (the resting level should be 1.65 V, half the 3.3 V supply) |
| A thick fuzzy band / `STRONG 60 Hz` | mains hum | re-gel/clean the skin, connect the reference electrode, connect the GND wire, **unplug the laptop charger**, twist the leads, move away from power cords |
| A steady 10 Hz peak that doesn't change with eyes open/closed | folded mains hum (240 Hz → 10 Hz) | oversampling is on by default (`OVERSAMPLE_FACTOR` = 8); real alpha comes and goes with the eyes |
| A test tone also appears at **60 Hz minus its frequency** | the analog front end mixing with hum (not sampling) | software can't remove it inside the band: less hum at the input (battery, short twisted leads, generator ground to circuit ground), realistic test-signal sizes |
| A slowly wandering line, big delta | movement, sweat, electrode shifting | sit still, check contact |
| Big slow spikes at blinks | normal at Fp1/Fp2 | blink normally; those sections are rejected |
| µV numbers ~5× too small or too big | the gain setting doesn't match the amp | measure the gain with the app's Calibration mode, **Save gains**, paste the printed `AMP_GAIN` line into `include/hardware_config.h` |

## env:eeg_test (Stage 6)

| Problem | Fix |
|---|---|
| Teleplot shows no graphs | send `p`; `PLOT_FOR_TELEPLOT` must be `true` |
| `[WARNING] ... sample(s) were thrown away` | nothing was reading the output: open a monitor/Teleplot, or type `x` |
| `h` shows "late" readings | the CPU can't keep up: lower `OVERSAMPLE_FACTOR` |
| Live plot page: "The browser blocked USB access" | start it with `tools\live_plot\start_live_plot.bat` (the address must start with `http://localhost`), in Chrome or Edge |
| Live plot page: "Could not open the port" | close the Serial Monitor / Teleplot, then **Connect to XIAO** again |
| Live plot page: no colored (filtered) line | tick the filter; upload the latest env:eeg_test |

## env:stream (Stage 7) and the stress app

| Problem | Fix |
|---|---|
| Serial Monitor shows only `#` lines | type `start` + Enter (`stop` to end) |
| App: `No module named 'serial'` (or numpy, scipy, matplotlib) | activate the venv (`python\.venv\Scripts\activate`) and `pip install -r python\requirements.txt` |
| App: `No module named 'tkinter'` | rerun the python.org installer → **Modify** → tick **tcl/tk and IDLE** |
| App: "No answer from the board" | env:stream isn't uploaded (it says so if it sees Stage 6), wrong COM port, or the board sleeps. Upload env:stream, **Refresh** |
| App: "The board runs '...', not 'stage7_eeg_stream'" | upload env:stream |
| App: the status line turns red ("EEG PROBLEM ... reconnecting by itself") | let the session run: the app reopens the port and resets the board by itself (`reconnected` events), and the analysis leaves the missed time out. Still red after ~30 s: check the USB cable; then Esc, press the XIAO's RESET, restart the app |
| App: `dropped_samples` events | close heavy programs, plug the XIAO straight into the laptop (no hub), no power saving |
| Capture mode button greyed out | choose an EEG source and tick **Laptop is unplugged** |
| Calibration button greyed out | choose an EEG source |
| Capture mode: "needs more Python packages" | `pip install -r python\requirements.txt` |
| Capture mode: "Capture stopped: no EEG data is arriving" | check the cable and that env:stream runs, then Capture again |
| Capture mode: `WARNING: ... samples lost` | capture that one again; close heavy programs |
| Calibration: **Measure** greyed out | tick **No person is connected** (and nobody may be wired to the amp boards: the generator is mains-powered) |
| Calibration: **CLIPPED**, no gain | the amp output hits the rails: lower the generator amplitude (try half) and measure again. Check the attenuator is really in place (without it the amp gets ~1000× too much) |
| Calibration: "signal hardly above the noise" | raise the generator amplitude, check the attenuator's wiring and the generator's ground to the amp board's ground |
| Calibration: "the signal looks like X Hz, not Y Hz" | the generator isn't at the typed frequency: read it off the scope and type it |
| Calibration: gain far from expected (×1000 off) | Vpp typed in mV, or R_top/R_bottom swapped; the screen shows the input in µVpp: ~200 µVpp for 0.2 Vpp |
| Calibration: CLIPPED even at small inputs | the trimmer is turned up high (5000× and more): lower the generator to 0.05–0.1 Vpp. The output must stay under ~3 Vpp on the 3.3 V supply |
| Calibration: the two channels' gains differ | normal: each board's pot sets its own gain. The app uses both; `hardware_config.h` takes their average (one gain) |
| Calibration: red "The board sends its FAKE signal" | the **Fake EEG** box on the start screen was ticked: go back, untick it |
| Calibration: "Measurement stopped: no data is arriving" | check the cable and that env:stream runs, then Measure again |
| Calibration: sample rate warning (not ~250/s) | samples are lost on the USB link: close heavy programs, no USB hub, measure again |

## The analysis

| Problem | Fix |
|---|---|
| `No module named analysis` | run it from the `python` folder: `cd python`, then `python -m analysis.run ...` |
| `Data folder not found` | check the name after `--data` (looked for in the current folder and the project folder) |
| A session is skipped | quick tests and fake-EEG sessions are skipped on purpose (`--include-quick`, `--include-fake`); "only N good baseline sections": the electrodes were too noisy during the baseline (see its rows in `sections.csv`) |
| Almost every section rejected | check `amp_gain` in that session's `meta.json`, then the reason columns in `sections.csv` |
| `run_all_checks`: check_firmware Part B "SKIP" | no C++ compiler: `pip install ziglang` once (optional) |

## env:live_stress (Stage 8)

| Problem | Fix |
|---|---|
| Typing `t` or `s` does nothing | press **Enter** after every command in Stage 8 |
| `selftest` says FAIL | if only the model-version WARNING shows: rerun the analysis (it writes the model and test vector together) and upload. If features differ: `stress_dsp.h` and `signal_processing.py` no longer match: run `python -m analysis.check_firmware` |
| Build error "stress_model.h was made for a different sample rate" | `SAMPLE_RATE_HZ` in `hardware_config.h` and the model disagree: put it back to 250 or retrain |
| The baseline keeps failing | the `REJECTED` lines say why: clipping/flat → wiring/electrodes; too big → sit still; strong 60 Hz → contact, charger. No amp boards? `fake` + Enter |
| Only `Poor signal` lines | same as above; with clean signals, check `AMP_GAIN` (wrong gain = wrong µV limits) |
| p always high (or always low) with real EEG | the model is weak on new people (it happened to the one outside participant): sit still and `rebaseline`; check the electrodes. Training on more participants is the real fix ([05](05_analysis_and_model.md#the-current-model-2026-12-06)) |
| `WARNING: ... sample(s) lost` / `late ADC readings` | a few are harmless; many: the laptop is connected but not reading (keep the monitor open or unplug USB), or set `PRINT_EVERY_PHOTO` to false |

## Camera programs (env:camera and env:live_stress)

| Problem | Fix |
|---|---|
| `No SD card` with a card inserted | push it all the way in, FAT32, re-seat the Sense board; the board finds it within 10 s once it works |
| `esp_camera_init() failed ... 0x105` | camera not found: re-seat the ribbon and the Sense board, unplug USB for 5 s |
| `0x101 (ESP_ERR_NO_MEM)` / `PSRAM not found` | `platformio.ini` must keep `board_build.arduino.memory_type = qio_opi` |
| Photos upside down / mirrored | tick **Flip** / **Mirror** on the Camera settings page |
| Photos dark or brownish | raise AE level, gain ceiling 32×, white balance Home/Office, more light |
| The Serial Monitor goes quiet after a mode switch | the board restarted: reopen the monitor, type `s` (RECORDING) or `i` (BROWSER) |
| Starts in RECORDING though BROWSER was chosen | expected after power-up/RESET/upload (`POWER_UP_ALWAYS_RECORDS`); `w` to switch |
| BOOT doesn't trigger | type `b` while holding BOOT: `0 = LOW` means it works; make sure you press **B**, not **R** |
| Trigger button (central board) doesn't trigger | check the **amp switch** (the button's pull-up seems to hang on it) and the wiring. Type `b`: `Trigger button (D4) right now: 1 = HIGH` when released, `0 = LOW` while held. LOW all the time = nothing pulls D4 up |
| A photo event when switching the amp switch off | possible if the button's pull-up hangs on the amp switch: D4 then goes LOW, which looks like a press. Switch the amp switch off only when you're done |
| BROWSER mode always ends up on `EEGCam` | the `[WIFI]` lines say why the home WiFi failed (2.4 GHz only; `wifi_secrets.h` placeholders not replaced; campus WiFi with usernames doesn't work) |
| `http://192.168.4.1` won't open | join the `EEGCam` WiFi (not your normal one), turn off mobile data for a moment |
| `http://eegcam.local` won't open | use the IP address instead |
| "Take test photo" fails | read the `[CAM]` lines; try a smaller frame size or a higher JPEG quality number |
| The small orange LED flickers | normal: GPIO 21 is both the LED and the SD chip select |
