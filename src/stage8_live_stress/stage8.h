// stage8.h
// =============================================================================
// STAGE 8 - shared declarations   (env:live_stress in platformio.ini)
// (Stage 8 = Stage 5's camera program + live EEG stress detection)
//
// Every .cpp file in src/stage8_live_stress/ starts with  #include "stage8.h".
// This file holds what more than one of them needs: everything the camera
// program needs (pin numbers, the two modes, the trigger message +
// sendTrigger(), the camera settings - all in src/camera_common/camera_app.h),
// plus the link between the EEG code and the camera task (the stress log).
//
// The files in this folder:
//   stage8_main.cpp     setup() + loop(). The start-up banner + boot counter,
//                       picking the mode, the BOOT button, the SD card, and
//                       switching modes. (Same as Stage 5.)
//   recording_mode.cpp  RECORDING mode = Stage 5's rolling photo buffer +
//                       triggered events, plus: starts the EEG, writes the
//                       stress log to the SD card, and the new commands.
//                       WiFi is OFF.
//   eeg_stress.cpp      NEW: EEG sampling (like Stage 7) + the live stress
//                       detector task, which calls sendTrigger(probability,
//                       TRIGGER_FROM_EEG). It never touches the SD card.
//   stress_dsp.h        NEW: the stress math for one 4-s section (a copy of
//                       python/analysis/signal_processing.py)
//   stress_detector.h   NEW: baseline, then one prediction per second
//   stress_selftest.h   NEW: the "selftest" command (checks against Python)
//   fake_eeg.h          NEW: the fake EEG signal (same as Stage 7)
// Shared with Stage 5, in src/camera_common/:
//   browser_mode.cpp    BROWSER mode = Stage 4 (WiFi file browser) + the
//                       "Camera settings" web page. (No EEG in this mode.)
//   camera.cpp          Starting the camera, the camera settings, and the
//                       /camera_settings.json file on the SD card.
// The hardware numbers (pins, sample rate, divider, AMP_GAIN) are in
// include/hardware_config.h. The model itself is in include/stress_model.h
// (made by python/analysis).
// =============================================================================
#pragma once

// The camera program: pins, modes, triggers, camera settings, BOOT button, SD card
#include "../camera_common/camera_app.h"

// ============================ EEG + STRESS ===================================
// eeg_stress.cpp. The EEG only runs in RECORDING mode.
void startEeg();                                // start sampling + the stress detector (baseline first)
void stopEeg();                                 // stop predicting and logging (before a mode switch)
bool handleEegCommand(const String &command);   // selftest, rebaseline, fake ... (false = not an EEG command)
void printEegStatus();                          // part of the 's' status
void printEegHelp();                            // the EEG commands, for 'help'

// THE STRESS LOG. The EEG task must never use the SD card (only the camera
// task does), so it puts one StressLogEntry per baseline section / prediction
// into a queue, and the camera task writes them to <session>/stress_log.csv.
enum StressLogType : uint8_t {
  STRESS_LOG_BASELINE_SECTION,  // one 4-s baseline section (relative powers + quality)
  STRESS_LOG_BASELINE_MEDIANS,  // the baseline result: the medians, in the relative columns
  STRESS_LOG_PREDICTION,        // one live prediction
  STRESS_LOG_POOR_SIGNAL,       // a live result with poor signal (no prediction)
};

struct StressLogEntry {
  uint32_t ms;            // millis() when it happened (the same clock as trigger_ms in events.csv)
  uint8_t type;           // a StressLogType
  uint8_t quality;        // quality flags of the section (0 = good)
  uint8_t inARow;         // predictions in a row at or above the threshold
  uint8_t signal;         // 0 = real pins, 1 = fake, 2 = fake stressed
  bool triggerSent;       // this prediction sent a trigger to the camera
  float relative[6];      // relative band power: Fp1 theta/alpha/beta, Fp2 theta/alpha/beta
  float features[6];      // log(relative / baseline median); NAN if none
  float probability;      // NAN if none
};

extern const char STRESS_LOG_HEADER[];                                // the CSV header row
bool takeStressLogEntry(StressLogEntry &entry);                       // camera task: next entry, false if none
void formatStressLogLine(const StressLogEntry &entry, char *line, size_t size);  // one CSV row (no newline)
