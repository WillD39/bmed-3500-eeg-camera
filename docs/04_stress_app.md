# 4. The stress-study app (and Capture mode)

A Python program for the laptop (`python/stress_task/`). It has two uses:

- **Study session**: runs the stress experiment on screen and records the EEG
  from the board (env:stream) at the same time. This is Phase 1's data.
- **Capture mode**: short labelled recordings to **test the signal** (noise
  floor, eyes open vs. closed, blinks). Not part of the study.
- **Calibration mode**: measures each channel's **amp gain** with a function
  generator and a resistor attenuator (no person connected).

```
python/stress_task/stress_task.py       the screens (start here)
python/stress_task/app_settings.py      EVERY app setting: durations, task, signal checks, gains, Capture mode
python/stress_task/eeg_link.py          talks to the board, records eeg.csv + events.csv, simulator
python/stress_task/arithmetic.py        makes the arithmetic questions
python/stress_task/live_plot.py         the live plot (signal check + Capture mode)
python/stress_task/capture_mode.py      Capture mode: screen, table, charts, saving
python/stress_task/capture_features.py  Capture mode: band powers + time-domain features
python/stress_task/calibration_mode.py  Calibration mode: screen, results, frequency response, Save gains
python/stress_task/calibration_math.py  Calibration mode: the sine fit, the gain, the cutoffs
python/stress_task/calibration.json     the gains "Save gains" stored (git-ignored, made on your bench)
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
  **Calibration (amp gain)** needs only the source; its screen then makes you
  confirm that no person is connected.

## The study session

| Part | Normal | Quick test |
|---|---|---|
| **Signal check** (operator): live plot + a flag per channel: OK, FLAT LINE, CLIPPING, VERY LARGE, STRONG 60 Hz | until you continue | |
| **Baseline**: fixation cross, eyes open, "Sit still and relax" | 60 s | 10 s |
| **Practice**: arithmetic; measures the average response time (RT) | 1 min | 30 s |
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
- **If the board stops sending** (it has happened mid-session, with no error):
  the session keeps going and the app reconnects by itself. After 2 s it asks
  the board to start again; after 5 s it closes and reopens the USB port; then
  every 6 s it **resets the board through the USB cable** (like its RESET
  button) and reopens the port, until data comes back. The red line says
  `reconnecting by itself (try N)`. Don't stop the session: the time without
  data becomes a hole in `sample_index`, and the analysis leaves it out (it
  rejects every section with lost samples). A pulled cable or a laptop that
  slept works the same way: plug it back in and the app picks it up. Settings:
  `AUTO_RECONNECT` and the `RECONNECT_*` lines in `app_settings.py`.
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
| `reconnected`, `reconnect_failed`, `board_reset` | the app reopened the USB port by itself (`try N`; `reset the board and reopened` from try 2), a try that couldn't open the port yet, the app reset the board through the USB cable |

**`meta.json`**: participant ID, times, completed or not, EEG source (`real`,
`fake_on_board` or `simulated`), sample rate, `amp_gain`, `divider_ratio`,
`total_gain` (the board's), `channel_amp_gains` + `channel_amp_gains_source` (the
per-channel gains the app used), the board's `info`, average practice RT, time
limits, durations and settings, results per condition, all ratings, recording
counts (samples, lost samples, restarts, `reconnects`).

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
- **Captures** box: how many captures one click makes (default 1). With **2 or
  more** (up to 100), a **3-2-1 countdown** with a beep each second comes first,
  then the captures run **back to back** with the same label and duration, and
  a beep marks the end. Handy with the electrodes on: set e.g. 20 × 10 s of
  `eyes closed`, click once, close your eyes, and open them at the final beep.
  The status line shows "Capture 3 of 20". **Stop** ends the run at once (the
  capture in progress is not saved; the finished ones are). Each capture of a
  run is a normal capture: its own row, its own raw file. A capture with lost
  samples is saved and flagged, and the run carries on.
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

## Calibration mode (amp gain)

Measures each channel's **amp gain** (electrodes → amp board output: the same
thing as `AMP_GAIN`), so every µV number is right. The gain trimmer makes it
unknown and possibly different per channel.

> **No person may be connected:** the function generator is mains-powered. The
> screen won't measure until you tick **"No person is connected"**.

**Bench setup:**

```
function generator ──[ R_top 100 kΩ ]──┬──► BIO+ of the channel under test
                                       │
                                  [ R_bottom 100 Ω ]
                                       │
generator ground ──────────────────────┴──► BIO− and GND of that amp board
                                            (generator ground = circuit ground)
