// =============================================================================
// CAMERA: start-up, settings, and /camera_settings.json
// (shared by Stage 5 = env:camera and Stage 8 = env:live_stress)
//
// Both modes use this file:
//   RECORDING mode loads /camera_settings.json from the SD card (or uses the
//   defaults below if the file is missing) and starts the camera with it.
//   BROWSER mode does the same, and its "Camera settings" web page can change
//   the settings while the camera runs and save them back to the file.
//
// The file is plain text (JSON), so you can also open it on a computer:
//   {
//     "frame_size": "VGA",
//     "jpeg_quality": 12,
//     "brightness": 1,
//     ...
//   }
// =============================================================================

#include "camera_app.h"
#include <FS.h>
#include <SD.h>
#include <ArduinoJson.h>  // reads and writes JSON (downloaded by PlatformIO, see lib_deps in platformio.ini)

// Select the XIAO ESP32S3 pin map, then load the pin numbers from include/camera_pins.h
#define CAMERA_MODEL_XIAO_ESP32S3
#include "camera_pins.h"

// ============================== SETTINGS =====================================
// Right after the camera starts, its auto exposure and auto white balance have
// not adjusted to the room yet, so the first photos come out dark and with a
// color tint. All frames taken during this warm-up time are thrown away.
const unsigned long CAMERA_WARMUP_MS = 3000;

// Ranges that depend on the camera chip (from the esp32-camera driver).
//                                  brightness  saturation  AE level  manual    manual
//                                  + contrast                        exposure  gain
const SensorLimits OV3660_LIMITS = { -3, 3,      -4, 4,      -5, 5,    1536,     64 };
const SensorLimits OV2640_LIMITS = { -2, 2,      -2, 2,      -2, 2,    1200,     30 };

// ======================= DEFAULT CAMERA SETTINGS =============================
// Used when /camera_settings.json is missing. Chosen for indoor rooms, which
// are much darker than outdoors and lit by warm (orange-ish) lights.
CameraSettings defaultCameraSettings() {
  CameraSettings s;
  s.frameSize        = FRAMESIZE_VGA;  // 640 x 480, same as Stage 3
  s.jpegQuality      = 12;             // same as Stage 3
  s.brightness       = 1;              // a little brighter than normal (0)
  s.contrast         = 0;
  s.saturation       = 0;
  s.autoExposure     = true;
  s.aeLevel          = 1;              // auto exposure aims a little brighter than normal (0)
  s.manualExposure   = 300;            // (only used if auto exposure is turned off)
  s.autoGain         = true;
  s.gainCeiling      = 16;             // auto gain may brighten up to 16x in dim light
  s.manualGain       = 2;              // (only used if auto gain is turned off)
  s.autoWhiteBalance = true;           // removes the orange/brown tint of indoor lights
  s.wbMode           = 0;              // 0 = Auto
  s.lensCorrection   = true;           // brighter corners
  s.vflip            = false;
  s.hmirror          = false;
  return s;
}

// =============================================================================
//                               HELPERS
// =============================================================================

// The name of the camera chip, e.g. "OV3660"
const char *cameraSensorName() {
  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor == NULL) {
    return "not started";
  }
  switch (sensor->id.PID) {
    case OV2640_PID: return "OV2640";
    case OV3660_PID: return "OV3660";
    case OV5640_PID: return "OV5640";
    default:         return "unknown";
  }
}

// The allowed ranges for the camera chip that is fitted. (OV3660 ranges are
// used for any other chip, and before the camera has started.)
SensorLimits cameraLimits() {
  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor != NULL && sensor->id.PID == OV2640_PID) {
    return OV2640_LIMITS;
  }
  return OV3660_LIMITS;
}

// "VGA" -> FRAMESIZE_VGA. Returns 'fallback' if the name is not one of the choices.
framesize_t frameSizeFromName(String name, framesize_t fallback) {
  name.trim();
  for (int i = 0; i < FRAME_SIZE_OPTION_COUNT; i++) {
    if (name.equalsIgnoreCase(FRAME_SIZE_OPTIONS[i].name)) {
      return FRAME_SIZE_OPTIONS[i].size;
    }
  }
  return fallback;
}

