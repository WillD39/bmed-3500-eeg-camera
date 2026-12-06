# 9. Decisions: why we did it this way

Each choice, the reason, and what we gave up. If you change one of these,
read its entry first.

## Signal and hardware

### Oversampling x8 with an 80 Hz low-pass
**Choice:** the ADC reads each channel 2000 times per second; a steep digital
low-pass (80 Hz, order 8) removes everything above 80 Hz; then every 8th value
is kept → 250 samples/s.
**Why:** an ADC can only tell frequencies apart up to half its rate. At 250/s,
mains-hum harmonics fold into the EEG band: 240 Hz looks exactly like 10 Hz
(alpha!). The amp boards' analog filter only rolls off ~10 dB per decade, so
those harmonics do reach the ADC, and once folded no filter can remove them.
Reading 8× faster lets a digital filter remove them first. In simulation, a
folded 10 Hz spike dropped from 150 mV to 0.016 mV.
**Cost:** ~20% of one CPU core for sampling. We couldn't change the analog front end.

### 250 samples per second
**Why:** comfortably above twice the highest EEG frequency we use (40 Hz), a
round number of samples per 4 ms, and light enough for USB streaming
(~6 KB/s). Everything (filters, model) is designed for 250, so changing it
means retraining.

### Forehead electrodes Fp1 and Fp2
**Why:** no hair, so quick to place, comfortable and good contact, and the
forehead is where a wearable would sit. **Cost:** blinks and eye movements
show up big (handled by rejecting those sections), and alpha is weaker than at
the back of the head.

### Battery only when electrodes are on a person
**Why:** the amp boards aren't medical-grade isolated. With a wall-powered
laptop, charger or instrument in the circuit, a fault could put mains current
through the electrodes. On battery there is no such path, and much less
60 Hz noise. The app makes the operator confirm it every time.

### WiFi off while recording
**Why:** the WiFi radio sends strong bursts that couple into the tiny µV
signals. RECORDING mode never starts WiFi (and turns it off explicitly), and a
power-up always starts in RECORDING mode, so WiFi can't come on by surprise
next to the electrodes. BROWSER mode (WiFi on) records nothing.

