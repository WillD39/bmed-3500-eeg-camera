# 5. The analysis and the model

The analysis (`python/analysis/`) turns the recorded sessions into a stress
model and tests it honestly. It then **exports** the model as numbers the board
can use. Every setting it uses is in `python/analysis/settings.py`.

```
 data/<session>/eeg.csv ─┐
 events.csv, meta.json ──┴─► 1 load ─► 2 cut into 4-s sections ─► 3 filter ─► 4 reject bad sections
                                                                                       │
   include/stress_model.h ◄─ 11 export ◄─ 10 final model ◄─ 9 test on new people ◄─ 8 labels
   models/stress_model.json                                                            ▲
   include/stress_model_testvector.h                    7 compare with the person's own baseline
                                                                                       ▲
                                                5 Welch spectrum ─► 6 relative band powers
```

## Running it

From the **`python` folder**, with the virtual environment active:

```
cd python
python -m analysis.make_synthetic_data                                # 6 FAKE participants -> data_synthetic/
python -m analysis.run --data data_synthetic                          # the whole analysis on them
python -m analysis.run --data data --testvector-data data_synthetic   # the real recordings
python -m analysis.run --data data --labels rating --no-export        # labels from the ratings instead
python -m analysis.self_check                                         # the math vs. scipy, files agree
```

| Option | Meaning |
|---|---|
| `--labels condition` | default: easy blocks = 0 (lower stress), hard blocks = 1 (higher stress) |
| `--labels rating` | a block rated **above that participant's median** = 1, otherwise 0 |
| `--no-export` | don't overwrite the model files (to try things out) |
| `--testvector-data data_synthetic` | take the test-vector section from fake data, so no real EEG goes into the repo |
| `--out FOLDER` | where the report and plots go (default `analysis_results/<data>_<labels>/`) |
| `--include-quick`, `--include-fake` | also use Quick-test sessions / fake-EEG sessions (skipped by default) |

**Every export changes `include/stress_model.h`, so re-upload env:live_stress
afterwards** and type `selftest`.

## Step by step, and why

### 1. Load, and convert to microvolts
Each session's `eeg.csv` is in **mV at the ADC pin**. It is converted to **µV at
the electrodes**: `µV = mV × 1000 / (amp_gain × divider_ratio)`, both from that
session's `meta.json`. Lost samples become gaps (NaN).

*Why:* the quality limits (blinks, flat line) are about the real brain signal
in µV. A session recorded with a different gain still gets the right numbers.

### 2. Cut into 4-second sections
The baseline (60 s → 15 sections) and every task block (30 s → 7 sections) are
cut into **non-overlapping 4-s sections** (1000 samples), Fp1 and Fp2 at the
same samples. Leftover time at the end of a block isn't used.