// FRAMESIZE_VGA -> "VGA"
const char *frameSizeName(framesize_t size) {
  for (int i = 0; i < FRAME_SIZE_OPTION_COUNT; i++) {
    if (FRAME_SIZE_OPTIONS[i].size == size) {
      return FRAME_SIZE_OPTIONS[i].name;
    }
  }
  return "?";
}

// Makes sure every setting is inside the range the camera accepts. The values
// may come from a file someone edited by hand, or from the web page.
void clampCameraSettings(CameraSettings &s) {
  SensorLimits limits = cameraLimits();

  // The frame size must be one of the choices (otherwise use VGA)
  bool frameSizeOk = false;
  for (int i = 0; i < FRAME_SIZE_OPTION_COUNT; i++) {
    if (FRAME_SIZE_OPTIONS[i].size == s.frameSize) {
      frameSizeOk = true;
    }
  }
  if (!frameSizeOk) {
    s.frameSize = FRAMESIZE_VGA;
  }

  // The gain ceiling must be one of 2, 4, 8, 16, 32, 64 (otherwise use 16)
  bool gainCeilingOk = false;
  for (int i = 0; i < GAIN_CEILING_OPTION_COUNT; i++) {
    if (GAIN_CEILING_OPTIONS[i] == s.gainCeiling) {
      gainCeilingOk = true;
    }
  }
  if (!gainCeilingOk) {
    s.gainCeiling = 16;
  }

  // constrain(x, low, high) = x, but never below low or above high
  s.jpegQuality    = constrain(s.jpegQuality, JPEG_QUALITY_MIN, JPEG_QUALITY_MAX);
  s.brightness     = constrain(s.brightness, limits.levelMin, limits.levelMax);
  s.contrast       = constrain(s.contrast, limits.levelMin, limits.levelMax);
  s.saturation     = constrain(s.saturation, limits.saturationMin, limits.saturationMax);
  s.aeLevel        = constrain(s.aeLevel, limits.aeLevelMin, limits.aeLevelMax);
  s.manualExposure = constrain(s.manualExposure, 0, limits.manualExposureMax);
  s.manualGain     = constrain(s.manualGain, 0, limits.manualGainMax);
  s.wbMode         = constrain(s.wbMode, 0, WB_MODE_COUNT - 1);
}

// Prints all the settings in a few lines (handy to know what a session used)
void printCameraSettings(const CameraSettings &s) {
  Serial.printf("[CAM] Settings: %s, JPEG quality %d, brightness %d, contrast %d, saturation %d\n",
                frameSizeName(s.frameSize), s.jpegQuality, s.brightness, s.contrast, s.saturation);
  if (s.autoExposure) {
    Serial.printf("[CAM]   auto exposure ON (AE level %d)", s.aeLevel);
  } else {
    Serial.printf("[CAM]   auto exposure OFF (manual exposure %d)", s.manualExposure);
  }
  if (s.autoGain) {
    Serial.printf(", auto gain ON (gain ceiling %dx)\n", s.gainCeiling);
  } else {
    Serial.printf(", auto gain OFF (manual gain %d)\n", s.manualGain);
  }
  Serial.printf("[CAM]   auto white balance %s (mode %s), lens correction %s, vflip %s, hmirror %s\n",
                s.autoWhiteBalance ? "ON" : "OFF", WB_MODE_NAMES[s.wbMode], s.lensCorrection ? "ON" : "OFF",
                s.vflip ? "ON" : "OFF", s.hmirror ? "ON" : "OFF");
}

// =============================================================================
//                          STARTING THE CAMERA
// =============================================================================

