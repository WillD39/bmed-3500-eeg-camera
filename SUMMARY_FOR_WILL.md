# Summary for Will: Parts 1, 2 and 3

All three parts are built, compiled and tested as far as possible **without the board**. They are on a local branch, `stress-pipeline` (nothing pushed):

| Commit | Part |
|---|---|
| `ae44123` | Part 1: Stage 7 EEG streaming firmware + stress study app |
| `ab5d599` | Part 2: stress classifier analysis + model export (`python/analysis`) |
| `4ec7c98` | Part 3: Stage 8 live EEG stress detection + camera |
| (last) | This summary + `TODO_FOR_WILL.md` |

Things you need to do or decide are in **`TODO_FOR_WILL.md`**. The two most important: set the real **amp gain**, and run the one C++ check I couldn't run (`pip install ziglang`).

The commands below assume the virtual environment is active (`python\.venv\Scripts\activate`) and `pip install -r python\requirements.txt` has been run once. The requirements now include numpy, scipy, scikit-learn and matplotlib.

---

## Part 1: data collection (Stage 7 + the stress-task app)

### What was built
- **Stage 7** (`src/stage7_eeg_stream/`): samples Fp1 (A0) and Fp2 (A1) exactly like Stage 6 (2000/s, 80 Hz anti-alias, 250/s out) and streams `sample_index,ch1_mV,ch2_mV` over USB. Commands: `start`, `stop`, `info`, `fake`, `fake_stress on/off`, `help`. Lost samples show up as gaps in `sample_index`.
- **Stress-task app** (`python/stress_task/`): start screen (ID, port, safety checklist), signal check, 60 s baseline, practice (sets each person's time limits), 5 easy + 5 hard arithmetic blocks of 30 s, a 1–10 stress rating after every block, rest, debrief. It saves `eeg.csv`, `events.csv` and `meta.json` per session in `data/`, which is gitignored. It also has a **simulated board**, so it runs with no hardware.
- Stage 6 improvements: oversampling, filter headers, live plot page.

### Tested in software
- Stage 7 compiles (RAM 7.9 %, flash 10 %).
- The app's board link, tested against a simulated board: sample numbering, lost samples, a board restart mid-session, a stalled stream, and fake stress (less alpha, more beta).
- The whole app, driven by a "robot participant" in a hidden window: full session and an aborted (Esc) session. Checked: continuous `eeg.csv`, events in the right order, ratings, timeouts, `meta.json`. Screenshots of every screen.

### Needs the board
Real USB streaming, real signal check, real electrodes.

### Test steps
1. `platformio.ini` last line: `build_src_filter = +<stage7_eeg_stream/>`. Upload. In the Serial Monitor, type `info` + Enter (one JSON line), then `start` + Enter (numbers stream by), then `stop` + Enter.
2. **Close the Serial Monitor**, then start the app: `python python\stress_task\stress_task.py`.
3. Choose the XIAO's COM port, tick **Fake EEG (no hardware)** and **Quick test**, tick both safety items, and click Start. Go through the whole flow (about 3 min).
4. Open the new folder in `data/`. `eeg.csv` should have a `sample_index` with no jumps, and `meta.json` should say `"eeg_source": "fake_on_board"`, `"completed": true`, `"dropped_samples": 0`.
5. With the amp boards: untick Fake EEG and check that the signal-check flags say OK. Blink and clench your jaw to see them react. **Laptop on battery.**

---

## Part 2: the analysis (`python/analysis/`)

### What was built
One command, `python -m analysis.run --data <folder>` (run from the `python` folder):
1. Loads every session and converts ADC mV to µV at the electrodes: `mV × 1000 / (amp_gain × divider_ratio)`, from `meta.json`.
2. Cuts the baseline and every task block into non-overlapping **4-s sections**, with Fp1 and Fp2 aligned.
3. Filters each section **on its own**: subtract the mean, band-pass 1–40 Hz (Butterworth order 4 on each edge), 60 Hz notch (Q 10). That is 5 biquads, the same design as Stage 6's `bandpass_filter.h` / `notch_filter.h`, started "settled" at the first value. Filtering each section on its own means the ESP32 only needs the last 4 s to get the same numbers.
4. Rejects a section if either channel has clipping (≤ 100 / ≥ 3000 mV), a flat line (RMS < 1 µV), a blink or movement (peak-to-peak > 200 µV), strong 60 Hz (> 20 µV), or lost samples. It prints how many were rejected per participant and why.
5. Welch spectrum: 2-s Hann windows, 1-s steps (0–2, 1–3, 2–4 s).
6. Relative theta (4–<8 Hz), alpha (8–<13 Hz) and beta (13–<30 Hz) as a share of 1–<40 Hz, for Fp1 and Fp2 = **6 features**.
7. `log(feature / baseline median)`, using the median of that session's good baseline sections.
8. Labels: `--labels condition` (default: easy = 0, hard = 1) or `--labels rating` (block rated above that person's median = 1). The rule used is saved.
9. StandardScaler + logistic regression, tested **leave-one-participant-out**. Per participant and overall: accuracy, sensitivity, specificity, number correct, false alarms, missed, AUC, confusion matrix and ROC plot, plus the coefficients.
10. Exports `include/stress_model.h` and `models/stress_model.json`.
11. Exports `include/stress_model_testvector.h`: one raw section, its baseline medians, and the expected features and probability.

Also: `make_synthetic_data.py` (6 fake participants with planted problems), `self_check.py` (proves the math against scipy), and a README section.

### Tested in software (on fake data only)
- `python -m analysis.make_synthetic_data` then `python -m analysis.run --data data_synthetic`:
  - Every planted problem was caught: lost samples (S01), a 60 Hz burst (S02, 5 sections), clipping (S03), a flat channel (S06). Blinks rejected 12–21 sections per person; 15–21 of 85 sections were rejected per participant.
  - The gain-380 session (S04) was converted correctly.
  - Leave-one-participant-out: mean accuracy **0.69**, mean AUC **0.82**. The planted "weak responder" S05 stays near chance (AUC 0.60), as intended. The coefficients have the planted direction (alpha negative, beta positive).
  - Rating labels: mean accuracy 0.70, AUC 0.79.
- `python -m analysis.self_check`: **ALL PASSED**. The filter equals a plain loop exactly, the design matches `scipy.signal.butter`, Welch matches `scipy.signal.welch` (differences around 1e-15), the 60 Hz meter is correct, the exported files agree, and the test vector recomputes exactly (float input like the ESP32: 9e-7).
- Both generated headers compile with the ESP32 compiler.

### Needs real data
The current model is trained on **fake** data. It proves the pipeline works, not that it detects real stress. The rejection limits are reasonable guesses, so check them on your first real sessions.

### Test steps
```
cd python
python -m analysis.make_synthetic_data
python -m analysis.run --data data_synthetic
python -m analysis.run --data data_synthetic --labels rating --no-export
python -m analysis.self_check
```
Look at `analysis_results\data_synthetic_condition\` (report.txt, roc_curve.png, confusion_matrix.png, features.png).

**With the board and no electrodes** (a full pipeline test of Parts 1 + 2): run 2 sessions with **Fake EEG ticked and Quick test NOT ticked** (about 12 min each; IDs e.g. `T01`, `T02`). Quick tests are skipped by the analysis, because a 10-s baseline gives only 2 sections and at least 5 are needed. Then run `python -m analysis.run --data data --include-fake --no-export`. The hard blocks should come out clearly "higher stress", because the board's fake signal switches to stressed during them.

**With real participants:** `python -m analysis.run --data data --testvector-data data_synthetic`, then re-upload Stage 8 (see `TODO_FOR_WILL.md` #4).

---

## Part 3: Stage 8, live stress detection + camera (`src/stage8_live_stress/`)

### What was built
- **Stage 5, copied:** camera ring buffer, `sendTrigger` queue, SD saving, BROWSER mode, no-SD handling, WiFi off in RECORDING mode. `browser_mode.cpp` and `camera.cpp` are unchanged apart from the header name. All other stages are untouched.
- **EEG sampling** exactly like Stage 7 (A0 = Fp1, A1 = Fp2, hardware timer, 250/s), in its own high-priority task. An EEG task runs the detector.
- **Baseline:** after the camera starts, a 5 s countdown ("Sit still, eyes open, relax"), then 60 s = 15 sections with the same features and checks as Python. It keeps the median per feature, and restarts if fewer than 5 sections are good.
- **Live:** every second, the newest 4 s go through the exact Python steps, using only constants from `include/stress_model.h`. Either channel bad → `Poor signal`, no prediction. **3 predictions in a row ≥ 0.5** → `sendTrigger(probability, TRIGGER_FROM_EEG)`. The 10 s camera cooldown still applies.
- **Logging:** `stress_log.csv` in the session folder gets one row per baseline section and per prediction: time, quality flags, 6 relative powers, 6 features, probability, in-a-row count, trigger yes/no, signal. Only the camera task writes to SD: the EEG task hands it a queue. `events.csv` gains `source` (button/serial/eeg) and `score` columns.
- **Serial:** one readable line per prediction. Commands `selftest`, `rebaseline`, `fake` (`fake on/off`), `fake_stress on/off`, plus Stage 5's `t s w a b`, and `help`. **Commands need Enter.**
- The stress math (`stress_dsp.h`, `stress_detector.h`, `stress_selftest.h`, `fake_eeg.h`) has no Arduino code. `tools/stage8_host_test/` compiles those exact files on a laptop, and `python -m analysis.check_firmware` compares them with Python.
- `platformio.ini` now builds Stage 8. The README has a full Stage 8 section.

### Tested in software
- **Firmware builds** with `platformio run`, no warnings: RAM 31.4 %, flash 40.3 %.
- `tools/stage8_host_test` compiles as valid C++ against the real headers (ESP32 compiler, syntax check).
- `python -m analysis.check_firmware`, Part A: Stage 8's fake-signal test simulated in Python, with the board's timing and the exported model:
  - baseline 15/15 good
  - relaxed: mean p **0.30**, **0 triggers**
  - stressed: 69 of 80 predictions ≥ 0.5, first trigger **6 s** after "stress" starts
- Float rounding: I recomputed the test vector the way the board does (32-bit float DFT). Features differ from Python by about 1e-6, far inside the selftest's 1e-3 limit.
- **Not done:** running the C++ itself on the laptop (Part B). There's no C++ compiler here and installing one was blocked. See `TODO_FOR_WILL.md` #2.

### Needs the board
Everything at run time: `selftest` on the ESP32, timing, the fake-signal test, real electrodes, SD writing, camera triggers.

### Test steps
1. *(Laptop, optional but recommended)* `pip install ziglang`, then `cd python` and `python -m analysis.check_firmware`. Expect `ALL PASSED`, including Part B.
2. `platformio.ini` last line: `build_src_filter = +<stage8_live_stress/>`. SD card in. Upload, open the Serial Monitor.
3. Wait for the `RECORDING` banner and the `EEG STRESS DETECTOR` block.
4. Type `selftest` + Enter. Expect `[SELFTEST] PASS` (max feature difference about 0.00000x) and a time of tens of ms.
5. Type `fake` + Enter. Wait about 65 s for the countdown, 15 × `section N/15 good`, `DONE`, and `Live stress detection ON`.
6. Watch about 20 s: `p` around 0.3, no `TRIGGER`.
7. Type `fake_stress on` + Enter. Within about 5–10 s, `p` goes above 0.5, then `3/3 high -> TRIGGER sent to the camera`, then `[TRIGGER] Received from EEG stress detector`, then `[EVENT 01] ACCEPTED` and the 4 photos are saved. Later triggers within 10 s print `Ignored: cooldown active`.
8. Type `fake_stress off` + Enter. `p` should drop back to about 0.3.
9. Type `s` + Enter. The EEG lines should show triggers sent and 0 lost samples.
10. Check the card (type `w` + Enter for BROWSER mode, or read it on the laptop): `session_NNN/events.csv` has `source = eeg` with the probability, and `stress_log.csv` has a row per second.
11. *No SD card:* remove the card, press RESET, and repeat 5–7. The events print `NOT saved (no SD card) ... from eeg`. Nothing should crash.
12. *Real amp boards* (after `TODO_FOR_WILL.md` #1): `fake off` + Enter, sit still with eyes open for the baseline, then blink or clench to see `Poor signal`. Real stress detection only means something after retraining on real data (#4).

---

## Choices I made (worth knowing)

- **Baseline per session, not per participant.** Each session is normalized by its own baseline. That is the same as per participant when there's one session each, and it matches Stage 8, which records a fresh baseline every start.
- **Filters run per 4-s section**, starting settled at the first value (no start-up jump). This is what makes "the board gets the same numbers as Python" possible from a single 4-s test vector.
- **Band edges:** low edge included, high edge excluded, and total = 1 to under 40 Hz, so no frequency is counted twice.
- **Logistic regression** uses `class_weight="balanced"` and C = 1. The decision threshold is 0.5.
- **Stage 8:** commands are typed + Enter (needed for `selftest` and the other words). After a trigger, the 3-in-a-row count starts again from 0. A "Poor signal" second also resets it. Stage 8 keeps its mode setting under its own name (`stage8`), separate from Stage 5's.
- **Outputs:** `data_synthetic/` and `analysis_results/` are gitignored. `analysis_results` lists participant IDs and per-section results.
