// stage8.h
// =============================================================================
// STAGE 8 - shared declarations
// (Stage 8 = Stage 5's camera program + live EEG stress detection)
//
// Every .cpp file in src/stage8_live_stress/ starts with  #include "stage8.h".
// This file holds what more than one of them needs: pin numbers, the two
// modes, the trigger message + sendTrigger(), the camera settings, and the
// link between the EEG code and the camera task (the stress log).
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
//   browser_mode.cpp    BROWSER mode = Stage 4 (WiFi file browser) + the
//                       "Camera settings" web page. (Same as Stage 5, no EEG.)
//   camera.cpp          Starting the camera, the camera settings, and the
//                       /camera_settings.json file on the SD card. (Same as Stage 5.)
// The model itself is in include/stress_model.h (made by python/analysis).
// =============================================================================
#pragma once

#include <Arduino.h>
#include "esp_camera.h"

// ================================ PINS =======================================
// SD card on the Sense expansion board (same as every other stage)
const int SD_CS_PIN   = 21;  // Chip Select (shared with the user LED - it may flicker)
const int SD_SCK_PIN  = 7;
const int SD_MISO_PIN = 8;
const int SD_MOSI_PIN = 9;
const uint32_t SD_SPI_FREQUENCY = 4000000;  // 4 MHz: slow but very reliable

const int BOOT_BUTTON_PIN = 0;  // the XIAO's BOOT button is on GPIO 0 (reads LOW while pressed)

// ================================ MODES ======================================
enum RunMode : uint8_t {
  MODE_RECORDING = 0,  // the default: Stage 3 photo ring buffer + triggers, WiFi OFF
  MODE_BROWSER   = 1,  // Stage 4 file browser + camera settings page, WiFi ON
};

const char *modeName(RunMode mode);        // "RECORDING" or "BROWSER"     (stage8_main.cpp)
void saveModeAndRestart(RunMode newMode);  // save the mode in NVS + restart (stage8_main.cpp)

// 'a' in RECORDING mode: BROWSER mode should skip the home WiFi after the
// restart and go straight to the board's own network.           (stage8_main.cpp)
void setForceAccessPoint(bool force);
bool takeForceAccessPoint();  // returns the setting and clears it (works once)

void setupRecordingMode();  // recording_mode.cpp
void loopRecordingMode();
void setupBrowserMode();    // browser_mode.cpp
void loopBrowserMode();

// ============================== TRIGGERS =====================================
// Exactly the same as Stage 3. A FreeRTOS queue is a thread-safe "mailbox":
// any task can drop a TriggerMessage in, and the camera task takes them out.

// Who sent a trigger (only used to make the Serial messages clearer)
enum TriggerSource : uint8_t {
  TRIGGER_FROM_BUTTON,
  TRIGGER_FROM_SERIAL,
  TRIGGER_FROM_EEG,  // the live stress detector (eeg_stress.cpp)
};

// One message in the queue = one trigger
struct TriggerMessage {
  unsigned long timestampMs;  // millis() at the moment the trigger happened
  float score;                // how strong the trigger is: the EEG sends its probability. Button/Serial send 1.0
  TriggerSource source;       // who sent it
};

// Puts a trigger message into the queue. Safe to call from any task.
// Returns false if the queue is full, or if we are not in RECORDING mode.
bool sendTrigger(float score, TriggerSource source);  // recording_mode.cpp

// =============================== CAMERA ======================================
// Memory reserved for ONE JPEG photo, both in the camera driver and in each
// slot of the ring buffer. An XGA (1024 x 768) photo at high quality is about
// 100-250 KB, so 400 KB leaves plenty of room. (PSRAM has 8 MB.)
const size_t MAX_JPEG_BYTES = 400 * 1024;

const char CAMERA_SETTINGS_PATH[] = "/camera_settings.json";  // on the SD card

// The frame sizes the settings page offers
struct FrameSizeOption {
  framesize_t size;    // the camera driver's number for it
  const char *name;    // e.g. "VGA" (this is what goes in camera_settings.json)
  const char *pixels;  // e.g. "640 x 480"
};
const FrameSizeOption FRAME_SIZE_OPTIONS[] = {
  {FRAMESIZE_QVGA, "QVGA", "320 x 240"},
  {FRAMESIZE_VGA,  "VGA",  "640 x 480"},
  {FRAMESIZE_SVGA, "SVGA", "800 x 600"},
  {FRAMESIZE_XGA,  "XGA",  "1024 x 768"},
};
const int FRAME_SIZE_OPTION_COUNT = sizeof(FRAME_SIZE_OPTIONS) / sizeof(FRAME_SIZE_OPTIONS[0]);