amp board ─► A0 / A1 of the XIAO running env:stream (no divider) ─► USB ─► the app
(central board: battery switch and amp switch on)
```

The attenuator divides by ~1001, so **0.2 Vpp** from the generator is ~200 µVpp
at the amp input: EEG-sized. **Start at about 0.2 Vpp.** The amp boards run on
3.3 V, so their output can swing at most ~3 Vpp, and with the trimmer turned up
(Ty's notes reached ~5000×) 1 Vpp would already clip. If the row says CLIPPED,
lower it; if the sine is tiny and noisy, raise it. **Measure the generator
amplitude with the oscilloscope** (set the generator's output to High-Z) (at the generator output, with the attenuator
connected) and **measure R_bottom with a multimeter** if you can: both go
straight into the gain.

**Starting it:** start screen → EEG source (the XIAO with **env:stream**, or
`Simulated (no board)`) → **Calibration (amp gain)**.

**Measuring:**
1. Tick **No person is connected**.
2. **Channel** (CH1 Fp1 or CH2 Fp2), **Frequency** (default 10 Hz; the list holds
   the suggested sweep), **Generator (Vpp)** from the scope, **R_top / R_bottom**
   (default 100000 / 100). The screen shows the input at the amp in µVpp.
3. **Measure** (or Enter). It records 10 s (`CALIBRATION_SECONDS`), drops the
   first 2 s (`CALIBRATION_SETTLE_S`, the amp's ~0.45 Hz high-pass settling) and
   analyses the rest. Below ~0.6 Hz it records longer: at least 5 cycles.
4. **Fit check** tab: the analysed signal as dots, the fitted sine as a line
   (live while recording). The dots should sit on the line.

**How a measurement is computed** (`calibration_math.py`):
- Stage 7 streams **mV at the ADC pin**. The AFE output = ADC mV ÷ the divider
  ratio (from the board's `info`; 1.0 on our boards, which have no divider).
- A **least-squares sine fit at the known frequency** (sine, cosine and an
  offset), using the board's sample times: amplitude → **output Vpp**; offset →
  **DC level** (and its distance from the 1.65 V resting level, `AFE_BIAS_MV`); what the fit doesn't
  explain → **noise** (mV RMS at the AFE output, and µV at the input).
- **Gain = output Vpp / input Vpp**, and in dB: 20 × log10(gain).
- Also: the **measured sample rate** (samples / laptop time; should be ~250/s),
  and a check that the signal really is at the typed frequency.
- **Clipping:** if any analysed reading is near the ADC's rails (≤ 100 or
  ≥ 3000 mV), the row says **CLIPPED**, **no gain is computed**, and the screen
  tells you to lower the generator amplitude.

**Results** tab: one row per measurement (channel, frequency, input µVpp, output
mVpp, gain, gain dB, DC, DC − 1.65 V, noise, clipped, notes).

**Frequency response:** measure the suggested sweep (**0.2, 0.5, 1, 2, 5, 10, 20,
30, 40, 50, 60, 80 Hz**, starting with 10 Hz) on each channel, then **Plot
frequency response**: gain (dB) vs frequency (log axis) per channel, a dashed
line 3 dB below each channel's 10 Hz gain, and the **low and high −3 dB
cutoffs** found by interpolation. Expect about 0.45 Hz and ~47 Hz (the AFE's
~0.45 Hz high-pass and ~45 Hz low-pass from Ty's schematic, measured relative
to 10 Hz, which is already ~0.2 dB below the peak). If your boards carry the
component list's other values, expect about 0.5 Hz and ~42 Hz. At 60 Hz mains hum adds to the signal; above
~60 Hz the board's own 80 Hz anti-aliasing filter also lowers it.

**Save gains:** each channel's gain at 10 Hz (`CALIBRATION_REFERENCE_HZ`; the
median if you measured it several times; clipped rows don't count) goes into
**`python/stress_task/calibration.json`** (git-ignored; it belongs to this bench).
A channel with no 10 Hz row keeps its previous value. From then on the app
uses these gains (Capture mode µV, and `channel_amp_gains` in each session's
`meta.json`) unless `CHANNEL_AMP_GAINS` in `app_settings.py` is set. The button
also prints:
- the firmware serial command, e.g. `gain 975.4 1170.5`. **The board programs
  don't have this command yet** (planned); until they do, use the
  `hardware_config.h` line below
- the line to paste into `include/hardware_config.h`, e.g.
  `const float AMP_GAIN = 1073.0;` (one gain for both channels today: their
  average)

**Saved:** `data_captures/calibration/<date>_<time>/` (git-ignored): `results.csv`,
`cal_NN_chC_<freq>Hz.csv` (raw samples, the AFE output and the fitted sine;
`analyzed = 0` for the settle time), `meta.json` (source, divider, settings, the
method), and `gains_saved.json`.

**Without hardware:** with `Simulated (no board)` the simulated amp boards have
mid-band gains **1000 (CH1) and 1200 (CH2)**, first-order roll-offs at 0.45 Hz
and 45.2 Hz (Ty's schematic), and the real board's resting level, supply,
divider and 80 Hz anti-aliasing filter (read from `include/hardware_config.h`),
plus noise and hum. The fake signal is generated at the frequency and
amplitude you type. A 10 Hz measurement gives about 975 / 1170 (the gain at
10 Hz, ~2.5% below mid-band because of the 45 Hz low-pass). The
summary shows the simulator's true gain next to the measured one.

## Settings

All app settings are in **`python/stress_task/app_settings.py`**: durations,
quick-test durations, condition order, time-limit factors, difficulty, fake
average, debrief text, folders, `CHANNEL_AMP_GAINS`, the signal-check limits
(flat, clipping, very large, 60 Hz), stream timing, Capture mode's labels,
duration, bands and warm-up, and Calibration mode's duration, settle time,
attenuator defaults, sweep and reference frequency.

**Which gain the app uses, per channel** (first match): `CHANNEL_AMP_GAINS` if
that entry isn't `None` → the gain in `calibration.json` → the board's
`AMP_GAIN`. Each session's `meta.json` records the gains used
(`channel_amp_gains`) and where each came from (`channel_amp_gains_source`). Every one is explained in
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
