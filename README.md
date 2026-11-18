# NeuroLens

A small camera that notices when its wearer gets stressed and saves photos of
that moment. Two forehead EEG electrodes (Fp1, Fp2) feed two amp boards into a
**Seeed XIAO ESP32S3 Sense** (camera + microSD). A stress model running on the
board reads the EEG once per second. Three high readings in a row make the
camera save the photos from just before and just after.

It works in two phases:

1. **Collect data and train** (laptop): the board streams EEG to a stress-study
   app (easy vs. hard mental arithmetic), and the analysis turns the recordings
   into a stress model, exported as `include/stress_model.h`.
2. **Live detection** (board only): the camera program runs the model and
   triggers itself.

> **Start with [docs/README.md](docs/README.md)**: the documentation index, the
> reading order, and the **Wednesday cheat sheet** (which program to pick for
> each test, what to type, what a good result looks like).

## Quick start

**Firmware** (VS Code + the PlatformIO extension): open this folder, click the
environment box in the blue bar at the bottom, pick a program, then **Upload**
and **Serial Monitor**.

| Environment | Program | Use it for |
|---|---|---|
| `env:eeg_test` | Stage 6 | testing the amp boards (plot, frequencies, noise test) |
| `env:stream` | Stage 7 | recording with the stress-study app |
| `env:live_stress` | Stage 8 (default) | the finished device: camera + live stress detection |
| `env:camera` | Stage 5 | the camera alone |

**Laptop** (Python 3.10+), from this folder:

```
python -m venv python\.venv
python\.venv\Scripts\activate
pip install -r python\requirements.txt
python python\stress_task\stress_task.py        the stress-study app (+ Capture and Calibration modes)
python python\run_all_checks.py                 every software check, no hardware needed
```

The analysis runs from the `python` folder: `cd python`, then
`python -m analysis.run --data data_synthetic` (after
`python -m analysis.make_synthetic_data`). See
[docs/05_analysis_and_model.md](docs/05_analysis_and_model.md).

## Project layout

```
platformio.ini        the four PlatformIO environments
include/              hardware_config.h (pins, sampling, gains: one place), filters, the generated model
src/                  stage5_main, stage6_eeg_test, stage7_eeg_stream, stage8_live_stress, camera_common
python/stress_task/   the stress-study app + Capture mode + Calibration mode (settings: app_settings.py)
python/analysis/      training, testing, exporting the model (settings: settings.py)
python/tests/         automatic checks; python/run_all_checks.py runs them all
tools/                live plot page (Stage 6), laptop test of Stage 8's math
models/               the model as JSON (generated)
docs/                 the documentation
archive/              the old Stages 1-4 and notes (not built)
```

## Rules

- **Safety:** whenever electrodes are on a person, the laptop runs on battery
  with the charger unplugged, and nothing wall-powered is connected.
- **Privacy:** `data/`, `data_captures/`, `data_synthetic/` and
  `analysis_results/` are git-ignored. **Never commit participant data.**
  Participant IDs only, never names.
- **The model in the repo was trained on fake participants.** Retrain on real
  recordings before using it on people.
- Not a medical device. Changing the project? Read [CLAUDE.md](CLAUDE.md).
