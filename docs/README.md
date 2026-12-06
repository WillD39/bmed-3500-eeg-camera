# NeuroLens documentation

## Wednesday cheat sheet

**How to pick a program:** click the environment box in the **blue bar at the
bottom of VS Code** (it reads `Default (BMED3500_Project)` or `env:...`), choose
the environment, then click **Upload** (→) and **Serial Monitor** (plug icon).
Only one program can use the USB port: close the monitor before starting the
app or the live plot page.

**Safety:** anyone wearing electrodes → **laptop on battery, charger unplugged,
nothing wall-powered connected.**

| # | Step | Pick | Do this | Good result |
|---|---|---|---|---|
| 0 | Before leaving (no hardware) | - | `python\.venv\Scripts\activate` then `python python\run_all_checks.py --firmware` | `ALL 13 CHECKS PASSED` |
| A1 | Amp boards connected? | `env:eeg_test` | central board: battery switch, then **amp switch on** → Upload → Serial Monitor → type `h` | both pins about **1650 mV** |
| A2 | The board's math | `env:eeg_test` | `g`, then `f` (fake signal); `g` again when done | alpha ~114 µV² (CH1) / ~28 (CH2), peak **10.0 Hz** |
| A3 | Noise floor | `env:eeg_test` | short the amp inputs (no person), type `n`, wait 10 s | RMS at the electrodes **a few µV or less**; write it down |
| B0 | Amp gain (**no person**; generator + scope) | `env:stream` | generator (High-Z) → 100 kΩ/100 Ω attenuator → one channel's amp inputs; 10 Hz, ~0.2 Vpp (read it on the scope) → app → **Calibration (amp gain)** → tick **No person is connected** → channel, Vpp → **Measure**, 2–3× per channel → **Save gains** → paste the printed `AMP_GAIN` line into `include/hardware_config.h`, re-upload | dots on the fitted sine, no CLIPPED; repeats agree within ~1% |
| B1 | App + noise floor | `env:stream` | Upload → **close the monitor** → `python python\stress_task\stress_task.py` → source = the XIAO's COM port, tick **Laptop is unplugged** → **Capture mode** → label `off-head shorted`, **Captures** 3 → Capture | RMS a few µV or less, the three agree within a few dB |
| B2 | Real EEG (eyes test) | `env:stream` | electrodes on Fp1/Fp2 → `eyes open` / `eyes closed` × 3, alternating → **Compare** tab, reference `eyes open` | eyes closed: **alpha dB clearly positive**, peak 8–12 Hz; vs `off-head shorted` every band ≳ +10 dB |
| B3 | Recording works | `env:stream` | **Back** → ID `T01`, tick **Quick test** (+ **Fake EEG** if no electrodes) + both safety items → **Start session** → go through it | `data\T01_...\eeg.csv` with no `sample_index` jumps; `meta.json`: `"completed": true`, `"dropped_samples": 0` |
| C1 | Board = Python | `env:live_stress` | SD card in → Upload → Serial Monitor → wait for `EEG STRESS DETECTOR` → `selftest` + **Enter** | `[SELFTEST] PASS` |
| C2 | Live detection (fake) | `env:live_stress` | `fake` + Enter → wait ~65 s → watch; then press the central board's **Trigger** button | `[EEG]` lines with **p ≈ 0.5**, now and then `3/3 high -> TRIGGER sent to the camera` and `[EVENT ..] ACCEPTED` (with the real-data model `fake_stress on` hardly changes p: see [06](06_live_detection.md#testing-with-the-fake-signal-no-amp-boards)); the button gives `Trigger pressed` + photos (or, within 10 s of an EEG event, `Ignored: cooldown` + an `ignored` row in events.csv: press again after `fake off`) |
| C3 | Live detection (real) | `env:live_stress` | `fake_stress off`, `fake off` + Enter → sit still, eyes open for the 60 s baseline → blink hard | baseline `DONE`; blinks give `Poor signal` lines |
| D | Camera alone (optional) | `env:camera` | Upload → Serial Monitor → wait 5 s → `t`; then (amp switch on) press the central board's **Trigger** button | four `[SD] Saved ... event_01_?.jpg` lines; the button gives `Trigger pressed` and `[EVENT 02]` |

Stage 8 commands need **Enter**; Stage 6 commands are single letters. Details
and what to do when a step fails: [08_testing_guide.md](08_testing_guide.md)
and [10_troubleshooting.md](10_troubleshooting.md).

---

## Start here (reading order)

1. [01_overview.md](01_overview.md): what NeuroLens does, the two phases, how the parts connect
2. [02_hardware_and_wiring.md](02_hardware_and_wiring.md): electrodes, Ty's amp boards, the central board (switches, Trigger button), pins, power, the battery-only rule
3. [03_firmware.md](03_firmware.md): the four board programs, how to pick one, their Serial commands
4. [04_stress_app.md](04_stress_app.md): the study session, Capture mode, Calibration mode (amp gain), the files they save
5. [05_analysis_and_model.md](05_analysis_and_model.md): from recordings to a stress model, step by step and why
6. [06_live_detection.md](06_live_detection.md): how Stage 8 runs the model and triggers the camera
7. [08_testing_guide.md](08_testing_guide.md): what to test, in what order

Keep at hand:

- [07_settings_guide.md](07_settings_guide.md): **every setting**: file, value, safe range, what breaks
- [09_decisions.md](09_decisions.md): why each major choice was made
- [10_troubleshooting.md](10_troubleshooting.md): symptoms and fixes
- [11_glossary.md](11_glossary.md): the terms

## Also in the project

| File | What it is |
|---|---|
| [`../README.md`](../README.md) | the short project intro |
| [`../CLAUDE.md`](../CLAUDE.md) | rules for changing the project (keep these docs in sync, data never committed, ...) |
| [`../archive/README.md`](../archive/README.md) | the old Stages 1–4 and the November hand-off notes |
| [`../include/README.md`](../include/README.md) | which headers are hand-written and which are generated |