*Why 4 s:* long enough for a clean spectrum (three 2-s pieces, below), short
enough that the board can react within seconds and that a blink spoils only
one section. See [09_decisions.md](09_decisions.md#4-second-sections).

### 3. Filter each section on its own
Subtract the section's mean (removes the ~1650 mV DC level), then:
- **band-pass 1–40 Hz**: Butterworth, order 4 on each edge (a 4th-order
  high-pass at 1 Hz + a 4th-order low-pass at 40 Hz)
- **60 Hz notch**, Q = 10

That is 5 "biquads" (small filter steps), the same design as
`include/bandpass_filter.h` / `notch_filter.h`. They run in double precision,
starting **settled** at the first value, so there is no start-up jump.

*Why:* below 1 Hz is drift and sweat; above 40 Hz is mostly muscle and mains
hum. *Why each section on its own:* the board only keeps the last 4 s, and this
way it gets **exactly** the same numbers as Python from those 4 s.

### 4. Reject bad sections
A section is thrown away if **either** channel has:

| Problem | Rule (settings.py) | Usual cause |
|---|---|---|
| clipping | a raw reading ≤ 100 or ≥ 3000 mV | loose electrode, big movement |
| flat line | filtered RMS < 1 µV | dead channel, lead off |
| too big | filtered peak-to-peak > 200 µV ("±100 µV") | blink, movement |
| strong 60 Hz | 60 Hz amplitude > 20 µV before the notch | poor electrode contact |
| missing samples | any gap in `sample_index` | USB hiccup |

The report says, per participant, how many sections were rejected and why.

*Why:* one blink has more power than minutes of EEG and would swamp the band
powers. Keeping Fp1 and Fp2 paired keeps the 6 features together.

### 5. Welch spectrum
Three **2-s pieces** of each section (0–2, 1–3, 2–4 s), each minus its own mean,
times a **Hann window**, Fourier-transformed, and the three power spectra
averaged. Frequencies come in steps of 0.5 Hz.

*Why:* one FFT of noisy EEG is very jumpy. Averaging overlapping pieces makes
it much steadier (the Welch method). The Hann window stops the cut edges from
smearing power across frequencies.

### 6. Relative band power (the features)
Add up the spectrum in each band and divide by the total from 1 to 40 Hz:

| Band | Hz (low edge in, high edge out) | Roughly |
|---|---|---|
| theta | 4 – <8 | drowsy, mental effort |
| alpha | 8 – <13 | relaxed, eyes closed; goes **down** with effort/stress |
| beta | 13 – <30 | alert, active thinking; tends to go **up** with stress |

3 bands × 2 channels = **6 features** (Fp1_theta, Fp1_alpha, Fp1_beta, Fp2_…).

*Why relative:* it's a share (0–1), so it doesn't depend on the amp gain or on
how well each electrode touches the skin. Those change from person to person
and day to day.

### 7. Compare with the person's own baseline
For each session, the **median** of each feature over its good baseline
sections is that person's "normal". Every section becomes
**log(feature / baseline median)**: 0 = same as at rest, negative = less,
positive = more. A session with fewer than 5 good baseline sections is skipped.

*Why:* people's EEG differs a lot; what matters is the change from their own
rest. *Why the log:* doubling and halving become +0.69 and −0.69, the same size
in opposite directions. *Why the median:* one odd section can't pull it.

### 8. Labels
`--labels condition` (default): easy = 0, hard = 1. `--labels rating`: above
the participant's own median rating = 1. The rule used is saved with the model.

### 9. Test on new people (leave-one-participant-out)
The model is a **StandardScaler** (each feature shifted and scaled to average 0,
spread 1) followed by **logistic regression** (a weighted sum of the 6
features, squashed into a probability 0–1).

For each participant in turn: train the scaler and the model on **everybody
else**, then predict this participant's sections. The report gives, per
participant and overall:

| Number | Meaning |
|---|---|
| accuracy | share of sections labelled correctly (threshold 0.5) |
| sensitivity | share of higher-stress sections caught |
| specificity | share of lower-stress sections left alone |
| false alarms | lower-stress sections called "higher stress" |
| missed | higher-stress sections not caught |
| AUC | 0.5 = guessing, 1.0 = perfect, at every threshold (the ROC curve) |

*Why:* the board will meet **new** people. Testing on someone whose data was
also used for training would make the model look better than it is. See
[09_decisions.md](09_decisions.md#leave-one-participant-out-testing).

### 10. The final model
Trained on **all** participants. Its 6 coefficients are printed: positive =
"more of this feature → more likely higher stress".

### 11. Export
- **`include/stress_model.h`**: every number the board uses: the filter
  coefficients, window sizes, band bins, rejection limits, scaler means and
  spreads, coefficients, intercept, threshold. Generated: change
  `settings.py` and rerun, never edit by hand.
- **`models/stress_model.json`**: the same, readable.
- **`include/stress_model_testvector.h`**: one 4-s raw section + its baseline
  medians + the features and probability Python computed. The board's
  `selftest` runs its own code on it and must match within 0.001.
  **Privacy:** trained on real data, this file holds 4 s of a real person's EEG
  (no ID). Use `--testvector-data data_synthetic` unless your approval allows it
  in the repo.

## What you get

`analysis_results/<data>_<labels>/` (git-ignored; it lists participant IDs):

| File | Contents |
|---|---|
| `report.txt` | the whole printout |
| `sections.csv` | one row per section: quality, reasons, RMS, peak-to-peak, 60 Hz, the 6 relative powers, the 6 features, label, test probability |
| `per_participant.csv` | the test table |
| `roc_curve.png` | blue = all participants, grey = each one, orange dot = the 0.5 threshold |
| `confusion_matrix.png` | correct / false alarms / missed |
| `features.png` | each feature for baseline, lower and higher stress |
| `run_info.json` | which data, which label rule, the test-vector numbers |

On the fake data: mean accuracy about **0.69**, mean AUC about **0.82**. The
planted "weak responder" S05 stays near guessing, as intended.

## The fake data

`python -m analysis.make_synthetic_data` makes 6 fake participants in the app's
exact format. In their hard blocks alpha is lower and beta higher, by a
different amount each (S05 barely reacts). They also have planted problems:
S01 lost samples, S02 a 60 Hz burst, S03 an electrode pop (clipping), S06 a flat
channel, and S04 was "recorded" at gain 380. `data_synthetic/` is git-ignored.
These are **not** real people: they prove the pipeline works, and they supply
the board's self-test section (`--testvector-data data_synthetic`), so no real
EEG ends up in the repo. Until 2026-12-06 the model in the repo was trained on
them; since then it is trained on real recordings (see below).

## The current model (2026-12-06)

Trained on 5 real participants (4 from the study team + 1 outside person),
kept in `data/MathData/` (git-ignored). Made with, from the `python` folder:
`python -m analysis.run --data data/MathData --testvector-data data_synthetic`.

How well it works on a person it never saw (leave-one-participant-out):
**AUC 0.56, accuracy 0.54**. That is only slightly better than guessing. The
outside participant, tested on a model trained on the 4 team members, got AUC
0.56, and at threshold 0.5 every one of his sections came out "lower stress".
So it shows the whole system working, not a reliable stress detector. Simpler
feature sets (beta alone, or beta/alpha + theta/beta ratios) scored a little
higher (AUC ~0.6) but not clearly enough with 5 people to switch; the 12
time + frequency features did worse (AUC 0.50). More participants who don't
know the design are the main way to improve it.

## Before trusting a model trained on real data

1. Check the gain in each session's `meta.json` (`amp_gain`).
2. Look at the rejection table: if most sections fail one rule, look at those
   rows in `sections.csv` before loosening the limit.
3. Look at `features.png`: do lower and higher stress actually differ?
4. Per-participant AUC: who is near 0.5, and why?
5. Counterbalance the condition order (`CONDITION_ORDER` in
   `app_settings.py`), or the model may learn "later in the session" instead
   of "stressed".

Next: [06_live_detection.md](06_live_detection.md).