// Sends the settings to the camera chip. Works while the camera is running,
// which is how the "Camera settings" page changes things live.
void applyCameraSettings(const CameraSettings &c) {
  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor == NULL) {
    return;  // camera not started
  }

  sensor->set_framesize(sensor, c.frameSize);
  sensor->set_quality(sensor, c.jpegQuality);
  sensor->set_brightness(sensor, c.brightness);
  sensor->set_contrast(sensor, c.contrast);
  sensor->set_saturation(sensor, c.saturation);

  sensor->set_exposure_ctrl(sensor, c.autoExposure ? 1 : 0);
  sensor->set_ae_level(sensor, c.aeLevel);
  if (!c.autoExposure) {
    sensor->set_aec_value(sensor, c.manualExposure);
  }

  sensor->set_gain_ctrl(sensor, c.autoGain ? 1 : 0);
  // The two chips want the gain ceiling in different forms:
  if (sensor->id.PID == OV2640_PID) {
    // OV2640: a position in the list 2x, 4x, 8x, 16x, ... (0 = 2x, 1 = 4x, 2 = 8x, ...)
    int position = 0;
    for (int x = 2; x < c.gainCeiling; x *= 2) {
      position++;
    }
    sensor->set_gainceiling(sensor, (gainceiling_t)position);
  } else {
    // OV3660 / OV5640: the gain x 16, as a 10-bit number (so 1023 at most)
    int value = c.gainCeiling * 16;
    if (value > 1023) {
      value = 1023;
    }
    sensor->set_gainceiling(sensor, (gainceiling_t)value);
  }
  if (!c.autoGain) {
    sensor->set_agc_gain(sensor, c.manualGain);
  }

  sensor->set_whitebal(sensor, c.autoWhiteBalance ? 1 : 0);
  sensor->set_wb_mode(sensor, c.wbMode);

  sensor->set_lenc(sensor, c.lensCorrection ? 1 : 0);
  sensor->set_vflip(sensor, c.vflip ? 1 : 0);
  sensor->set_hmirror(sensor, c.hmirror ? 1 : 0);
}

// Throws away frames for CAMERA_WARMUP_MS so exposure and white balance settle.
void warmUpCamera() {
  Serial.printf("[CAM] Warming up for %lu s so exposure and white balance can adjust...\n",
                CAMERA_WARMUP_MS / 1000);
  unsigned long startMs = millis();
  int framesThrownAway = 0;
  while (millis() - startMs < CAMERA_WARMUP_MS) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb != NULL) {
      framesThrownAway++;
      esp_camera_fb_return(fb);  // give the buffer straight back to the driver
    }
  }
  Serial.printf("[CAM] Warm-up done (%d frames thrown away).\n", framesThrownAway);
}

// Starts the camera with 'settings', then warms it up. Any setting outside the
// range of the fitted chip is corrected (that's why 'settings' isn't const).
// Returns false if the camera did not start.
bool initCamera(CameraSettings &settings) {
  Serial.println("[CAM] Starting the camera...");

  if (!psramFound()) {
    Serial.println("[CAM] ERROR: PSRAM not found! Check platformio.ini has");
    Serial.println("      board_build.arduino.memory_type = qio_opi  and  build_flags = -DBOARD_HAS_PSRAM");
    return false;
  }

  camera_config_t config = {};  // "= {}" starts every setting at 0

  // Hardware timer used to generate the camera's clock signal
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;

  // Pins (numbers come from camera_pins.h)
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;  // 20 MHz camera clock

  // Image settings
  config.pixel_format = PIXFORMAT_JPEG;  // the camera compresses to JPEG itself
  config.frame_size   = settings.frameSize;
  config.jpeg_quality = settings.jpegQuality;

  // Memory for each photo. We set it ourselves (instead of letting the driver
  // guess from the frame size) so there is room for XGA photos even if the
  // settings page switches to XGA while the camera is running.
  config.jpeg_buffer_size = MAX_JPEG_BYTES;

  // 2 frame buffers in PSRAM + GRAB_LATEST: the driver keeps capturing in the
  // background, so every esp_camera_fb_get() returns a FRESH picture.
  config.fb_count    = 2;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.grab_mode   = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("[CAM] ERROR: esp_camera_init() failed with error 0x%x (%s)\n",
                  (unsigned int)err, esp_err_to_name(err));
    if (err == ESP_ERR_NOT_FOUND) {
      Serial.println("      Meaning: camera not detected. Check the camera ribbon connector and");
      Serial.println("      that the Sense board is seated, then unplug USB for 5 s and retry.");
    } else if (err == ESP_ERR_NO_MEM) {
      Serial.println("      Meaning: out of memory - PSRAM is probably not enabled.");
    }
    return false;
  }
  Serial.printf("[CAM] OK: camera started. Sensor = %s\n", cameraSensorName());

  clampCameraSettings(settings);  // now we know which chip it is, so check the ranges again
  applyCameraSettings(settings);
  printCameraSettings(settings);
  warmUpCamera();
  return true;
}

// =============================================================================
//                     /camera_settings.json ON THE SD CARD
// =============================================================================

