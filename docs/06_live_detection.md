# 6. Live detection: how Stage 8 runs the model and triggers the camera

`env:live_stress` (Stage 8) is the camera program plus a stress detector. It
uses **only** the numbers in `include/stress_model.h`, and does exactly the
same steps as the Python analysis, so the board and Python agree to about
0.000001.

## The pieces and who does what

```
 ┌───────────────────────────┐   sample queue   ┌──────────────────────────────┐
 │ samplingTask              │ ───────────────► │ eegTask                      │
 │ (core 1, priority 10)     │  250 samples/s   │ (core 1, priority 3)         │
 │ timer: 2000 reads/s,      │                  │ StressDetector:              │
 │ 80 Hz anti-alias,         │                  │  countdown → baseline → live │
 │ keep every 8th            │                  │  prints one line per second  │
 └───────────────────────────┘                  └──────┬──────────────┬────────┘
                                                       │ sendTrigger  │ stress log
                                                       ▼  (p, EEG)    ▼  entries (queue)
 ┌───────────────────────────┐   trigger queue  ┌──────────────────────────────┐
 │ buttonTask (BOOT, Trigger)│ ───────────────► │ cameraTask (core 0)          │
 │ loop(): Serial commands   │                  │ the ONLY task that writes to │
 │ (core 1)                  │                  │ the SD card:                 │
 └───────────────────────────┘                  │ photo every 2 s → ring buffer│
                                                │ trigger → save 2 before +    │
                                                │ 2 after + events.csv line    │
                                                │ after each photo: write the  │
                                                │ waiting stress log lines     │
                                                └──────────────────────────────┘
```

- **samplingTask**: the same sampling as env:stream (Stage 7), so the live
  data matches the recordings the model was trained on.
- **eegTask**: feeds every sample to the detector (`stress_detector.h`), which
  uses the math in `stress_dsp.h`, a line-by-line copy of
  `python/analysis/signal_processing.py`.
- **The EEG task never touches the SD card.** It puts its log lines in a queue,
  and the camera task writes them. The SD library isn't safe from two tasks.
- **WiFi is off** in RECORDING mode (the radio adds noise to the EEG).

## What happens, second by second

1. **Countdown (5 s):** `Sit still, eyes open, relax. The 60 s baseline starts in 5...`
2. **Baseline (60 s):** 15 back-to-back 4-s sections. Each gets the quality
   checks and the 6 relative band powers, exactly like the analysis.
   `section 3/15 good`, or `REJECTED - Fp1: too big (blink/movement)`.
   - At least **5 good** sections → the **median** of each feature is this
     person's normal → `DONE` + the medians → live.
   - Fewer → `FAILED: only N of 15 sections were good` → it starts again.
3. **Live, once per second,** on the newest 4 s of both channels:
   1. quality checks (clipping, flat, too big, 60 Hz, lost samples)
   2. filters (from `FILTER_SOS`), Welch, relative theta/alpha/beta
   3. `log(feature / baseline median)` → scaler → logistic regression → **p**
   4. one line:
      `[EEG]   312.0 s  p=0.81 [########--] 2/3 high | Fp1 th +0.12 al -0.45 be +0.33 | Fp2 ...`
   5. **Poor signal** (either channel fails a check): no prediction, and the
      run of high predictions starts again from 0.
4. **Trigger:** p ≥ 0.5 (`DECISION_THRESHOLD`) for **3 predictions in a row**
   (`TRIGGER_AFTER_PREDICTIONS`) → `sendTrigger(p, TRIGGER_FROM_EEG)` →
   `-> TRIGGER sent to the camera`. The count starts again from 0.
5. **The camera** treats it like a button press: 2 photos from before + 2 after,
   and an `events.csv` line with `source = eeg` and the probability. The
   **10 s cooldown** still applies: triggers during it are printed and
   ignored. The cooldown is shared with the button, so a button press can
   land in the 10 s after an EEG event. Such a press takes no photos but still
   gets an `ignored,...,button,...,cooldown` row in `events.csv` (see
   [03](03_firmware.md)), so the wearer's "stressed now" marks are all on the
   card and can be compared with `stress_log.csv` afterwards.

*Why 3 in a row:* one high second can be noise; three in a row (covering 6 s of
EEG) is a sustained change. *Why reset after a poor-signal second:* a blink
shouldn't count toward a trigger. See [09_decisions.md](09_decisions.md#3-high-predictions-in-a-row).

## The stress log

