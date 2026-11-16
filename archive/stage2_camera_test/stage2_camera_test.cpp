// =============================================================================
// STAGE 2 - CAMERA TEST
// Seeed XIAO ESP32S3 Sense + camera + microSD expansion board
//
// What this program does:
//   1. Checks that PSRAM (the board's 8 MB of extra RAM) is working.
//   2. Mounts the microSD card.
//   3. Starts the camera: JPEG, VGA 640x480, JPEG quality 12, frame buffers
//      stored in PSRAM. (These are the same camera settings Stage 3 uses.)
//   4. Takes ONE photo and saves it to the SD card as  /test.jpg
//   5. Prints success, or the exact error if anything fails.
//
// Type 'r' in the Serial Monitor to take another photo (it overwrites test.jpg).
//
// To build this stage, platformio.ini must contain:
//     build_src_filter = +<stage2_camera_test/>
// =============================================================================

#include <Arduino.h>
#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include "esp_camera.h"  // Espressif camera driver (comes with the ESP32 Arduino core)

// Select the XIAO ESP32S3 pin map, then load the pin numbers from include/camera_pins.h
#define CAMERA_MODEL_XIAO_ESP32S3
#include "camera_pins.h"

// ----------------------------- SD card pins ----------------------------------
const int SD_CS_PIN   = 21;  // Chip Select (shared with the user LED - it may flicker)
const int SD_SCK_PIN  = 7;
const int SD_MISO_PIN = 8;
const int SD_MOSI_PIN = 9;
const uint32_t SD_SPI_FREQUENCY = 4000000;  // 4 MHz: slow but very reliable

// ----------------------------- Settings --------------------------------------
const char *PHOTO_PATH = "/test.jpg";
// Right after the camera starts, its automatic exposure and white balance have
// not adjusted yet, so the first frames are often too dark or green. We throw
// this many frames away before taking the "real" photo.
const int WARMUP_FRAMES = 10;

// -----------------------------------------------------------------------------
// Stops the program forever and keeps repeating the error message every 5 s
// (so you still see it if you open the Serial Monitor late).
// -----------------------------------------------------------------------------
void haltWithError(const String &message) {
  while (true) {
    Serial.println();
    Serial.println("!!! STOPPED: " + message);
    Serial.println("!!! Fix the problem, then press the RESET button on the XIAO.");
    delay(5000);
  }
}

// -----------------------------------------------------------------------------
// Step 1: make sure PSRAM exists. The camera frame buffers live there.
// -----------------------------------------------------------------------------
bool checkPsram() {
  Serial.println("[PSRAM] Step 1: Checking PSRAM...");
  if (!psramFound()) {
    Serial.println("[PSRAM] ERROR: PSRAM not found!");
    Serial.println("        Check platformio.ini has  board_build.arduino.memory_type = qio_opi");
    Serial.println("        and  build_flags = -DBOARD_HAS_PSRAM");
    return false;
  }
  Serial.printf("[PSRAM] OK: %u KB total, %u KB free\n",
                (unsigned)(ESP.getPsramSize() / 1024), (unsigned)(ESP.getFreePsram() / 1024));
  return true;
}

// -----------------------------------------------------------------------------
// Step 2: start SPI and mount the SD card (same as Stage 1).
// -----------------------------------------------------------------------------
bool mountSdCard() {
  Serial.println("[SD] Step 2: Mounting SD card...");
  SPI.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);

  if (!SD.begin(SD_CS_PIN, SPI, SD_SPI_FREQUENCY)) {
    Serial.println("[SD] ERROR: SD.begin() failed. Is the card inserted and FAT32 formatted?");
    Serial.println("     (Run Stage 1 first if you have not got the SD card working yet.)");
    return false;
  }
  if (SD.cardType() == CARD_NONE) {
    Serial.println("[SD] ERROR: no SD card detected (CARD_NONE).");
    return false;
  }
  Serial.printf("[SD] OK: card mounted, %llu MB\n", SD.cardSize() / (1024ULL * 1024ULL));
  return true;
}

