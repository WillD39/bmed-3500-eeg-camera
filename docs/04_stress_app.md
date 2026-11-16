# 4. The stress-study app (and Capture mode)

A Python program for the laptop (`python/stress_task/`). It has two uses:

- **Study session**: runs the stress experiment on screen and records the EEG
  from the board (env:stream) at the same time. This is Phase 1's data.
- **Capture mode**: short labelled recordings to **test the signal** (noise
  floor, eyes open vs. closed, blinks). Not part of the study.

```
python/stress_task/stress_task.py       the screens (start here)
python/stress_task/app_settings.py      EVERY app setting: durations, task, signal checks, gains, Capture mode
python/stress_task/eeg_link.py          talks to the board, records eeg.csv + events.csv, simulator
python/stress_task/arithmetic.py        makes the arithmetic questions
python/stress_task/live_plot.py         the live plot (signal check + Capture mode)
python/stress_task/capture_mode.py      Capture mode: screen, table, charts, saving
python/stress_task/capture_features.py  Capture mode: band powers + time-domain features
```

## Setup (once per laptop)

1. Install **Python 3.10 or newer** from python.org. Tick **"Add python.exe to
   PATH"** and keep **"tcl/tk and IDLE"** (the window toolkit).
2. In the VS Code terminal, in the project folder:
   ```
   python -m venv python\.venv
   python\.venv\Scripts\activate
   pip install -r python\requirements.txt
   ```
   (If PowerShell blocks scripts: `Set-ExecutionPolicy -Scope CurrentUser
   RemoteSigned` once, or use `python\.venv\Scripts\python.exe` instead of
   `python`.)

## Starting it

1. Upload **env:stream** to the board, and close the Serial Monitor (only one
   program can use the port).
2. **Laptop on battery** if electrodes are on a person.
3. `python\.venv\Scripts\activate`, then `python python\stress_task\stress_task.py`.

**Start screen:**
- **Participant ID**: a code like `P01`, **never a name** (session only).
- **EEG source**: the XIAO's COM port (Espressif boards are listed first), or
  **`Simulated (no board)`**, which makes fake EEG on the laptop.
- **Fake EEG (no hardware)**: the XIAO sends its fake signal instead of reading
  the pins.
- **Quick test**: short durations; the whole session in about 3 minutes.
- Safety: **Laptop is unplugged** and **Participant has given consent**.
- **Start session** needs the ID, the source and both safety ticks.
  **Capture mode (signal tests)** needs only the source and the battery tick.

## The study session

| Part | Normal | Quick test |
|---|---|---|
| **Signal check** (operator): live plot + a flag per channel: OK, FLAT LINE, CLIPPING, VERY LARGE, STRONG 60 Hz | until you continue | |
| **Baseline**: fixation cross, eyes open, "Sit still and relax" | 60 s | 10 s |
| **Practice**: arithmetic; measures the average response time (RT) | 5 min | 30 s |
| **Easy condition**: blocks of arithmetic, time limit = 3 × average RT, neutral feedback | 5 × 30 s | 2 × 10 s |
| **Hard condition**: limit = 0.9 × average RT (at least 1 s), "Wrong"/"Too slow", a countdown bar, and a performance bar that always shows the participant below a fake "average" | 5 × 30 s | 2 × 10 s |
| After every block: **stress rating** 1–10, then **rest** (fixation cross) | 20 s rest | 5 s rest |
| **End**: "Done, thank you" + debrief | | |

- Each question is an expression with a one-digit answer (e.g. `12 − 3 × 2`),
  answered with the number keys or by clicking 0–9.
- **Esc** stops the session (it asks first); everything so far is kept and
  `meta.json` says `"completed": false`. **F11** = full screen.
- The grey line at the bottom shows samples saved, rate and lost samples. It
  turns **red** if no data arrives.
- With fake EEG (simulated or on the board), the signal becomes "stressed"
  during hard blocks, so the analysis has a difference to find.

### What a session saves