### One task writes to the SD card
**Why:** the Arduino SD library isn't safe when two tasks use it at once. That
corrupts files or the whole card. Only the camera task writes in RECORDING mode
(and loop() in BROWSER mode, when nothing records). Stage 8's EEG task puts its
log lines in a queue and the camera task writes them after each photo.
**Cost:** log lines reach the card up to 2 s late (they're printed live anyway).

### Sample numbers from the hardware timer
**Why:** if a sample is ever lost (a busy CPU, a slow laptop), its number is
missing, so the laptop and the analysis can see the gap instead of silently
stitching the signal together. Sections with gaps are rejected.

### Amp gain calibration: a sine fit at the known frequency
**Why:** the gain pot makes each board's gain unknown, and every µV number
depends on it. A function generator through a ~1/1001 attenuator gives an
EEG-sized input we know exactly (scope + resistor values). Fitting a sine of
the **known** frequency (sine + cosine + offset, least squares) measures its
size even with noise and hum on top, far more steadily than peak-to-peak or an
FFT bin, and gives the DC level and the noise as by-products. The first 2 s
are thrown away (the ~0.45 Hz high-pass settles), clipped measurements give no
gain at all, and the gain is saved at 10 Hz, the flat middle of the band.
No person may be connected: the generator is mains-powered.

### Streaming text over USB (Stage 7) instead of recording on the SD card
**Why:** the laptop runs the experiment, so it can stamp every event with the
exact sample it happened at; the text is easy to check by eye; and no SD card
or file transfer is needed during the study.

## The analysis

### 4-second sections
**Why:** long enough for three overlapping 2-s pieces (a steady spectrum with
0.5 Hz resolution), short enough to react within seconds, and a blink spoils
only one section. Common in EEG workload/stress studies.

### Each section filtered on its own, starting "settled"
**Why:** the board keeps only the last 4 s. Filtering each 4-s section by
itself, from the same starting state, means the board can compute **exactly**
what Python computed: that's what makes the `selftest` and the test vector
possible. "Settled" (as if the first value had always been there) avoids a big
start-up jump. **Cost:** the 1 Hz high-pass still wobbles a little in the first
~0.5 s of each section (Capture mode adds a 1-s warm-up for this reason).

### Band-pass 1–40 Hz (Butterworth order 4) + 60 Hz notch
**Why:** below 1 Hz is drift, sweat and movement; above 40 Hz is mostly muscle
and mains hum. Butterworth is flat in the pass band; order 4 is a common
compromise between sharp edges and ringing. A low-pass alone barely touches
60 Hz near a 40 Hz cutoff, so the notch removes it.

### Welch spectrum: 2-s Hann windows, 1-s steps
**Why:** a single FFT of EEG is very noisy; averaging overlapping pieces (Welch)
steadies it. The Hann window stops the cut edges from smearing power. 2-s
pieces give 0.5 Hz resolution, enough to separate theta, alpha and beta.

### Relative band power (theta, alpha, beta; Fp1 and Fp2 = 6 features)
**Why:** a share of the 1–40 Hz total doesn't depend on the amp gain or the
electrode contact, which change between people and days. Alpha (down with
mental effort/stress) and beta (up) are the classic stress markers; theta
tracks mental effort. Six features keep the model small enough to trust with
a handful of participants.

### Normalizing to the person's own baseline (log of the ratio)
**Why:** people's EEG differs far more from each other than it changes with
stress. Comparing each section with that person's own 60-s rest removes most
of that. The median ignores an odd section; the log makes "twice" and "half"
symmetric. Stage 8 records its own baseline at every start, so the board does
the same thing.

### Logistic regression (not an SVM, random forest or neural network)
**Why:**
- **Little data:** a handful of participants × ~70 sections. Simple, strongly
  regularized models generalize best to new people; flexible ones memorize
  the training people.
- **It runs on the board as 6 multiplications**, with exactly the same result
  as Python. An SVM with a kernel would need the training samples on the
  board; a forest or network is far more code to verify.
- **It gives a probability**, which the trigger rule (p ≥ 0.5, 3 in a row) and
  the logs use directly.
- **Readable:** each coefficient says how much a feature pushes toward
  "stressed" (negative alpha, positive beta, as expected).
**Cost:** only straight-line boundaries in feature space. Revisit with more data.

### Leave-one-participant-out testing
**Why:** the board will meet new people. Training and testing on sections of
the same person (even different ones) makes the score look much better than
it will be. Leaving each person out in turn, scaler included, is the honest
estimate. The held-out person only contributes their own baseline.

### Labels from the condition (easy/hard), ratings as an option
**Why:** the condition is objective and balanced (5 + 5 blocks). Ratings
capture how stressed the person *felt* (`--labels rating`), relative to their
own median, since people use the 1–10 scale differently.

### `class_weight="balanced"`, threshold 0.5
**Why:** after rejecting bad sections the two classes can be unequal;
balancing keeps the model from simply favoring the bigger one. 0.5 is the
neutral point; change `DECISION_THRESHOLD` only after looking at the ROC curve.

### Fixed rejection limits (±100 µV, 20 µV hum, …)
**Why:** simple, explainable rules that are identical in Python and on the
board. ±100 µV is a common EEG artifact rule. **They are first guesses:**
check the rejection table on the first real data.

## Live detection (Stage 8)

### 3 high predictions in a row
**Why:** one prediction can be a fluke. Three in a row (covering 6 s of EEG)
means a sustained change. After a trigger the count restarts, and the camera's
10-s cooldown spaces events. A poor-signal second breaks the run, so blinks
can't add up to a trigger.

### A 60-s baseline at every start
**Why:** the model needs this person's "normal", with the electrodes as they
sit today. 15 sections, at least 5 good ones, otherwise it starts again and
says why.

### Doubles on the board for the filters, floats for the spectrum
**Why:** the 1 Hz high-pass loses accuracy in single precision; the spectrum
doesn't, and floats are much faster on the ESP32-S3. The result differs from
Python by ~0.000001, which `selftest` checks against a limit of 0.001.

### The test vector + `selftest`
**Why:** "the board does the same math as Python" must be checked, not
assumed. One real section with Python's answers is compiled into the board.
The same C++ can also run on the laptop (`check_firmware` Part B).

## The camera

### A 2-photo ring buffer, 2 before + 2 after, 10-s cooldown
**Why:** a stress moment is noticed a few seconds after it starts, so the
photos from *before* the trigger matter. Two before + two after cover about
±4 s at a photo every 2 s, and fit easily in PSRAM (400 KB per slot). The
cooldown stops one long stressful moment from filling the card.

### An ignored button press still gets an events.csv row
**Why:** the bench test (2026-12-06) showed the real-data model firing every
~10–15 s on the fake signal, and a button press 6 s after an EEG event was
ignored and never reached the card. In a wearable test the button is the
wearer's own "stressed now" mark (the ground truth), so losing it would make
the EEG triggers impossible to check. The camera behaviour is unchanged (no
extra photos, same cooldown): only an `ignored` row is added.

## The project

### One PlatformIO environment per program
**Why:** picking a program in the bottom bar is safer than editing a line by
hand, each program keeps its own build folder, and `pio run -e ...` builds any
of them from a script.

### One place per setting
**Why:** a value copied in three files drifts apart. The hardware is in
`include/hardware_config.h` (all programs), the app in `app_settings.py`, the
analysis in `analysis/settings.py`, and the board gets the model's numbers
from the generated `stress_model.h`. The laptop checks read the firmware's
values instead of copying them.

### Shared camera code (`src/camera_common/`)
**Why:** Stages 5 and 8 had identical copies of the camera and browser code.
Now a fix lands in both. Verified: both programs compile to the same machine
code as before.

### Fake signals and a simulated board everywhere
**Why:** every part can be tested without electrodes, amp boards or even the
board. That's how the whole pipeline was built and checked before any real
data existed. Fake data is skipped by the analysis unless asked for.