// Reads /camera_settings.json into 'settings'. Any value missing from the file
// keeps the value 'settings' already has (normally the default).
// Returns false if the file is missing or is not valid JSON.
bool loadCameraSettings(CameraSettings &settings) {
  if (!sdCardReady) {
    Serial.println("[CAM] No SD card - using the default camera settings.");
    return false;
  }
  File file = SD.open(CAMERA_SETTINGS_PATH, FILE_READ);
  if (!file) {
    Serial.printf("[CAM] No %s on the SD card yet - using the default settings.\n", CAMERA_SETTINGS_PATH);
    return false;
  }

  JsonDocument doc;  // holds the contents of the file
  DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error) {
    Serial.printf("[CAM] WARNING: %s is not valid JSON (%s) - using the default settings.\n",
                  CAMERA_SETTINGS_PATH, error.c_str());
    return false;
  }

  // doc["name"] | x   means: the value called "name" in the file, or x if it is missing
  settings.frameSize        = frameSizeFromName(doc["frame_size"] | "", settings.frameSize);
  settings.jpegQuality      = doc["jpeg_quality"]       | settings.jpegQuality;
  settings.brightness       = doc["brightness"]         | settings.brightness;
  settings.contrast         = doc["contrast"]           | settings.contrast;
  settings.saturation       = doc["saturation"]         | settings.saturation;
  settings.autoExposure     = doc["auto_exposure"]      | settings.autoExposure;
  settings.aeLevel          = doc["ae_level"]           | settings.aeLevel;
  settings.manualExposure   = doc["manual_exposure"]    | settings.manualExposure;
  settings.autoGain         = doc["auto_gain"]          | settings.autoGain;
  settings.gainCeiling      = doc["gain_ceiling"]       | settings.gainCeiling;
  settings.manualGain       = doc["manual_gain"]        | settings.manualGain;
  settings.autoWhiteBalance = doc["auto_white_balance"] | settings.autoWhiteBalance;
  settings.wbMode           = doc["wb_mode"]            | settings.wbMode;
  settings.lensCorrection   = doc["lens_correction"]    | settings.lensCorrection;
  settings.vflip            = doc["vflip"]              | settings.vflip;
  settings.hmirror          = doc["hmirror"]            | settings.hmirror;

  clampCameraSettings(settings);
  Serial.printf("[CAM] Loaded camera settings from %s\n", CAMERA_SETTINGS_PATH);
  return true;
}

// Writes 'settings' to /camera_settings.json (replacing the old file).
// Returns false if there is no SD card or the file couldn't be written.
bool saveCameraSettings(const CameraSettings &settings) {
  if (!sdCardReady) {
    Serial.println("[CAM] Can't save the camera settings: no SD card inserted.");
    return false;
  }
  JsonDocument doc;
  doc["frame_size"]         = frameSizeName(settings.frameSize);
  doc["jpeg_quality"]       = settings.jpegQuality;
  doc["brightness"]         = settings.brightness;
  doc["contrast"]           = settings.contrast;
  doc["saturation"]         = settings.saturation;
  doc["auto_exposure"]      = settings.autoExposure;
  doc["ae_level"]           = settings.aeLevel;
  doc["manual_exposure"]    = settings.manualExposure;
  doc["auto_gain"]          = settings.autoGain;
  doc["gain_ceiling"]       = settings.gainCeiling;
  doc["manual_gain"]        = settings.manualGain;
  doc["auto_white_balance"] = settings.autoWhiteBalance;
  doc["wb_mode"]            = settings.wbMode;
  doc["lens_correction"]    = settings.lensCorrection;
  doc["vflip"]              = settings.vflip;
  doc["hmirror"]            = settings.hmirror;

  File file = SD.open(CAMERA_SETTINGS_PATH, FILE_WRITE);  // creates or replaces the file
  if (!file) {
    Serial.printf("[CAM] ERROR: could not create %s\n", CAMERA_SETTINGS_PATH);
    return false;
  }
  size_t bytesWritten = serializeJsonPretty(doc, file);  // "Pretty" = one setting per line
  file.close();  // close right away so the data is really saved

  if (bytesWritten == 0) {
    Serial.printf("[CAM] ERROR: could not write %s (card full?)\n", CAMERA_SETTINGS_PATH);
    return false;
  }
  Serial.printf("[CAM] Saved camera settings to %s\n", CAMERA_SETTINGS_PATH);
  printCameraSettings(settings);
  return true;
}
