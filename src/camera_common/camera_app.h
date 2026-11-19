// camera_app.h
// =============================================================================
// THE CAMERA PROGRAM - shared declarations
//
// The camera half of NeuroLens is the same in two programs:
//     Stage 5 = env:camera       (camera only)
//     Stage 8 = env:live_stress  (camera + live EEG stress detection)
// So the camera code exists only once, here in src/camera_common/, and both
// environments compile it (build_src_filter in platformio.ini):
//   camera_app.h      this file: what more than one file needs - the pins
//                     (from include/hardware_config.h), the two modes, the
//                     trigger message + sendTrigger(), the camera settings,
//                     the BOOT button and the SD card helpers
//   camera.cpp        starting the camera, the camera settings, and the
//                     /camera_settings.json file on the SD card
//   browser_mode.cpp  BROWSER mode = Stage 4 (WiFi file browser) + the
//                     "Camera settings" web page
// Each program supplies the rest: stage5.h / stage8.h include this file, and
// stage5_main.cpp / stage8_main.cpp and their recording_mode.cpp define the
// functions declared below (Stage 8 adds its EEG code).
// =============================================================================
#pragma once

#include <Arduino.h>
#include "esp_camera.h"

// ================================ PINS =======================================
// SD card on the Sense expansion board (SD_CS_PIN, SD_SCK_PIN, SD_MISO_PIN,
// SD_MOSI_PIN, SD_SPI_FREQUENCY) and the BOOT button (BOOT_BUTTON_PIN): the
// same in every program, so they live in include/hardware_config.h.
#include "hardware_config.h"

// ================================ MODES ======================================
enum RunMode : uint8_t {
  MODE_RECORDING = 0,  // the default: Stage 3 photo ring buffer + triggers, WiFi OFF
  MODE_BROWSER   = 1,  // Stage 4 file browser + camera settings page, WiFi ON
};

const char *modeName(RunMode mode);        // "RECORDING" or "BROWSER"     (stage5_main.cpp / stage8_main.cpp)
void saveModeAndRestart(RunMode newMode);  // save the mode in NVS + restart (stage5_main.cpp / stage8_main.cpp)

// 'a' in RECORDING mode: BROWSER mode should skip the home WiFi after the
// restart and go straight to the board's own network.   (stage5_main.cpp / stage8_main.cpp)
void setForceAccessPoint(bool force);
bool takeForceAccessPoint();  // returns the setting and clears it (works once)

void setupRecordingMode();  // recording_mode.cpp (each program has its own)
void loopRecordingMode();
void setupBrowserMode();    // browser_mode.cpp (shared, in this folder)
void loopBrowserMode();

// ============================== TRIGGERS =====================================
// Exactly the same as Stage 3. A FreeRTOS queue is a thread-safe "mailbox":
// any task can drop a TriggerMessage in, and the camera task takes them out.

// Who sent a trigger (only used to make the Serial messages clearer)
enum TriggerSource : uint8_t {
  TRIGGER_FROM_BUTTON,  // the BOOT button or the central board's Trigger button (D4)
  TRIGGER_FROM_SERIAL,
  TRIGGER_FROM_EEG,  // the live stress detector (Stage 8's eeg_stress.cpp; Stage 5 never sends it)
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
// A small background task (in stage5_main.cpp / stage8_main.cpp) watches the
// BOOT button all the time, in every mode, and prints every press and release.
// It watches the central board's Trigger button (D4) the same way.
// What a press DOES depends on the "button role":
enum ButtonRole : uint8_t {
  BUTTON_NO_ACTION,      // the press is only printed
  BUTTON_SENDS_TRIGGER,  // RECORDING mode: a press sends a trigger (like Stage 3)
};
void setButtonRole(ButtonRole role);
void recheckBootButtonPin(const char *when);  // set GPIO 0 up again and print digitalRead(0)
void printBootButtonState();                  // the 'b' command: GPIO 0 right now

// =============================== SD CARD =====================================
// Both programs keep running WITHOUT an SD card (stage5_main.cpp / stage8_main.cpp):
//   RECORDING mode: photos are not saved, events are only printed to Serial,
//                   and the camera task looks for a card every 10 s.
//   BROWSER mode:   the file pages say "No SD card inserted"; the camera
//                   settings page still works, but can't save.
extern volatile bool sdCardReady;      // true while a card is mounted and usable
bool mountSdCard(bool quiet = false);  // tries ONCE to mount the card. quiet = don't print "Mounting..."
void unmountSdCard();                  // SD.end() + sdCardReady = false

// =========================== SHARED HELPERS ==================================
// stage5_main.cpp / stage8_main.cpp
void haltWithError(const String &message);
String formatSize(uint64_t bytes);
void printBootInfo();  // one line: boot number + why the board (re)started
