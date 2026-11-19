// hardware_config.h
// =============================================================================
// THE HARDWARE, IN ONE PLACE: pins, EEG sampling, voltage divider, amp gain.
//
// Every active program includes this file:
//     env:camera (Stage 5), env:eeg_test (Stage 6), env:stream (Stage 7),
//     env:live_stress (Stage 8)
// and so does the laptop test of Stage 8's stress math
// (tools/stage8_host_test, via python -m analysis.check_firmware). The laptop
// app (python/stress_task/app_settings.py) and python -m analysis.check_firmware
// read numbers straight from this file, so they are never copied.
// Change a number here and it changes in every program: rebuild and upload
// the program you use. Settings that only matter to ONE program (trigger
// cooldown, FFT window, baseline length, ...) stay at the top of that program.
//
// Wiring: docs/02_hardware_and_wiring.md.  Every setting: docs/07_settings_guide.md.
// (The old Stages 1-4 in archive/ still have their own copies of the SD pins.)
// =============================================================================
#pragma once

#include <stdint.h>

#ifdef ARDUINO
#include <Arduino.h>  // the XIAO's pin names: A0, A1, D3 ...
#endif

// =============================================================================
//                     SD CARD, BOOT BUTTON (camera programs)
// =============================================================================
// SD card on the Sense expansion board (same in every program, archived ones too)
const int SD_CS_PIN   = 21;  // Chip Select: tells the SD card "I'm talking to you"
                             // (shared with the user LED - it may flicker)
const int SD_SCK_PIN  = 7;   // SPI clock
const int SD_MISO_PIN = 8;   // SPI data: card -> ESP32
const int SD_MOSI_PIN = 9;   // SPI data: ESP32 -> card
const uint32_t SD_SPI_FREQUENCY = 4000000;  // 4 MHz: slow but very reliable

const int BOOT_BUTTON_PIN = 0;  // the XIAO's BOOT button is on GPIO 0 (reads LOW while pressed)

// =============================================================================
//                                   CAMERA
// =============================================================================
// The camera's pins are the official Espressif map, kept word-for-word in
// camera_pins.h. Including it here means this one header gives every pin.
// (camera.cpp includes camera_pins.h itself too, which is harmless.)
#define CAMERA_MODEL_XIAO_ESP32S3
#include "camera_pins.h"

// =============================================================================
//                          EEG INPUTS (amp boards)
// =============================================================================
// On the XIAO ESP32S3, A0 is the same pin as D0 (GPIO 1), and A1 is the same
// pin as D1 (GPIO 2). Both are on ADC1, which still works when WiFi is on.
#ifdef ARDUINO
const uint8_t EEG_CH1_PIN = A0;  // channel 1 = A0 = D0 = GPIO 1 = electrode Fp1
const uint8_t EEG_CH2_PIN = A1;  // channel 2 = A1 = D1 = GPIO 2 = electrode Fp2
#endif
// Where the electrodes sit (Stage 7 reports these to the laptop app)
#define CH1_ELECTRODE_NAME "Fp1"  // left forehead
#define CH2_ELECTRODE_NAME "Fp2"  // right forehead

// Sleep switch (env:eeg_test only): a toggle switch between this pin and GND
// puts the board into deep sleep, so a battery can charge. See Stage 6.
// D3 = GPIO 4. Only GPIO 0 - 21 can wake the ESP32-S3, so D6/D7 can't be used.
// On Ty's central board this is SW1 "Sleep Switch", with a 10 kOhm pull-up
// (R11). In the central board's wiring drawing that pull-up is fed by the amp
// switch, so with the amp switch OFF the pin reads LOW: env:eeg_test sleeps
// and its USB port disappears. Turn the amp switch on before uploading.
#ifdef ARDUINO
const uint8_t SLEEP_SWITCH_PIN = D3;
#endif

// Trigger button (camera programs: env:camera, env:live_stress): the push
// button on Ty's central board (SW3 "Trigger", between this pin and GND, with a
// 10 kOhm pull-up R12). A press does the same as the BOOT button: in RECORDING
// mode it sends a trigger (4 photos; "button" in events.csv). D4 = GPIO 5.
// (Its pull-up is fed by the amp switch too: with the amp switch off the pin
// reads LOW, so the button only works with the amp switch on, and switching
// the amp switch off can count as one press.)
#ifdef ARDUINO
const uint8_t TRIGGER_BUTTON_PIN = D4;
#endif

// =============================================================================
//                               EEG SAMPLING
// =============================================================================
// Samples per second, per channel, that the rest of the program gets (plot,
// FFT, filters, noise test, the stream, the stress detector). The ADC itself
// runs OVERSAMPLE_FACTOR times faster. The stress model is trained at this
// rate: Stage 8 checks that stress_model.h says the same.
const int SAMPLE_RATE_HZ = 250;

// How many quick ADC readings are averaged into each ADC reading. With
// oversampling, keep this at 1 (the anti-aliasing filter already averages).
// (Stages 6 and 7 use it; Stage 8 always reads once.)
const int ADC_READS_PER_SAMPLE = 1;