// -----------------------------------------------------------------------------
// Turns a camera sensor ID number into a name we can print.
// -----------------------------------------------------------------------------
const char *sensorName(uint16_t pid) {
  switch (pid) {
    case OV2640_PID: return "OV2640";
    case OV3660_PID: return "OV3660";
    case OV5640_PID: return "OV5640";
    default:         return "unknown";
  }
}

// -----------------------------------------------------------------------------
// Step 3: configure and start the camera.
// Returns ESP_OK (= 0) on success, otherwise the driver's error code.
// -----------------------------------------------------------------------------
esp_err_t initCamera() {
  Serial.println("[CAM] Step 3: Starting camera (JPEG, VGA 640x480, quality 12, 2 frame buffers in PSRAM)...");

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
  config.frame_size   = FRAMESIZE_VGA;   // 640 x 480
  config.jpeg_quality = 12;              // 0-63, LOWER number = better quality, bigger file

  // Frame buffers = memory where the driver puts each finished picture.
  // 2 buffers in PSRAM + GRAB_LATEST means the driver keeps capturing in the
  // background and always hands us the NEWEST picture (not an old one).
  config.fb_count    = 2;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.grab_mode   = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("[CAM] ERROR: esp_camera_init() failed with error 0x%x (%s)\n",
                  (unsigned int)err, esp_err_to_name(err));
    switch (err) {
      case ESP_ERR_NOT_FOUND:  // 0x105
        Serial.println("      Meaning: the camera chip did not answer. Check the camera's small");
        Serial.println("      ribbon connector on the Sense board, and that the Sense board is");
        Serial.println("      pressed firmly onto the XIAO. Then unplug USB for 5 s and retry.");
        break;
      case ESP_ERR_NO_MEM:     // 0x101
        Serial.println("      Meaning: not enough memory for the frame buffers. PSRAM is probably");
        Serial.println("      not enabled - check board_build.arduino.memory_type = qio_opi.");
        break;
      default:
        Serial.println("      Try unplugging USB for 5 s (full power cycle) and uploading again.");
        break;
    }
    return err;
  }

  // Print which camera chip is fitted (the Sense ships with OV2640 or OV3660)
  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor != NULL) {
    Serial.printf("[CAM] OK: camera started. Sensor = %s (ID 0x%x)\n",
                  sensorName(sensor->id.PID), (unsigned int)sensor->id.PID);
    // If your photos come out upside down or mirrored, you can uncomment these:
    // sensor->set_vflip(sensor, 1);    // flip vertically
    // sensor->set_hmirror(sensor, 1);  // mirror left-right
  } else {
    Serial.println("[CAM] OK: camera started (could not read sensor ID).");
  }
  return ESP_OK;
}

// -----------------------------------------------------------------------------
// Throw away a few frames so auto-exposure / white balance can settle.
// -----------------------------------------------------------------------------
void warmUpCamera() {
  Serial.printf("[CAM] Warming up: discarding %d frames so exposure can adjust...\n", WARMUP_FRAMES);
  int goodFrames = 0;
  for (int i = 0; i < WARMUP_FRAMES; i++) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb != NULL) {
      goodFrames++;
      esp_camera_fb_return(fb);  // give the buffer straight back to the driver
    }
    delay(100);
  }
  Serial.printf("[CAM] Warm-up done (%d of %d frames captured OK).\n", goodFrames, WARMUP_FRAMES);
}

