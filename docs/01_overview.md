# 1. Overview: what NeuroLens does

NeuroLens is a small camera that **notices when its wearer gets stressed and
saves photos of that moment**. Two EEG electrodes on the forehead measure
brain activity. A stress model running on the camera board reads that
activity once per second. When it says "higher stress" a few seconds in a
row, the camera saves the photos it took just before and just after.

```
  forehead electrodes          amp boards               XIAO ESP32S3 Sense board
  ┌──────────────┐          ┌─────────────┐          ┌──────────────────────────────┐
  │ Fp1  (left)  │──────────│ amp board 1 │──────────│ A0                           │
  │ Fp2  (right) │──────────│ amp board 2 │──────────│ A1     stress model          │
  │ ref / ground │          └─────────────┘          │          │                   │
  └──────────────┘                                   │          ▼ "stressed!"       │
                                                     │ camera ─ photo ring buffer ──┼──► microSD card
                                                     └──────────────────────────────┘    (photos + logs)
```

## The parts

| Part | What it is | Where |
|---|---|---|
| Electrodes + amp boards | Pick up µV-sized brain signals and amplify them ~1300× so the board can measure them | hardware, see [02](02_hardware_and_wiring.md) |
| XIAO ESP32S3 Sense | A small microcontroller board with a camera and a microSD slot. It runs one of four programs | `src/`, see [03](03_firmware.md) |
| Stress-study app | A laptop program that runs a stress experiment and records the EEG | `python/stress_task/`, see [04](04_stress_app.md) |
| Analysis | Laptop code that turns the recordings into a stress model | `python/analysis/`, see [05](05_analysis_and_model.md) |
| The model file | The trained model, as numbers the board can use | `include/stress_model.h` (generated) |

## Two phases

NeuroLens works in two phases. The first teaches the model what "stressed"
looks like. The second uses that model live on the board.

```
 PHASE 1: COLLECT DATA AND TRAIN (laptop + board)

   board: env:stream (Stage 7)        laptop: stress-study app            laptop: analysis
   ┌───────────────────────┐  USB     ┌──────────────────────────┐        ┌──────────────────────────┐
   │ samples Fp1 + Fp2     │ ───────► │ easy and hard arithmetic │ data/  │ filters, 4-s sections,   │
   │ 250 times per second  │  EEG     │ blocks + stress ratings  │ ─────► │ band powers, logistic    │
   └───────────────────────┘          │ saves eeg.csv, events.csv│        │ regression, testing      │
                                      └──────────────────────────┘        └────────────┬─────────────┘
                                                                                       │ exports
                                                                                       ▼
                                                                         include/stress_model.h
                                                                                       │ compiled into
 PHASE 2: LIVE DETECTION (board only, no laptop needed)                                ▼
   ┌───────────────────────────────────────────────────────────────────────────────────────────┐
   │ board: env:live_stress (Stage 8)                                                          │
   │   60 s baseline ──► every second: last 4 s of EEG ──► same math as the analysis ──► p     │
   │   p high 3 times in a row ──► camera saves 2 photos before + 2 after ──► SD card          │
   └───────────────────────────────────────────────────────────────────────────────────────────┘
```

**Phase 1** happens once per study:
1. The board runs **`env:stream`** (Stage 7). It only measures the EEG and
   sends it to the laptop over USB.
2. The **stress-study app** shows the participant a relaxed baseline, easy
   arithmetic, then hard, time-pressured arithmetic. It asks for a stress
   rating after each block, and saves the EEG with a timestamp for every event.
3. The **analysis** cuts the recordings into 4-second pieces and measures
   how strong each brain rhythm is (theta, alpha, beta). It learns which
   pattern goes with the hard blocks and tests the model on people it has
   never seen. Then it **exports** the model to `include/stress_model.h`.

**Phase 2** is the finished device:
1. The board runs **`env:live_stress`** (Stage 8): the camera program plus
   the stress model, compiled in from `include/stress_model.h`.
2. It records a 60-second baseline (sit still, eyes open), so it knows this
   person's "normal".
3. Every second it computes a stress probability from the last 4 seconds.
   Three high values in a row trigger the camera.

## The four board programs (PlatformIO environments)

| Environment | Stage | What it is for |
|---|---|---|
| `env:camera` | 5 | The camera alone: photo ring buffer, triggers (BOOT or Trigger button), WiFi file browser |
| `env:eeg_test` | 6 | Testing the amp boards: live plot, frequency analysis, noise test |
| `env:stream` | 7 | Phase 1: streams the EEG to the stress-study app |
| `env:live_stress` | 8 | Phase 2: the camera + live stress detection |

You pick one in the PlatformIO bar at the bottom of VS Code: see
[03_firmware.md](03_firmware.md#picking-a-program). Stages 1–4 were early
steps toward Stage 5 and are kept in `archive/`.

## Where things are in the project folder

```
platformio.ini          the four environments
include/                hardware_config.h (pins, gains: ONE place), filters, the generated model
src/                    the four programs (+ camera_common/, shared by Stages 5 and 8)
python/stress_task/     the stress-study app (+ Capture mode for signal tests, Calibration mode for the amp gain)
python/analysis/        training, testing and exporting the model
python/tests/           automatic checks (python/run_all_checks.py runs them all)
tools/                  the live plot page for Stage 6, the laptop test for Stage 8
docs/                   these documents
archive/                Stages 1-4 and old notes (not used)
data/, data_captures/   recordings: NEVER committed to git (participant data)
```

Next: [02_hardware_and_wiring.md](02_hardware_and_wiring.md).