`/session_NNN/stress_log.csv`, one row per baseline section and per live
prediction:

| Column | Meaning |
|---|---|
| `ms` | `millis()` on the board: the same clock as `trigger_ms` in events.csv |
| `type` | `baseline_section`, `baseline_medians` (the medians, in the `rel_` columns), `prediction`, `poor_signal` |
| `quality`, `quality_text` | 0 / `good`, or flags: 1 clipping, 2 flat line, 4 too big, 8 strong 60 Hz, 16 lost samples |
| `rel_Fp1_theta` … `rel_Fp2_beta` | the 6 relative band powers |
| `feat_Fp1_theta` … `feat_Fp2_beta` | `log(relative / baseline median)` (predictions only) |
| `probability` | the model's stress probability (predictions only) |
| `in_a_row`, `trigger_sent` | high predictions in a row; `yes` if this row sent a trigger |
| `signal` | `real`, `fake` or `fake_stressed` |

Without an SD card the rows are only printed.

## Checking the board's math: `selftest`

`selftest` + Enter runs the board's own code on the 4-s test section in
`include/stress_model_testvector.h` and compares every step with Python's
numbers: filtered samples, RMS, peak-to-peak, 60 Hz, quality, the 6 relative
powers, the 6 features and the probability.

```
[SELFTEST] PASS: max feature difference 0.0000010 (limit 0.0010), probability difference 0.0000002 (limit 0.0010)
```

A WARNING about the model version means `stress_model.h` and the test vector
weren't exported together: rerun the analysis and upload again.

**On the laptop, without the board:** `python -m analysis.check_firmware` (from
`python/`) simulates the fake-signal test in Python. With a C++ compiler
(`pip install ziglang`, once), it also compiles the **same C++ files** the board
uses (`tools/stage8_host_test/`) and checks every baseline section, prediction
and trigger against Python.

## Testing with the fake signal (no amp boards)

1. Upload env:live_stress (SD card in), open the Serial Monitor.
2. `selftest` + Enter → `PASS`.
3. `fake` + Enter → a new baseline (~65 s) → `Live stress detection ON`.
4. Relaxed fake EEG: features near 0, **p ≈ 0.5** (0.5–0.6), and
   `3/3 high -> TRIGGER sent to the camera` → `[EVENT 01]` **already happens**
   now and then (at most one event per camera cooldown).
5. `fake_stress on` + Enter → alpha goes negative, beta positive, but **p
   hardly changes** and triggers continue about as before.
6. `fake_stress off` + Enter.
7. `s` + Enter for the counts; check `events.csv` (`source = eeg`) and
   `stress_log.csv` on the card.

Why steps 4–5 look like that: the fake "stressed" pattern (alpha down, beta up
on both channels) is what the **fake** participants in `data_synthetic` do. The
model in the repo is trained on real people, who didn't show that pattern, so
it doesn't call the fake signal stressed. With this model the fake signal only
proves the chain EEG → model → trigger → camera → SD card works; it doesn't
test stress detection. (With a model trained on `data_synthetic`: relaxed
p ≈ 0.3 and no triggers, stressed p > 0.5 and a trigger ~6 s after
`fake_stress on`; check_firmware tests that only for such a model.) The
central board's **Trigger** button tests the camera chain without the model.

The laptop simulation (check_firmware) predicts, for the current model: mean
p about 0.5 relaxed and stressed, triggers in both.

## Settings

| What | Where |
|---|---|
| Countdown, baseline length, trigger rule, start with fake | top of `src/stage8_live_stress/eeg_stress.cpp` |
| Pins, sampling, **`AMP_GAIN`** | `include/hardware_config.h` |
| Filters, bands, rejection limits, threshold, the model | `include/stress_model.h`: change `python/analysis/settings.py`, rerun the analysis, upload |
| Camera (cooldown, photo interval, ring size) | top of `src/stage8_live_stress/recording_mode.cpp` |

**The model in the repo is trained on 5 real participants (2026-12-06), but it
is weak:** on a new person it is only slightly better than guessing (AUC ~0.56,
see [05](05_analysis_and_model.md#the-current-model-2026-12-06)). Expect
triggers that don't match how stressed the wearer is. It demonstrates the
system, not a reliable detector. To retrain after new recordings, from the
`python` folder: `python -m analysis.run --data data/MathData --testvector-data data_synthetic`,
then upload env:live_stress and `selftest`.

Next: [07_settings_guide.md](07_settings_guide.md).
