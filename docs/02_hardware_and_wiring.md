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
| **Amp boards** (2) | One per channel (Ty's analog front end, "AFE"; details below). Each amplifies the tiny difference between its electrode and the reference, filters it to ~0.45–45 Hz, and centers it on **1.65 V** (half its 3.3 V supply). Gain set by the **"Inst Amp Gain" trimmer**: about 300× and up, possibly different per board. `AMP_GAIN` holds a placeholder (1990), so **measure it with the app's Calibration mode** ([04](04_stress_app.md#calibration-mode-amp-gain)). |
| **Central board** | The breadboard that holds the XIAO: the LiPo battery and its **battery switch**, the **amp switch** (powers the amp boards), the **Trigger button**, two indicator LEDs, and the wires to the amp boards. See [The central board](#the-central-board). |
| **XIAO ESP32S3 Sense** | The microcontroller with camera and microSD slot (the "Sense" expansion board, pressed onto the XIAO) |
| **microSD card** | FAT32, 32 GB or smaller works best. Stages 5 and 8 save photos and logs to it; both also run without one. |
| **Antenna** | The small clip-on antenna for the XIAO's WiFi. Only needed for BROWSER mode (WiFi file browser). |

## The amp boards (Ty's analog front end)

From Ty's schematic ("EEG Wearable, BMED 3500") and component list. Both
boards are the same; the part names are channel 1's (channel 2: R6–R10, C3–C4, U3–U4).

```
 electrodes          AD623 instrumentation amp      OPA2388 inverting stage          to the XIAO
 BIO+ (Fp1/Fp2) ──►  gain = 1 + 100 kΩ / R3     ──►  R4 16 kΩ + C1 22 µF in series ──► VL (CH1 → A0)
 BIO− (reference)    R3 = 50 kΩ trimmer              feedback R5 1.6 MΩ ∥ C2 2.2 nF     VR (CH2 → A1)
 GND (ground)        REF pin = VREF                  + input = VREF                    no divider
                                    VREF = 3.3 V × R2 / (R1 + R2) = 1.65 V (R1 = R2 = 10 kΩ), buffered by an OPA2388
```

| What | Value | Where it comes from |
|---|---|---|
| Supply | **3.3 V**, from the XIAO's 3V3 pin (through the amp switch) | the schematic's Vdd |
| Resting level (VREF) | **1.65 V** = half the supply | R1 = R2 = 10 kΩ (channel 2: R8 = R9 = 11 kΩ) |
| Instrumentation amp | AD623, gain 1 + 100 kΩ / R3 | R3 = 50 kΩ trimmer ("Inst Amp Gain") |
| Second stage | OPA2388, gain −R5 / R4 = **−100** | R5 1.6 MΩ, R4 16 kΩ |
| High-pass | 1 / (2π · R4 · C1) ≈ **0.45 Hz** | R4 16 kΩ, C1 22 µF |
| Low-pass | 1 / (2π · R5 · C2) ≈ **45 Hz** | R5 1.6 MΩ, C2 2.2 nF |
| Total gain | (1 + 100 kΩ / R3) × 100: **300× with the trimmer at 50 kΩ**, more as it turns down | **measure it** (Calibration mode) |
| Output range | 0–3.3 V around 1.65 V, so at most ~3 Vpp | the supply |

- The PCB says **TLC2272** (its footprint), but the boards carry an **OPA2388**
  on a small green adapter: the TLC2272 needs more than 3.3 V.
- The component list has a second set of filter values (33 kΩ / 10 µF and
  3.3 MΩ / 1.2 nF: 0.48 Hz and 40.2 Hz). The schematic uses the values above.
  Calibration mode's frequency response shows which ones are on your boards.
- Ty's bench test (in the progress report) ran the boards on **5 V**, not
  3.3 V, and its 1–20 Hz readings sat at the supply limit (clipped). On the
  real 3.3 V supply the output can only swing ~3 V, so calibrate with a small
  input (about 0.2 Vpp from the generator).

## The central board

The breadboard that holds the XIAO (Ty's "Central Board Wiring" drawing and
the schematic's XIAO part):

| Part | Connected to | What it does |
|---|---|---|
| LiPo battery (3.7 V) | **battery switch** → the XIAO's BAT+ / BAT− pads (underneath) | runs the XIAO with no laptop; charges from USB-C while the switch is on. Red LED = battery on. |
| XIAO 3V3 | **amp switch** → the + rail → each amp board's power wire | powers the amp boards. Blue LED = amp power on. |
| XIAO GND | − rail → each amp board's GND | the common ground |
| Amp board outputs | straight to **A0** (CH1, Fp1) and **A1** (CH2, Fp2) | the EEG |
| **Trigger** button | **D4** to GND, with a 10 kΩ pull-up (from the amp rail, per the wiring drawing) | takes photos in the camera programs (like BOOT) |
| resistor | from **D3** to GND | D3 always reads LOW, so env:eeg_test's sleep switch is **turned off** and no program reads D3 |

**Power-up order:** battery switch first, then the amp switch. Keep the amp
switch on whenever you use the board: it powers the amp boards, and the
Trigger button's pull-up seems to hang on it too. If the camera programs'
start-up message says the Trigger button (D4) reads LOW, the button can't work:
check the amp switch and the button's wiring.

**D3 is tied to GND** on the central board, so it always reads LOW. Before
2026-11-19 env:eeg_test treated that as its sleep switch being closed: the
board went to sleep 0.2 s after every start and its USB port disappeared (no
COM port, uploads failed, the LEDs still lit). The sleep switch is now turned
off (`USE_SLEEP_SWITCH = false` in Stage 6), so D3 is ignored.

## Wiring the two amp boards

Each amp output goes **straight** to its own pin: no divider, because the
3.3 V amp boards can't put out more than the ADC can take.

```
  Amp board 1 OUT (VL) ─────────────── A0 (D0) on the XIAO      = channel 1 = Fp1
  Amp board 1 power   ─── + rail (XIAO 3V3, through the amp switch)
  Amp board 1 GND     ─── − rail (XIAO GND)

  Amp board 2: the same, its output (VR) to A1 (D1) = channel 2 = Fp2.
```

- **Connect the grounds.** Both amp boards' GND must be wired to a XIAO GND
  pin. The ADC measures each pin against the XIAO's GND, so without this wire
  the readings float, drift and pick up a lot of 60 Hz.
- **Never feed an amp board from 5 V while its output is wired straight to A0/A1.**
  A 5 V board can put out more than the pin's ~3.6 V limit. (The PCB has a
  pin labeled 5V; on our build it gets the XIAO's 3.3 V.)
- Keep the wires short and away from the USB cable and the charger.
- Don't add a capacitor straight from A0/A1 to GND: with no resistor in front
  of it (the old divider was that resistor), it loads the op amp's output
  directly, which can make it oscillate.
- A board with a divider? Set `DIVIDER_R_TOP_OHMS` and `DIVIDER_R_BOTTOM_OHMS`
  in `include/hardware_config.h` (0 for R_TOP = no divider, our case). The
  divider ratio and the total gain are recalculated from them everywhere.

## The numbers: from electrode to ADC

```
 electrode  ─► amp board (× AMP_GAIN = 1990, placeholder) ─► ADC pin (mV)
     1 µV  ────────────────────────────────────────────────►  1.99 mV
```

- **Total gain** = `AMP_GAIN` × `DIVIDER_RATIO` = 1990 × 1.0 = **1990** (until
  you calibrate: the real gain depends on the trimmer).
- **µV at the electrodes = mV at the ADC × 1000 / 1990**, so 1 mV at the ADC
  is 0.50 µV at the electrodes.
- Real EEG is tens of µV, which is tens of mV at the ADC, on top of the
  ~1650 mV resting level.
- All these numbers are in **one file**: `include/hardware_config.h`
  (`AMP_GAIN`, the divider, `AFE_SUPPLY_MV`, `AFE_BIAS_MV`). If you measure a
  different gain, change `AMP_GAIN` there and re-upload the program you use.
  The laptop app reads them from that file too. It can also use a separate
  gain per channel: the gains Calibration mode saved
  (`python/stress_task/calibration.json`), or `CHANNEL_AMP_GAINS` in
  `python/stress_task/app_settings.py`, which wins.
- **Which units the board sends:** Stage 7 streams **mV at the ADC pin** (after
  the board's 80 Hz digital anti-aliasing filter, DC included). With no divider
  that is also the amp board (AFE) output. µV at the electrodes = ADC mV ×
  1000 / (`AMP_GAIN` × `DIVIDER_RATIO`). `AMP_GAIN` is electrode → amp board
  output, and that is what Calibration mode measures.

**Measuring the gain (Calibration mode):** with **no person connected**, a
function generator feeds the amp inputs through a 100 kΩ / 100 Ω attenuator
(÷ ~1001, so 0.2 Vpp becomes ~200 µVpp, EEG-sized). The app fits a sine at the
known frequency to what the board streams and divides the output Vpp by the
input Vpp. Details: [04](04_stress_app.md#calibration-mode-amp-gain).

## XIAO pins used

| Pin | GPIO | Used for | Set in |
|---|---|---|---|
| A0 / D0 | 1 | EEG channel 1 (Fp1) | `include/hardware_config.h` |
| A1 / D1 | 2 | EEG channel 2 (Fp2) | `include/hardware_config.h` |
| D3 | 4 | **Not used.** Tied to GND on the central board; env:eeg_test's sleep switch on this pin is turned off | `include/hardware_config.h` |
| D4 | 5 | **Trigger** button on the central board (to GND; reads LOW while pressed): a trigger in the camera programs, like BOOT | `include/hardware_config.h` |
| BOOT button | 0 | Manual trigger in the camera programs (reads LOW while pressed) | `include/hardware_config.h` |
| SD card (on the Sense board) | 21 (CS), 7 (SCK), 8 (MISO), 9 (MOSI) | microSD, read at 4 MHz | `include/hardware_config.h` |
| Camera (on the Sense board) | 10, 38–40, 47, 48, 11–18 | the official camera pin map | `include/camera_pins.h` (included by `hardware_config.h`) |
| User LED | 21 | shared with SD chip select, so it may flicker; that's normal | - |

A0 and A1 are on **ADC1**, which keeps working when WiFi is on. Only GPIO 0–21
can wake the chip from deep sleep, which is why the sleep switch is on D3.

## Power

- **USB-C** from the laptop powers the XIAO and gives the Serial connection.
  With electrodes on a person, the laptop must be **on battery**.
- The central board's **LiPo battery** (3.7 V; the component list says
  1200 mAh) feeds the XIAO's BAT pads through the **battery switch**, so the
  board runs with no laptop (env:live_stress). It charges from USB-C while the
  battery switch is on (the XIAO's own red LED is the charge LED). Time one
  run on a full charge before relying on it; the camera uses the most power.
- The **amp boards** run on the XIAO's 3.3 V through the **amp switch**, so
  their ground is the XIAO's.

## Sleep switch (env:eeg_test)

**Turned off** (`USE_SLEEP_SWITCH = false` at the top of
`stage6_eeg_test.cpp`), because our central board ties D3 to GND, which
would keep the board asleep. D3 is never set up or read.

How it works if you turn it back on (only on a board where D3 has a real
switch to GND and nothing else): switch **open = the program runs**, **closed =
deep sleep** (almost no power; the battery still charges). While asleep the
USB serial port disappears, so open it before uploading.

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
