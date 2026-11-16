# TODO for Will

Things I couldn't do myself, or decisions that are yours. Most important first.

## 1. Set the real amp gain (before recording anyone)

Stage 7 and Stage 8 both say `AMP_GAIN = 1990.0`. In the lab, the "Inst Amp Gain" pot looked closer to **about 380×**. The gain doesn't change the stress features (relative band power cancels it), but every µV quality limit depends on it: blink rejection, flat line, 60 Hz. A wrong gain makes the analysis and Stage 8 reject the wrong sections.

1. Measure the gain of each amp board, for example with the function generator through a voltage divider. Make sure no person is connected.
2. Put the number in **both** places:
   - `src/stage7_eeg_stream/stage7_eeg_stream.cpp`, `const float AMP_GAIN = ...;`
   - `src/stage8_live_stress/eeg_stress.cpp`, `const float AMP_GAIN = ...;`
3. Re-upload Stage 7 before recording. The app stores the gain in each session's `meta.json`, and the analysis reads it from there.
   - If you already recorded sessions with the wrong gain: fix `amp_gain` and `total_gain` in those `meta.json` files by hand.

## 2. Run the C++ part of the laptop check (5 minutes, one time)

There is no C++ compiler on this laptop, and the sandbox wouldn't let me install one. So Stage 8's C++ stress code was **compiled** (with the ESP32 compiler) but never **run**. `python -m analysis.check_firmware` can compile it for the laptop and compare every number with Python, once a compiler exists:

```
python\.venv\Scripts\activate
pip install ziglang
cd python
python -m analysis.check_firmware
```

Expect `ALL PASSED`, with Part B showing `the board's selftest code PASSES on the laptop` and `features: max difference ...e-06`. If anything in Part B fails, send me the output.

## 3. Test Stage 8 on the board

Follow **"Testing with the fake signal"** in the README's Stage 8 section, or the Part 3 steps in `SUMMARY_FOR_WILL.md`. The first thing to type is `selftest` + Enter. It must say `PASS`.

## 4. Retrain on real data (the current model is FAKE)

`include/stress_model.h` was trained on `data_synthetic` (fake participants), so it shows the pipeline works, not that it detects real stress. After you've recorded real participants:

```
cd python
python -m analysis.run --data data --testvector-data data_synthetic
```

Then upload Stage 8 again and run `selftest`.

- `--testvector-data data_synthetic` keeps real EEG out of `include/stress_model_testvector.h`. Without it, that file would hold 4 s of a real participant's EEG (no ID). Only leave the flag off if your approval allows committing that.
- Check the rejection table on the first real sessions. `LINE_NOISE_MAX_UV = 20` and `PEAK_TO_PEAK_MAX_UV = 200` in `python/analysis/settings.py` are reasonable guesses, not tuned values.

## 5. Decide: counterbalance the condition order

The app always runs easy, then hard. With `--labels condition`, the model could learn "later in the session" (drying electrodes, fatigue) instead of "stressed". Setting `CONDITION_ORDER = ("hard", "easy")` in `python/stress_task/stress_task.py` for half the participants removes that problem.

## 6. Merge the branch when you're happy

All three parts are on a local branch, **`stress-pipeline`**, in 4 commits. Nothing was pushed. To make it your main branch and upload it:

```
git switch main
git merge stress-pipeline
git push
```

`platformio.ini` now builds **Stage 8**. Change the last line back to `+<stage7_eeg_stream/>` for recording sessions with the app.