// White balance modes: the number is the position in this list (0 = Auto)
const char *const WB_MODE_NAMES[] = {"Auto", "Sunny", "Cloudy", "Office", "Home"};
const int WB_MODE_COUNT = 5;

// Gain ceiling choices, in "times" (16 = the gain may go up to 16x)
const int GAIN_CEILING_OPTIONS[] = {2, 4, 8, 16, 32, 64};
const int GAIN_CEILING_OPTION_COUNT = 6;

const int JPEG_QUALITY_MIN = 5;   // best quality we allow (bigger files)
const int JPEG_QUALITY_MAX = 40;  // worst quality we allow (smaller files)

// Every camera setting you can change on the "Camera settings" page. They are
// saved in /camera_settings.json (see camera.cpp for the defaults).
struct CameraSettings {
  framesize_t frameSize;  // QVGA, VGA, SVGA or XGA
  int  jpegQuality;       // LOWER number = better quality, bigger files
  int  brightness;        // 0 = normal, + = brighter
  int  contrast;          // 0 = normal
  int  saturation;        // 0 = normal, + = stronger colors
  bool autoExposure;      // the camera picks the exposure time by itself
  int  aeLevel;           // how bright auto exposure aims for: 0 = normal, + = brighter
  int  manualExposure;    // exposure time, ONLY used when autoExposure is off
  bool autoGain;          // the camera picks the gain (electronic brightening) by itself
  int  gainCeiling;       // the most gain auto gain may use: 2, 4, 8, 16, 32 or 64 (x)
  int  manualGain;        // ONLY used when autoGain is off
  bool autoWhiteBalance;  // the camera corrects the color tint of the light by itself
  int  wbMode;            // 0 Auto, 1 Sunny, 2 Cloudy, 3 Office, 4 Home
  bool lensCorrection;    // brightens the darker corners of the photo
  bool vflip;             // flip upside down
  bool hmirror;           // mirror left-right
};

// Allowed ranges that depend on the camera chip (OV3660 or OV2640)
struct SensorLimits {
  int levelMin, levelMax;            // brightness and contrast
  int saturationMin, saturationMax;
  int aeLevelMin, aeLevelMax;
  int manualExposureMax;
  int manualGainMax;
};

// camera.cpp
CameraSettings defaultCameraSettings();
bool loadCameraSettings(CameraSettings &settings);        // false if no card, or the file is missing/unreadable
bool saveCameraSettings(const CameraSettings &settings);  // false if no card, or writing failed
void clampCameraSettings(CameraSettings &settings);       // keeps every value inside the allowed range
bool initCamera(CameraSettings &settings);                // start + apply settings + warm up
void applyCameraSettings(const CameraSettings &settings); // change settings while the camera runs
SensorLimits cameraLimits();
const char *cameraSensorName();
framesize_t frameSizeFromName(String name, framesize_t fallback);

// ============================ BOOT BUTTON ====================================
// A small background task (in stage8_main.cpp) watches the BOOT button all the
// time, in every mode, and prints every press and release. What a press DOES
// depends on the "button role":
enum ButtonRole : uint8_t {
  BUTTON_NO_ACTION,      // the press is only printed
  BUTTON_SENDS_TRIGGER,  // RECORDING mode: a press sends a trigger (like Stage 3)
};
void setButtonRole(ButtonRole role);
void recheckBootButtonPin(const char *when);  // set GPIO 0 up again and print digitalRead(0)
void printBootButtonState();                  // the 'b' command: GPIO 0 right now

// =============================== SD CARD =====================================
// Stage 8 keeps running WITHOUT an SD card (stage8_main.cpp):
//   RECORDING mode: photos are not saved, events are only printed to Serial,
//                   and the camera task looks for a card every 10 s.
//   BROWSER mode:   the file pages say "No SD card inserted"; the camera
//                   settings page still works, but can't save.
extern volatile bool sdCardReady;      // true while a card is mounted and usable
bool mountSdCard(bool quiet = false);  // tries ONCE to mount the card. quiet = don't print "Mounting..."
void unmountSdCard();                  // SD.end() + sdCardReady = false

// =========================== SHARED HELPERS ==================================
// stage8_main.cpp
void haltWithError(const String &message);
String formatSize(uint64_t bytes);
void printBootInfo();  // one line: boot number + why the board (re)started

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
