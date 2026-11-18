# 2. Hardware and wiring

## Safety first: battery only

> **Whenever electrodes are on a person, the laptop runs on battery with the
> charger unplugged, and nothing plugged into the wall is connected to the
> circuit** (no bench power supply, function generator or charger).

The amp boards are not medical-grade isolated. A wall-powered device in the
circuit could, in a fault, put mains current through the electrodes. Running
on battery removes that path. It also removes most of the 60 Hz noise. The
stress-study app makes the operator confirm this before every session and
before Capture mode.

The function generator and the bench supply are fine for **bench tests with
no person connected**.

## What is what

| Part | What it does |
|---|---|
| **Electrodes** | Fp1 (forehead, above the left eye) and Fp2 (above the right eye), plus a reference and a ground electrode placed where the amp design says (often an earlobe or the bone behind the ear) |
| **Amp boards** (2) | One per channel (Ty's analog front end). Each amplifies the tiny difference between its electrode and the reference: an **AD623** instrumentation amp (gain 1 + 100 kΩ / R3, R3 = 500 Ω + the 10 kΩ **"Inst Amp Gain" potentiometer**, so 10.5–201×), then a **TLC2272** stage (gain −100), with a high-pass at **~0.48 Hz**, a low-pass at **~40.2 Hz** and a **2.5 V** bias (the output's resting level). Total gain: ~1050–20100× depending on the pot, possibly different per board. `AMP_GAIN` holds a placeholder (1990; earlier bench tests suggested ~380), so **measure it with the app's Calibration mode** ([04](04_stress_app.md#calibration-mode-amp-gain)). The filters roll off gently; Calibration mode's frequency response measures them. |
| **Voltage dividers** (2) | 10 kΩ + 20 kΩ per channel. They scale the amp's 0–5 V output down to the ADC's 0–3.1 V range. |
| **XIAO ESP32S3 Sense** | The microcontroller with camera and microSD slot (the "Sense" expansion board, pressed onto the XIAO) |
| **microSD card** | FAT32, 32 GB or smaller works best. Stages 5 and 8 save photos and logs to it; both also run without one. |
| **Antenna** | The small clip-on antenna for the XIAO's WiFi. Only needed for BROWSER mode (WiFi file browser). |

## Wiring the two amp boards

Each amp output goes to its own pin through its own divider:

```
  Amp board 1 OUT ──[ 10 kΩ ]──┬──── A0 (D0) on the XIAO      = channel 1 = Fp1
                               │
                           [ 20 kΩ ]
                               │
  Amp board 1 GND ─────────────┴──── GND on the XIAO

  Amp board 2: the same, with its own 10 kΩ + 20 kΩ, to A1 (D1) = channel 2 = Fp2.
  Its GND goes to the same XIAO GND.
```

- **10 kΩ from the amp output to the pin, 20 kΩ from the pin to GND.** The
  pin then sees 20 / (10 + 20) = **0.667** of the amp output. The amp's 2.5 V
  middle becomes about **1.67 V**, and the pin stays under the ADC's top
  of about 3.1 V. If the two resistors are swapped, the signal sits at 0.83 V
  and you lose range.
- **Never connect an amp output straight to A0 or A1.** More than about
  3.6 V can damage the pin.
- **Connect the grounds.** Both amp boards' GND must be wired to a XIAO GND
  pin. The ADC measures each pin against the XIAO's GND, so without this wire
  the readings float, drift and pick up a lot of 60 Hz.
- Keep the wires short and away from the USB cable and the charger.
- Optional: 100 nF from each ADC pin to GND makes the readings steadier. With
  the divider it only filters out frequencies above about 240 Hz.
- Other resistors? Change `DIVIDER_R_TOP_OHMS` and `DIVIDER_R_BOTTOM_OHMS`
  in `include/hardware_config.h`. The divider ratio and the total gain are
  recalculated from them in every program.

## The numbers: from electrode to ADC

```
 electrode  ─► amp (× AMP_GAIN = 1990) ─► divider (× 0.667) ─► ADC pin (mV)
     1 µV  ─────────────────────────────────────────────────►  1.327 mV
```

