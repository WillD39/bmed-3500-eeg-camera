// stage5.h
// =============================================================================
// STAGE 5 - shared declarations
//
// Every .cpp file in src/stage5_main/ starts with  #include "stage5.h".
// This file holds what more than one of them needs: pin numbers, the two
// modes, the trigger message + sendTrigger(), and the camera settings.
//
// The files in this folder:
//   stage5_main.cpp     setup() + loop(). The start-up banner + boot counter,
//                       picking the mode, the BOOT button, the SD card, and
//                       switching modes.
//   recording_mode.cpp  RECORDING mode = Stage 3 (rolling photo buffer +
//                       triggered events). WiFi is OFF.
//   browser_mode.cpp    BROWSER mode = Stage 4 (WiFi file browser) + the
//                       "Camera settings" web page.
//   camera.cpp          Starting the camera, the camera settings, and the
//                       /camera_settings.json file on the SD card.
//
// LATER (EEG): put the EEG code in its own .cpp file in this folder, start it
// with  #include "stage5.h"  and call  sendTrigger(score, TRIGGER_FROM_EEG);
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

const char *modeName(RunMode mode);        // "RECORDING" or "BROWSER"     (stage5_main.cpp)
void saveModeAndRestart(RunMode newMode);  // save the mode in NVS + restart (stage5_main.cpp)

// 'a' in RECORDING mode: BROWSER mode should skip the home WiFi after the
// restart and go straight to the board's own network.           (stage5_main.cpp)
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
  TRIGGER_FROM_EEG,  // for the EEG code you will add later
};

// One message in the queue = one trigger
struct TriggerMessage {
  unsigned long timestampMs;  // millis() at the moment the trigger happened
  float score;                // how strong the trigger is (EEG later). Button/Serial send 1.0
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
// A small background task (in stage5_main.cpp) watches the BOOT button all the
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
// Stage 5 keeps running WITHOUT an SD card (stage5_main.cpp):
//   RECORDING mode: photos are not saved, events are only printed to Serial,
//                   and the camera task looks for a card every 10 s.
//   BROWSER mode:   the file pages say "No SD card inserted"; the camera
//                   settings page still works, but can't save.
extern volatile bool sdCardReady;      // true while a card is mounted and usable
bool mountSdCard(bool quiet = false);  // tries ONCE to mount the card. quiet = don't print "Mounting..."
void unmountSdCard();                  // SD.end() + sdCardReady = false

// =========================== SHARED HELPERS ==================================
// stage5_main.cpp
void haltWithError(const String &message);
String formatSize(uint64_t bytes);
void printBootInfo();  // one line: boot number + why the board (re)started