// -----------------------------------------------------------------------------
// Step 4: take one photo and save it to the SD card. Returns true on success.
// -----------------------------------------------------------------------------
bool takeAndSavePhoto() {
  Serial.println("[CAM] Step 4: Taking photo...");
  unsigned long startMs = millis();
  camera_fb_t *fb = esp_camera_fb_get();  // fb = "frame buffer": the picture + its info
  unsigned long captureMs = millis() - startMs;

  if (fb == NULL) {
    Serial.println("[CAM] ERROR: esp_camera_fb_get() returned NULL - the capture failed.");
    Serial.println("      (Usually a loose camera connector, or a power problem.)");
    return false;
  }

  Serial.printf("[CAM] Got a frame in %lu ms: %u x %u pixels, %u bytes\n",
                captureMs, (unsigned)fb->width, (unsigned)fb->height, (unsigned)fb->len);

  // Sanity check: every JPEG file starts with the two bytes 0xFF 0xD8
  if (fb->format != PIXFORMAT_JPEG || fb->len < 2 || fb->buf[0] != 0xFF || fb->buf[1] != 0xD8) {
    Serial.println("[CAM] ERROR: the frame is not a valid JPEG (missing FF D8 header).");
    esp_camera_fb_return(fb);
    return false;
  }

  // Remember the size, because we must give the frame buffer back soon
  size_t photoBytes = fb->len;

  Serial.printf("[SD] Saving photo to %s ...\n", PHOTO_PATH);
  startMs = millis();
  File file = SD.open(PHOTO_PATH, FILE_WRITE);  // creates or overwrites the file
  if (!file) {
    Serial.println("[SD] ERROR: SD.open() failed - could not create the file.");
    esp_camera_fb_return(fb);
    return false;
  }
  size_t bytesWritten = file.write(fb->buf, fb->len);
  file.close();  // close right away so the data is really saved
  unsigned long writeMs = millis() - startMs;

  // IMPORTANT: always return the frame buffer when you are done with it,
  // otherwise the camera runs out of buffers and stops giving new pictures.
  esp_camera_fb_return(fb);

  if (bytesWritten != photoBytes) {
    Serial.printf("[SD] ERROR: only wrote %u of %u bytes (card full or removed?).\n",
                  (unsigned)bytesWritten, (unsigned)photoBytes);
    return false;
  }
  Serial.printf("[SD] Wrote %u bytes in %lu ms, file closed.\n", (unsigned)bytesWritten, writeMs);

  // Double-check: re-open the file and make sure its size on the card is right
  File check = SD.open(PHOTO_PATH, FILE_READ);
  if (!check) {
    Serial.println("[SD] ERROR: the file could not be re-opened to verify it.");
    return false;
  }
  size_t sizeOnCard = check.size();
  check.close();
  if (sizeOnCard != photoBytes) {
    Serial.printf("[SD] ERROR: file on card is %u bytes, expected %u.\n",
                  (unsigned)sizeOnCard, (unsigned)photoBytes);
    return false;
  }
  Serial.printf("[SD] Verified: %s is %u bytes on the card.\n", PHOTO_PATH, (unsigned)sizeOnCard);
  return true;
}

void setup() {
  Serial.begin(115200);

  // Wait (up to 5 s) for the USB Serial connection, then a bit longer for the
  // Serial Monitor to attach, so the first messages are not lost.
  unsigned long startMs = millis();
  while (!Serial && millis() - startMs < 5000) {
    delay(10);
  }
  delay(1500);

  Serial.println();
  Serial.println("==============================================");
  Serial.println(" STAGE 2: CAMERA TEST");
  Serial.println("==============================================");

  if (!checkPsram()) {
    haltWithError("PSRAM not found (see [PSRAM] messages above).");
  }
  if (!mountSdCard()) {
    haltWithError("SD card could not be mounted (see [SD] messages above).");
  }

  esp_err_t err = initCamera();
  if (err != ESP_OK) {
    haltWithError("esp_camera_init() failed with error 0x" + String((unsigned int)err, HEX) +
                  " (" + esp_err_to_name(err) + ")");
  }

  warmUpCamera();

  if (takeAndSavePhoto()) {
    Serial.println("\n>>> CAMERA TEST PASSED. Photo saved as /test.jpg on the SD card.");
    Serial.println("    Put the card in your computer to look at it, then move on to Stage 3.");
  } else {
    Serial.println("\n>>> CAMERA TEST FAILED. Read the ERROR lines above.");
  }
  Serial.println("    (Type 'r' in the Serial Monitor to take another photo.)");
}

void loop() {
  // Type 'r' in the Serial Monitor to take another photo (overwrites test.jpg)
  if (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') {
      Serial.println();
      if (takeAndSavePhoto()) {
        Serial.println(">>> New photo saved as /test.jpg");
      } else {
        Serial.println(">>> Photo FAILED - see the ERROR lines above.");
      }
    }
  }
  delay(10);
}