`data/<participant_id>_<date>_<time>/` (`data/` is git-ignored: **never commit
or share participant data**):

**`eeg.csv`**: one row per sample, 250 per second.

| Column | Meaning |
|---|---|
| `sample_index` | 0, 1, 2 … one every 4 ms. **Use it for timing**: seconds = `sample_index / 250`. A jump = lost samples. |
| `host_time` | seconds since the session started, when the laptop *received* the line (jitters a few ms; a cross-check) |
| `ch1_mV`, `ch2_mV` | Fp1 and Fp2, mV at the ADC pin, DC level not removed |

**`events.csv`**: one row per event, stamped with the newest `sample_index`, so
events and EEG line up (within the USB delay of a few ms).

| Event | Details |
|---|---|
| `session_start`, `session_end` / `session_aborted` | |
| `signal_check_start`, `signal_check_end` | final quality flags |
| `baseline_start`, `baseline_end` | |
| `practice_start`, `practice_end` | average RT and both time limits |
| `condition_start`, `condition_end` | `condition=easy` or `hard` |
| `block_start`, `block_end` | `condition`, `block` number |
| `question_shown`, `question_answered`, `question_timeout`, `question_unanswered` | the question, answer, `correct=yes/no`, `rt_ms` |
| `rating` | `value=1..10` (+ condition and block) |
| `rest_start`, `rest_end` | |
| `fake_stress_on`, `fake_stress_off` | fake EEG only |
| `dropped_samples` | `missing=N` (a gap in `sample_index`) |
| `stream_stalled`, `stream_restarted`, `stream_resumed` | no data for 2 s / the board restarted (the app restarts the stream and `sample_index` keeps counting up) |
| `board_message`, `connection_lost` | `#` lines from the board, USB unplugged |

**`meta.json`**: participant ID, times, completed or not, EEG source (`real`,
`fake_on_board` or `simulated`), sample rate, `amp_gain`, `divider_ratio`,
`total_gain`, `channel_amp_gains`, the board's `info`, average practice RT, time
limits, durations and settings, results per condition, all ratings, recording
counts (samples, lost samples, restarts).

The analysis reads these three files: [05_analysis_and_model.md](05_analysis_and_model.md).

## Capture mode (signal tests)

Short labelled captures ("off-head shorted", "eyes closed" …), compared side
by side. Start it with **Capture mode (signal tests)** on the start screen.

**The screen:**
- The same live plot as the signal check, with the scale also in µV.
- **Label** (`off-head shorted`, `saline sponge`, `eyes open`, `eyes closed`,
  `blink`, `jaw clench`, or your own), **Duration** (default 10 s), **Capture**
  (or Enter). Each capture records **1 extra second first** so the 1 Hz filter
  can settle; that second is left out of the numbers.
- **Simulated signal** (simulated board only): `eyes open (normal)`, `eyes
  closed (strong alpha)` (3× alpha) or `shorted inputs (noise only)`. Picking a
  label picks the matching one.
- **Captures** tab, one row per channel: absolute power (µV²) and relative
  power (%) in **delta 1–4, theta 4–8, alpha 8–13, beta 13–30, gamma 30–40 Hz**,
  the **peak frequency**, **RMS, peak-to-peak, variance, zero crossings/s,
  Hjorth mobility and complexity**, the **60 Hz hum before filtering**, and lost
  samples.
- **Band power chart** tab: bars per capture (absolute, log scale, or relative).
- **Compare (dB vs. reference)** tab: pick a reference label. Every other label's
  band power relative to it in **dB = 10 × log10(power / reference power)**, with
  repeated captures averaged. With a noise reference (`off-head shorted` or
  `saline sponge`) that is the **signal-to-noise ratio per band**. +3 dB = 2×
  the power, +10 dB = 10×, +20 dB = 100×.