// ---- Oversampling (anti-aliasing) ----
// The ADC can only tell frequencies apart up to HALF its sampling rate. Above
// that, a frequency "folds" (aliases) down to a lower one: sampled 250 times
// per second, 240 Hz looks exactly like 10 Hz, and 180 Hz like 70 Hz. Mains
// hum has harmonics at 120, 180, 240, 300 Hz ..., and the amp board's analog
// filter only rolls off slowly (about 10 dB per decade), so they reach the ADC.
// Once folded into the EEG band, no filter can ever remove them.
//
// The fix, in software: read the ADC OVERSAMPLE_FACTOR times faster (here
// 2000 per second), so frequencies up to 1000 Hz arrive as themselves. A
// sharp digital low-pass (ANTI_ALIAS_CUTOFF_HZ, ANTI_ALIAS_ORDER) removes
// everything above 80 Hz, and then only every OVERSAMPLE_FACTOR-th value is
// kept, which gives the 250 samples per second used everywhere else. Only what
// is above 1000 Hz can still fold, and the hum has little up there.
//   8  -> ADC at 2000/s (safe default)      16 -> ADC at 4000/s (folding only above 2000 Hz)
//   1  -> off: the ADC runs at 250/s, like before
// Stage 6's 'h' status shows "late" readings if the board can't keep up.
const int OVERSAMPLE_FACTOR = 8;          // the ADC runs 8x faster: 2000 readings/s per channel
const float ANTI_ALIAS_CUTOFF_HZ = 80.0;  // low-pass before keeping every 8th value
                                          // (keeps 0 - 60 Hz unchanged; the notch removes 60 Hz later)
const int ANTI_ALIAS_ORDER = 8;           // very steep: 240 Hz is shrunk about 10,000 times (-79 dB)

// =============================================================================
//               AMP BOARDS: SUPPLY, VOLTAGE DIVIDER, AMP GAIN
// =============================================================================
// Ty's amp boards (schematic "EEG Wearable, BMED 3500"; see docs/02) run on the
// XIAO's 3.3 V (its 3V3 pin). Each board's output rests at half the supply
// (VREF, made by two equal resistors, R1/R2) and can only swing between 0 and
// 3.3 V, so it is wired STRAIGHT to its pin: there is no voltage divider.
// (The laptop app and the simulated board read these numbers from this file.)
const float AFE_SUPPLY_MV = 3300.0;  // the amp boards' supply = the XIAO's 3V3 pin
const float AFE_BIAS_MV   = 1650.0;  // the amp output's resting level = supply / 2 (VREF)

// A voltage divider between an amp output and its pin, if a board has one:
//     amp output ---[ R_TOP ]---+--- A0 (or A1)
//                               |
//                          [ R_BOTTOM ]
//                               |
//                              GND
// The pin sees  R_BOTTOM / (R_TOP + R_BOTTOM)  of the amp output.
// Our boards have NO divider: R_TOP = 0 (a plain wire) makes the ratio exactly 1.
// (An older design ran the amps on 5 V with a 2.5 V middle and needed a
// 10 kOhm / 20 kOhm divider, ratio 0.667: 2.5 V became ~1.67 V at the pin. If
// you ever build that, put 10000.0 and 20000.0 back here.)
const float DIVIDER_R_TOP_OHMS    = 0.0;      // from the amp output to the ADC pin (0 = no divider)
const float DIVIDER_R_BOTTOM_OHMS = 20000.0;  // from the ADC pin to GND (not fitted; with R_TOP = 0 the ratio is 1)
const float DIVIDER_RATIO = DIVIDER_R_BOTTOM_OHMS / (DIVIDER_R_TOP_OHMS + DIVIDER_R_BOTTOM_OHMS);  // 1.0

// Gain of ONE amp board (the "Inst Amp Gain" trimmer changes it!).
// If you measure the real gain of your boards, put it here. The stress
// features don't depend on it, but every microvolt number and the "poor
// signal" limits do. (The laptop app can also use a separate gain per
// channel: CHANNEL_AMP_GAINS in python/stress_task/app_settings.py.)
// It is the gain from the electrodes to the amp board's OUTPUT (before a
// divider, if there were one). 1990 is a placeholder: the boards' 50 kOhm
// trimmer allows about 300x and up, and Ty's bench notes show gains from
// about 1000x to 5000x+ as the trimmer was turned. Measure it with the stress
// app's Calibration mode (function generator + attenuator, no person
// connected). Its "Save gains" button prints the line to paste here (one value
// for both channels: the average of the two boards). Then rebuild and re-upload.
const float AMP_GAIN = 1990.0;

// Total analog gain from the electrodes to the ADC pin. Used to turn millivolts
// at the ADC into microvolts at the electrodes ("input-referred"):
//     uV at the electrodes = mV at the ADC x 1000 / TOTAL_GAIN
const float TOTAL_GAIN = AMP_GAIN * DIVIDER_RATIO;  // = 1990 x 1.0 = 1990 (no divider)

// Top of the ADC range with ADC_11db (ESP32-S3)
const float ADC_MAX_MV = 3100.0;

// =============================================================================
//                    DERIVED NUMBERS (don't change these)
// =============================================================================
const int CHANNEL_COUNT = 2;
#ifdef ARDUINO
const uint8_t CHANNEL_PINS[CHANNEL_COUNT] = {EEG_CH1_PIN, EEG_CH2_PIN};
#endif
const int ADC_SAMPLE_RATE_HZ = SAMPLE_RATE_HZ * OVERSAMPLE_FACTOR;  // 2000 ADC readings/s per channel

static_assert(OVERSAMPLE_FACTOR >= 1 && OVERSAMPLE_FACTOR <= 32, "OVERSAMPLE_FACTOR must be 1 to 32");
