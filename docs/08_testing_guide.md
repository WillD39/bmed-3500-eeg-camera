# 8. Testing guide

Three levels, in this order:

1. **Software checks** (no hardware, ~8 minutes): run them before every lab
   session and after every change.
2. **Wednesday hardware tests**: the short list for a lab session, in order.
3. **Full testing**: everything, before collecting real data.

The one-page version is the cheat sheet at the top of [docs/README.md](README.md).

---

## 1. Software checks (no hardware)

From the project folder, virtual environment active:

```
python python\run_all_checks.py --firmware
```

It runs every Python check and builds all four firmware programs. **Good
result:** one PASS line per check and `ALL 13 CHECKS PASSED`.

| Check | What it proves |
|---|---|
| analysis self_check | the filters and Welch spectrum equal scipy's; the exported model files agree; the test vector recomputes exactly |
| check_firmware | Stage 8's live logic, simulated with the board's fake signal, and the C++ code vs. Python. With a model trained on `data_synthetic` it also requires relaxed p ≈ 0.30 / no triggers and stressed → a trigger; with a real-data model it only shows those numbers (the fake "stress" pattern is the fake participants', see [06](06_live_detection.md#testing-with-the-fake-signal-no-amp-boards)) |
| capture_self_check | Capture mode's numbers on a known sine (RMS 14.14 µV, peak 10 Hz, mobility 0.251 …) + the simulated board (noise floor ~0.4 µV, eyes closed +7 to +10 dB alpha) |
| calibration_self_check | Calibration mode's sine fit on a known sine; a full simulated sweep on both channels recovers the simulator's true gains within 0.5% and the −3 dB cutoffs (~0.45 / ~47 Hz); clipping gives no gain; a wrong frequency is flagged; which gain the app uses (manual → calibration.json → board) |
| test_link_backend | arithmetic questions, fake EEG, recording, lost samples, board restart, stalled stream, automatic reconnect (a frozen board that needs a reset, a pulled cable): the hole in `sample_index` matches the time without data |
| test_session_flow (+ `--abort`) | a whole study session with a robot participant, and one stopped with Esc |
| test_capture_mode | Capture mode: 5 captures, the table, Compare, a run of 3 captures with one click (countdown first), a run stopped halfway, the saved files |
| test_calibration_mode | Calibration mode: Measure waits for the "no person" tick; 5 measurements (one clips); frequency response; Save gains; the saved files; the app then uses the saved gains |
| firmware: camera / eeg_test / stream / live_stress | every program still compiles |

Options: `--no-gui` skips the four window tests, `--verbose` shows every
output. Each check is also a normal script: see the list at the top of
`python/run_all_checks.py`.

**One-time extra:** `pip install ziglang` gives a C++ compiler, so
`check_firmware` also compiles **Stage 8's real C++ code** on the laptop and
compares every prediction with Python ("Part B"). Without it, Part B prints SKIP.

---

## 2. Wednesday hardware tests (in this order)

Before leaving: software checks pass (above), the SD card is FAT32, and you
have the amp boards, electrodes, gel/saline, the sponge, a jumper wire for
shorting the inputs, and the laptop **charged** (it runs on battery when
electrodes are on someone).

### Step A: amp boards alone: `env:eeg_test`

1. Central board: battery switch on, then the **amp switch on** (it powers the
   amp boards). Pick `env:eeg_test`, Upload, Serial Monitor.
2. Type `h`. **Good:** both pins about **1650 mV** (0 mV = no amp signal reaching
   the pin; ~3100 = stuck at the top).
3. Type `g`, then `f` (the board's own fake signal). **Good:** after 2 s, alpha
   ~114 µV² (CH1) / ~28 µV² (CH2), peak **10.0 Hz**. Type `g` again for the real pins.
4. **Short the amp inputs** (no person), type `n`, wait 10 s. **Write down** the
   RMS noise at the electrodes (µV) for both channels. **Good:** a few µV or
   less. Tens of µV means wiring, grounding or 60 Hz trouble.
5. Optional: the live plot page (`tools\live_plot\start_live_plot.bat`, Chrome
   or Edge, **Connect to XIAO**, **Clean EEG**).
6. Optional, on a person (laptop on battery): `f`, eyes open 20 s / closed
   20 s. **Good:** alpha goes up and the peak moves to 8–12 Hz with eyes closed.

### Step B0: amp gain calibration: `env:stream` + Calibration mode

Do this before recording anyone (details: [04](04_stress_app.md#calibration-mode-amp-gain)):
the gain sets every µV number, including the noise floor in Step B.
Needs a function generator and an oscilloscope. **No person connected**: the
function generator is mains-powered.

1. Bench: function generator → 100 kΩ / 100 Ω attenuator → the amp inputs of
   **one** channel (BIO+; BIO− and GND to the generator ground). Generator
   output on High-Z; scope on the generator output: set a sine at **10 Hz**,
   about **0.2 Vpp** (≈ 200 µVpp at the amp), and write down the measured Vpp. Measure
   R_bottom with a multimeter if you can.
2. Pick `env:stream`, Upload, **close the Serial Monitor**,
   `python\.venv\Scripts\activate`, `python python\stress_task\stress_task.py`.
3. EEG source = the XIAO's COM port → **Calibration (amp gain)** → tick
   **No person is connected** → channel, 10 Hz, the generator Vpp, the
   resistors → **Measure**. **Good:** the dots sit on the fitted sine, no
   CLIPPED, DC within a few hundred mV of 1.65 V, rate ~250/s. CLIPPED → lower the
   generator amplitude and measure again; a tiny, noisy sine → raise it.
4. Measure 10 Hz 2–3 times per channel (they should agree within ~1%), then
   move the generator to the other channel.
5. Optional, the frequency response: the sweep 0.2 … 80 Hz on each channel →
   **Plot frequency response**. **Good:** cutoffs near ~0.45 Hz and ~47 Hz
   (~0.5 / ~42 Hz if the boards carry the component list's other values).
6. **Save gains** → the app uses them from now on. Copy the printed
   `include/hardware_config.h` line into the file; rebuild and re-upload the
   programs you use (env:stream at least) before Step B.

### Step B: streaming + the app: `env:stream`

1. Pick `env:stream`, Upload. **Close the Serial Monitor.**
2. `python\.venv\Scripts\activate`, then `python python\stress_task\stress_task.py`.
3. **Capture mode, noise floor:** EEG source = the XIAO's COM port, tick
   **Laptop is unplugged**, click **Capture mode (signal tests)**. With the
   inputs **shorted** (or electrodes on a saline sponge), capture
   `off-head shorted` × 3. **Good:** RMS a few µV or less, the three agree
   within a few dB.
4. **Capture mode, eyes open/closed** (on a person, laptop on battery):
   `eyes open` / `eyes closed` × 3 each, alternating. **Good:** Compare with
   reference `eyes open` shows eyes closed's **alpha dB clearly positive**;
   with reference `off-head shorted`, every band well above 0 dB (~+10 dB or more).
5. **Back to start screen.** Short **session**: ID `T01`, tick **Quick test**
   (and **Fake EEG** if no electrodes), both safety items, **Start session**,
   go through it. **Good:** `data\T01_<date>_<time>\` has `eeg.csv` with no jumps
   in `sample_index`, and `meta.json` says `"completed": true`, `"dropped_samples": 0`.

### Step C: live detection: `env:live_stress`

1. Pick `env:live_stress`, SD card in, Upload, Serial Monitor.
2. Wait for the `RECORDING` banner and the `EEG STRESS DETECTOR` block.
3. Type `selftest` + Enter. **Good:** `[SELFTEST] PASS`, max feature difference
   about 0.00000x, a few tens of ms per section.
4. `fake` + Enter. **Good:** countdown, `section 1/15 good` … `15/15`, `DONE`,
   then one `[EEG]` line per second with **p ≈ 0.5** (0.5–0.6). With the
   real-data model, `3/3 high -> TRIGGER sent to the camera`,
   `[TRIGGER] Received from EEG stress detector`, `[EVENT 01] ACCEPTED` and 4
   saved photos already come now and then. Later triggers within 10 s say
   `Ignored: cooldown active`.
5. `fake_stress on` + Enter: p hardly changes with the real-data model (the
   fake "stress" pattern is the fake participants', see
   [06](06_live_detection.md#testing-with-the-fake-signal-no-amp-boards)).
6. `fake_stress off` + Enter. `s` + Enter → triggers sent, 0 lost samples.
7. Press the central board's **Trigger** button → `Trigger pressed`,
   `[EVENT ..] ACCEPTED`, photos saved: the camera chain without the model.
   With the fake signal the EEG fires every ~10–15 s, so the press may land in
   its cooldown: `Ignored: cooldown active` plus
   `[CSV] Added to events.csv: ignored,...,button,1.00,cooldown,none,none,none`.
   That's correct (the press is kept on the card). To see the button's own
   photos, press again after `fake off` (no EEG triggers during a baseline).
8. With the amp boards: `fake off` + Enter, sit still with eyes open during the
   baseline. Blink hard or clench the jaw → `Poor signal` lines.
   (Real stress predictions only mean something after retraining on real data.)
9. Check the card (`w` + Enter for BROWSER mode, or a card reader):
   `session_NNN/events.csv` has `source = eeg` (and `button`, maybe `ignored`
   rows); `stress_log.csv` has a row per second.

### Step D (optional): camera alone: `env:camera`

Pick `env:camera`, Upload, Serial Monitor. Wait 5 s, type `t` or press BOOT.
**Good:** `[EVENT 01]`, four `[SD] Saved ... event_01_?.jpg`, `[CSV] Added to events.csv`.
On the central board (amp switch on), wait 10 s and press the **Trigger**
button: `[BUTTON] Trigger pressed ... -> sending trigger`, then `[EVENT 02]`.

---

## 3. Full testing

Everything in section 2, plus:

**env:eeg_test**
- Fake signal: `s` moves the peak to 20.0 Hz and beta/alpha to several hundred;
  `n` with the fake on gives ~21.8 / 11.7 mV RMS.
- Noise test both ways: ADC only (AA battery on A0/A1, amp board unplugged) and whole chain
  (amp inputs shorted). Compare to see which part adds the noise.
- Live plot page: filter sliders change the colored line; the FFT shows 60 Hz
  before and after the notch.
- Sleep switch: turned off (D3 is tied to GND on the central board). `h` no longer
  lists it, and the board stays awake with the XIAO on the central board.

**env:stream + the app**
- `Simulated (no board)`: a full Quick test runs with no hardware.
- Pull the USB cable mid-session: the status line turns red ("reconnecting by
  itself"); plug it back and within a few seconds the stream resumes by itself
  (`connection_lost`, `reconnected`, `stream_restarted` / `stream_resumed` in
  events.csv; `eeg.csv` has a `sample_index` jump as long as the cable was out).
- Esc mid-session: `"completed": false`, all data kept.
- One **full-length** session with Fake EEG on the board (about 12 min), twice
  (IDs `T01`, `T02`), then `cd python` →
  `python -m analysis.run --data data --include-fake --no-export`. The hard
  blocks should come out clearly "higher stress". This tests Phases 1 + 2
  end to end without electrodes.

**env:live_stress / env:camera**
- **No SD card:** remove it, RESET. Events print `NOT saved (no SD card) ... from
  eeg`, nothing crashes; push a card in → `SD card found!` within 10 s, a new
  session folder.
- **BROWSER mode:** `a` + Enter → join WiFi `EEGCam` (password `eegcam123`) →
  `http://192.168.4.1`: file list, photo view, download, delete one file,
  **Camera settings** → **Take test photo** → **Save settings** → **Return to
  recording mode**.
- **BOOT button:** every press prints `B pressed` / `B released`; `b` while
  holding BOOT says `LOW = pressed`.
- **Trigger button** (central board, amp switch on): the start-up lines say
  `Trigger button (D4) = 1 (HIGH = not pressed - correct)`; each press prints
  `Trigger pressed` and saves an event (`source = button`). If start-up says
  `LOW`, check the amp switch and the wiring; with the XIAO off the central
  board, D4 reads HIGH and nothing triggers by itself.
- **Power-up always records:** in BROWSER mode, press RESET → it comes back in
  RECORDING mode with WiFi off.

---

## Open items

Carried over from the November hand-off notes (`archive/notes/`):

1. **Measure the real amp gain** before recording anyone. `AMP_GAIN` is 1990
   (a placeholder; Ty's bench notes show ~1000–5000× depending on the "Inst
   Amp Gain" trimmer). Use the app's **Calibration mode** (Step B0 above, **no
   person connected**): **Save gains** stores both channels' gains in
   `python/stress_task/calibration.json` (the app uses them from then on) and
   prints the `include/hardware_config.h` line (one gain for both channels: the
   average). Re-upload. Sessions already recorded with the wrong gain: fix
   `amp_gain` and `total_gain` in their `meta.json`. Sessions and captures
   recorded **before 2026-11-19** also say `divider_ratio` 0.667, but the boards
   have no divider: set it to 1.0 (and `total_gain` = `amp_gain`). Still open: the analysis
   and Stage 8 use one gain for both channels; if the two boards differ a
   lot, they need per-channel gains.
2. **Run Stage 8's C++ on the laptop once:** `pip install ziglang`, then
   `python python\run_all_checks.py` (check_firmware Part B must PASS).
3. **Retrain on real data:** done on 2026-12-06 with 5 participants
   (`data/MathData`). After new recordings, move them into `data/MathData`,
   then `cd python`,
   `python -m analysis.run --data data/MathData --testvector-data data_synthetic`,
   then upload env:live_stress and `selftest`. Check the rejection table:
   `PEAK_TO_PEAK_MAX_UV` (200) and `LINE_NOISE_MAX_UV` (20) are reasonable
   guesses, not tuned values.
4. **Counterbalance the condition order:** `CONDITION_ORDER = ("hard", "easy")`
   for half the participants.
5. **Merge the branches** when you're happy (`stress-pipeline`, then `reorg`).