**How the numbers are computed** (`capture_features.py`), in µV at the
electrodes, with each channel's own gain (`CHANNEL_AMP_GAINS`, else the board's):
the same filters as the analysis (1–40 Hz band-pass + 60 Hz notch), the same
Welch spectrum (2-s Hann windows every 1 s), band power = the spectrum added up
over the band; the time-domain features on the filtered signal. The bands are
`CAPTURE_BANDS` in `app_settings.py`; the time-domain features are the list
`TIME_DOMAIN_FEATURES` in `capture_features.py`.

**Saved:** `data_captures/<date>_<time>/` (git-ignored), made at the first capture:
`captures.csv` (one row per capture and channel, every feature),
`capture_01_<label>.csv` … (raw samples; `analyzed = 0` marks the warm-up
second) and `meta.json` (source, gains, exactly how the numbers were computed).

### Noise-floor test (inputs shorted, or saline sponge)

How much noise the amp boards + ADC add with **no brain signal**.

1. Laptop on battery. Amp boards wired to the XIAO as usual, env:stream
   running. **No person connected.**
2. Connect each amp board's electrode inputs together (+, − and
   reference/bias), or put all electrodes on a **sponge soaked in salt water**.
3. Capture mode → label `off-head shorted` (or `saline sponge`), 10 s, **three
   times**.
4. Read the **Captures** table:
   - **RMS** = the noise floor in 1–40 Hz at the electrodes. Under about 1 µV
     is good, a few µV usable, tens of µV a problem (wiring, wrong gain,
     interference).
   - **60 Hz** = mains pickup.
   - The three repeats should agree within a few dB.
5. Keep this folder: it's the reference for the SNR below.

### Eyes-open vs. eyes-closed test (alpha)

Closing the eyes makes alpha (8–13 Hz) stronger. It's the standard check that
you are recording real EEG.

1. Same Capture-mode session as the noise floor, so the reference is in the
   same folder. Electrodes on Fp1/Fp2 (+ reference), good contact. The person
   sits relaxed, jaw loose. Laptop on battery.
2. `eyes open` 10 s (looking at one spot, few blinks), then `eyes closed` 10 s
   (start ~2 s after closing). Alternate **× 3**.
3. Optional: `blink` (raises delta and peak-to-peak) and `jaw clench` (raises
   beta and gamma: muscle).
4. Read the results:
   - **Captures**: eyes closed has a higher **alpha %**, a **peak at 8–12 Hz**
     and more alpha µV².
   - **Compare**, reference `eyes open`: eyes closed's **alpha dB is clearly
     positive**. Several dB is typical at the forehead.
   - **Compare**, reference `off-head shorted`: every band well above 0 dB
     (about +10 dB or more is good). A band near 0 dB is mostly amp noise.
5. No alpha increase? Check contact and gain, keep the person relaxed, try 30 s.

With `Simulated (no board)` the same steps work without hardware: eyes closed
gives about +10 dB alpha over eyes open and about +40 dB over shorted.

## Settings

All app settings are in **`python/stress_task/app_settings.py`**: durations,
quick-test durations, condition order, time-limit factors, difficulty, fake
average, debrief text, folders, `CHANNEL_AMP_GAINS`, the signal-check limits
(flat, clipping, very large, 60 Hz), stream timing, and Capture mode's labels,
duration, bands and warm-up. Every one is explained in
[07_settings_guide.md](07_settings_guide.md#the-stress-study-app-pythonstress_taskapp_settingspy).

## Safety and ethics

- **Electrical safety:** laptop on battery and nothing wall-powered in the
  circuit whenever electrodes are on a person.
- **Consent first**, and participants can stop at any time (Esc).
- **The hard condition is designed to be stressful and uses deception** (the
  fake "average", impossible time limits). Run it only as approved for your
  course (and IRB, if it applies), and **debrief every participant**.
- **Privacy:** IDs only, never names. `data/` and `data_captures/` are
  git-ignored: never commit, upload or share participant data outside the
  storage your approval allows.
- A student research setup, **not a medical device**.

Next: [05_analysis_and_model.md](05_analysis_and_model.md).