- **Total gain** = `AMP_GAIN` × `DIVIDER_RATIO` = 1990 × 0.667 = **1327**.
- **µV at the electrodes = mV at the ADC × 1000 / 1327**, so 1 mV at the ADC
  is 0.75 µV at the electrodes.
- Real EEG is tens of µV, which is tens of mV at the ADC, on top of the
  ~1670 mV middle level.
- All these numbers are in **one file**: `include/hardware_config.h`. If you
  measure a different gain, change `AMP_GAIN` there and re-upload the program
  you use. The laptop app can also use a separate gain per channel: the gains
  Calibration mode saved (`python/stress_task/calibration.json`), or
  `CHANNEL_AMP_GAINS` in `python/stress_task/app_settings.py`, which wins.
- **Which units the board sends:** Stage 7 streams **mV at the ADC pin** (after
  the divider and the board's 80 Hz digital anti-aliasing filter, DC included).
  AFE (amp board) output mV = ADC mV ÷ 0.667. µV at the electrodes = ADC mV ×
  1000 / (`AMP_GAIN` × 0.667). `AMP_GAIN` is electrode → amp board output,
  **before** the divider, and that is what Calibration mode measures.

**Measuring the gain (Calibration mode):** with **no person connected**, a
function generator feeds the amp inputs through a 100 kΩ / 100 Ω attenuator
(÷ ~1001, so 1 Vpp becomes ~1 mVpp, EEG-sized). The app fits a sine at the
known frequency to what the board streams, undoes the divider, and divides the
output Vpp by the input Vpp. Details: [04](04_stress_app.md#calibration-mode-amp-gain).

## XIAO pins used

| Pin | GPIO | Used for | Set in |
|---|---|---|---|
| A0 / D0 | 1 | EEG channel 1 (Fp1) | `include/hardware_config.h` |
| A1 / D1 | 2 | EEG channel 2 (Fp2) | `include/hardware_config.h` |
| D3 | 4 | Sleep switch to GND (env:eeg_test only, optional) | `include/hardware_config.h` |
| BOOT button | 0 | Manual trigger in the camera programs (reads LOW while pressed) | `include/hardware_config.h` |
| SD card (on the Sense board) | 21 (CS), 7 (SCK), 8 (MISO), 9 (MOSI) | microSD, read at 4 MHz | `include/hardware_config.h` |
| Camera (on the Sense board) | 10, 38–40, 47, 48, 11–18 | the official camera pin map | `include/camera_pins.h` (included by `hardware_config.h`) |
| User LED | 21 | shared with SD chip select, so it may flicker; that's normal | - |

A0 and A1 are on **ADC1**, which keeps working when WiFi is on. Only GPIO 0–21
can wake the chip from deep sleep, which is why the sleep switch is on D3.

## Power

- **USB-C** from the laptop powers the XIAO and gives the Serial connection.
  With electrodes on a person, the laptop must be **on battery**.
- A **battery** on the XIAO's BAT pads charges from USB-C by itself (the red
  LED is the charge LED). Use the sleep switch (env:eeg_test) or unplug to
  stop the program while charging.
- The **amp boards** get their power as their design says. If they take it
  from the XIAO, the ground connection is already there.

## Sleep switch (optional, env:eeg_test)

A plain on/off switch between **D3** and **GND**: switch **open = the program
runs**, **closed = deep sleep** (almost no power; the battery still charges).
No resistor is needed. While asleep the USB serial port disappears, so open
the switch before uploading. A board without a switch just runs.

## Good to know

- **Fp1/Fp2 sit right above the eyes**, so blinks and eye movements show up as
  big slow waves. That's normal for these positions; the software rejects
  sections with blinks.
- **Alpha** (8–13 Hz) is strongest at the back of the head. At the forehead it's
  weaker, but it usually still grows when the eyes close.
- **"Mirror images" around 60 Hz** (a 55 Hz test tone also showing at 5 Hz) come
  from the analog front end mixing with mains hum. Software can't remove
  them. Less hum at the input (battery power, short twisted leads, good
  grounding) and realistic signal sizes reduce them. See
  [10_troubleshooting.md](10_troubleshooting.md#signal-problems).

Next: [03_firmware.md](03_firmware.md).
