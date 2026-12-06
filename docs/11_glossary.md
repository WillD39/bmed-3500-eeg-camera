# 11. Glossary

| Term | Meaning |
|---|---|
| **ADC** | Analog-to-digital converter: turns the voltage on a pin into a number. Here it reads 0–3.1 V as millivolts. |
| **Aliasing (folding)** | A frequency above half the sampling rate shows up as a false lower one (at 250/s, 240 Hz looks like 10 Hz). |
| **Anti-aliasing filter** | A low-pass applied *before* lowering the sample rate, so nothing can fold. Ours: 80 Hz, order 8, at 2000 samples/s. |
| **AFE (analog front end)** | The amp boards: everything analog between the electrodes and the XIAO (AD623 instrumentation amp, OPA2388 gain stage, filters, 1.65 V resting level). |
| **Attenuator** | Two resistors that make a signal much smaller. Calibration mode's: 100 kΩ over 100 Ω, so the amp input gets 100 / 100100 ≈ 1/1001 of the generator's voltage (0.2 Vpp → ~200 µVpp). |
| **Alpha, beta, theta, delta, gamma** | EEG frequency bands. Delta 1–4 Hz (sleep, movement), theta 4–8 (drowsiness, effort), alpha 8–13 (relaxed, eyes closed), beta 13–30 (alert, active thinking), gamma 30–40 (often muscle at the forehead). |
| **AUC** | Area under the ROC curve: 0.5 = guessing, 1.0 = perfect, at every possible threshold. |
| **Band power** | How much of the signal is in a frequency band (µV²). **Relative** band power = band ÷ total 1–40 Hz (a share 0–1). |
| **Baseline** | A rest recording (sit still, eyes open) that defines one person's "normal". The model compares everything to it. |
| **Biquad** | A small 2nd-order digital filter step; bigger filters are chains of biquads. |
| **BOOT / RESET buttons** | On the XIAO. BOOT (GPIO 0) is a manual trigger in the camera programs; holding it during a reset enters download mode. RESET restarts the program. |
| **Butterworth filter** | A filter that is as flat as possible in its pass band. The **order** sets how steep its edges are (20 dB per decade per order). |
| **Calibration (amp gain)** | Measuring the real gain with a known input: a function generator through an attenuator, no person connected. The app's Calibration mode. |
| **Clipping** | The signal hits the top or bottom of the ADC range and the true value is lost. |
| **COM port** | The name Windows gives the XIAO's USB serial connection (e.g. COM3). Only one program can use it at a time. |
| **Cooldown** | After a camera event, new triggers are ignored for 10 s. An ignored button press still gets an `ignored` row in the board's `events.csv`. |
| **Cross-validation** | Testing a model on data it wasn't trained on. Ours is **leave-one-participant-out**. |
| **dB (decibel)** | A ratio on a log scale: 10 × log10(power ratio). +3 dB = 2×, +10 dB = 10×, +20 dB = 100×, −20 dB = 1/100 of the power. |
| **DC level / offset** | The steady part of the signal (~1650 mV at the ADC: the amp boards' resting level, half their 3.3 V supply); removed before analysis. |
| **Divider (voltage divider)** | Two resistors that scale a signal down. An older 5 V amp design needed one (× 0.667) before the ADC; our 3.3 V boards connect straight to the pins (ratio 1.0). |
| **Electrode Fp1 / Fp2** | Standard 10–20 system positions: forehead above the left / right eye. |
| **Environment (env)** | A PlatformIO build setting for one program: `env:camera`, `env:eeg_test`, `env:stream`, `env:live_stress`. |
| **Event (camera)** | A trigger that saves 4 photos (2 before, 2 after) and an `events.csv` line. |
| **Fake signal / simulated board** | Made-up EEG for testing without hardware: on the board (`fake`, `g`) or on the laptop (`Simulated (no board)`). |
| **Feature** | A number computed from a section that the model uses. Ours: log(relative band power / baseline median) for theta, alpha and beta on Fp1 and Fp2 = 6 features. |
| **FFT** | Fast Fourier Transform: splits a signal into its frequencies. |
| **FreeRTOS, task, queue** | The ESP32's multitasking system. A **task** is a program part that runs on its own; a **queue** is a safe "mailbox" between tasks. |
| **Frequency response** | The gain at each frequency. Plotted in dB against frequency on a log axis; the **−3 dB cutoffs** are where the gain falls to 0.71× (half the power) of the middle-band gain (here: of the 10 Hz gain). |
| **Gain** | How much the amp multiplies the signal. Total gain = `AMP_GAIN` × divider ratio (1.0) = 1990 until calibrated. `AMP_GAIN` = electrode → amp board output; Calibration mode measures it. |
| **Function generator** | Bench instrument that makes a clean sine of a set frequency and amplitude. Mains-powered: never connected while a person is. |
| **Hann window** | A smooth taper applied to each piece before the FFT so the cut edges don't smear the spectrum. |
| **Hjorth mobility / complexity** | Time-domain measures: mobility ≈ the signal's mean frequency (per sample); complexity = 1.0 for a pure sine, higher for a mix of frequencies. |
| **Label** | The answer the model learns: 0 = lower stress, 1 = higher stress (from the condition, or the rating). |
| **Leave-one-participant-out** | For each person: train on everybody else, test on them. The honest estimate for a new user. |
| **Logistic regression** | A model that adds up weighted features and squashes the sum into a probability 0–1. |
| **meta.json** | The session's description: participant ID, gains, settings, ratings, recording counts. |
| **Notch filter** | Removes one narrow frequency (60 Hz mains hum). |
| **NVS** | A small storage area in the ESP32's flash that survives restarts (the saved mode, the boot counter). |
| **Oversampling** | Reading the ADC faster than needed (×8), filtering, then keeping every 8th value. |
| **Peak-to-peak** | Highest value minus lowest value. |
| **Vpp / µVpp / mVpp** | A sine's peak-to-peak size in volts / microvolts / millivolts (twice its amplitude). Calibration mode's gain = output Vpp ÷ input Vpp. |
| **Poor signal** | Stage 8's message when a section fails a quality check; no prediction is made. |
| **Probability (p)** | The model's output: how likely the last 4 s are "higher stress". |
| **PSRAM** | The XIAO's 8 MB of extra RAM; holds the photo ring buffer. |
| **Quick test** | App option with short durations (~3 min). The analysis skips these sessions. |
| **RECORDING / BROWSER mode** | The camera programs' two modes: recording photos (WiFi off) / the WiFi file browser (nothing recorded). |
| **Ring buffer** | A fixed set of slots where the newest item overwrites the oldest: the last 2 photos are always kept. |
| **RMS** | Root mean square: the typical size of a signal. |
| **ROC curve** | Caught higher-stress sections vs. false alarms, for every threshold. |
| **sample_index** | The number of a sample, from the board's timer: one every 4 ms. A jump = lost samples. |
| **Section** | A 4-second piece of EEG (1000 samples per channel), the unit everything is computed on. |
| **selftest** | Stage 8's command that runs the board's math on the test vector and compares with Python. |
| **Sensitivity / specificity** | Share of higher-stress sections caught / share of lower-stress sections left alone. |
| **Sine fit (least squares)** | Finding the sine of a known frequency that best matches the samples: a × sin + b × cos + offset. Gives the amplitude (√(a² + b²)), the DC level, and what's left over (the noise). Works even when the noise is large. |
| **Serial Monitor** | VS Code's text window to the board (the plug icon in the PlatformIO bar). |
| **SNR** | Signal-to-noise ratio: in Capture mode, a label's band power over the noise reference's, in dB. |
| **StandardScaler** | Shifts and scales each feature to average 0 and spread 1, so the model treats them fairly. |
| **Teleplot** | A VS Code extension that plots lines the board sends (used with env:eeg_test). |
| **Test vector** | One real 4-s section plus Python's expected results, compiled into the board for `selftest`. |
| **Threshold** | p at or above it counts as "higher stress" (0.5). |
| **µV / mV** | Microvolts (EEG at the electrodes) / millivolts (at the ADC pin). 1 mV at the ADC ≈ 0.50 µV at the electrodes (with the placeholder gain 1990). |
| **Welch method** | Averaging the spectra of overlapping pieces (here three 2-s pieces per 4-s section) for a steadier spectrum. |
| **XIAO ESP32S3 Sense** | The Seeed microcontroller board with a camera and microSD slot that runs the firmware. |
