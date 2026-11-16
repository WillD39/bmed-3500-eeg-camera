// =============================================================================
// STAGE 3 - ROLLING PHOTO BUFFER WITH TRIGGERED EVENTS
// Seeed XIAO ESP32S3 Sense + camera + microSD expansion board
//
// What this program does:
//   - Takes a JPEG photo every 2 seconds and keeps only the 2 newest photos in
//     a "ring buffer" in PSRAM (older photos are simply overwritten).
//   - When a TRIGGER happens, it saves to the SD card:
//         event_01_a.jpg, event_01_b.jpg  = the 2 photos from BEFORE the trigger
//         event_01_c.jpg, event_01_d.jpg  = the next 2 photos AFTER the trigger
//     and adds one line to events.csv describing the event.
//   - Triggers: press the BOOT button, or type 't' in the Serial Monitor.
//   - After a trigger fires, new triggers are ignored for 10 seconds.
//   - Every power-up makes a new folder: /session_001, /session_002, ...
//
// How the pieces talk to each other:
//
//   loop()  (Arduino's main task, core 1)          cameraTask  (our task, core 0)
//   -------------------------------------          ------------------------------
//   watches the BOOT button and Serial.            Waits on the trigger queue.
//   On a trigger it calls sendTrigger(),  ----->   Every 2 s: takes a photo into
//   which drops a TriggerMessage          QUEUE    the ring buffer. On a trigger:
//   (timestamp + score) into the queue.            saves the "before" photos, then
//                                                  the next 2 "after" photos, then
//   LATER: the EEG code calls sendTrigger()        writes a line to events.csv.
//   too - nothing else needs to change.
//
// Serial Monitor commands:   t = trigger an event     s = print status
//
// To build this stage, platformio.ini must contain:
//     build_src_filter = +<stage3_rolling_buffer/>
// =============================================================================

#include <Arduino.h>
#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include "esp_camera.h"
#include <freertos/queue.h>  // FreeRTOS queues (FreeRTOS is the multitasking system on the ESP32)

#define CAMERA_MODEL_XIAO_ESP32S3
#include "camera_pins.h"

// ============================== SETTINGS =====================================
const unsigned long PHOTO_INTERVAL_MS   = 2000;   // take a photo every 2 s
const unsigned long TRIGGER_COOLDOWN_MS = 10000;  // ignore new triggers for 10 s after one fires

const int RING_SIZE        = 2;                       // photos kept in memory = "before" photos
const int AFTER_PHOTOS     = 2;                       // photos saved after the trigger
const int PHOTOS_PER_EVENT = RING_SIZE + AFTER_PHOTOS; // = 4 files: a, b, c, d

// Memory reserved for EACH photo in the ring buffer. A 640x480 JPEG at
// quality 12 is usually 20-60 KB, so 200 KB leaves plenty of room.
const size_t MAX_JPEG_BYTES = 200 * 1024;

const int TRIGGER_QUEUE_LENGTH = 10;  // how many trigger messages can wait in the queue

const int BOOT_BUTTON_PIN = 0;                  // the XIAO's BOOT button is on GPIO 0
const unsigned long BUTTON_DEBOUNCE_MS = 50;    // ignore button "bounce" shorter than this

const int WARMUP_FRAMES = 10;  // frames thrown away at start-up so exposure can settle

const bool PRINT_EVERY_PHOTO = true;  // set to false to stop the "[PHOTO] ..." line every 2 s

// SD card pins on the Sense expansion board
const int SD_CS_PIN   = 21;  // Chip Select (shared with the user LED - it may flicker)
const int SD_SCK_PIN  = 7;
const int SD_MISO_PIN = 8;
const int SD_MOSI_PIN = 9;
const uint32_t SD_SPI_FREQUENCY = 4000000;  // 4 MHz: slow but very reliable

// ============================ TRIGGER QUEUE ==================================
// A FreeRTOS queue is a thread-safe "mailbox". Any task can drop a message in,
// and the camera task takes messages out one at a time, in order.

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

QueueHandle_t triggerQueue = NULL;  // created in setup()

// -----------------------------------------------------------------------------
// Put a trigger message into the queue. Safe to call from any task.
//
// LATER (EEG): your EEG code only needs to call
//     sendTrigger(score, TRIGGER_FROM_EEG);
// (If you ever call it from an interrupt handler, use xQueueSendFromISR instead.)
// -----------------------------------------------------------------------------
bool sendTrigger(float score, TriggerSource source) {
  if (triggerQueue == NULL) {
    return false;  // queue not created yet
  }

  TriggerMessage msg;
  msg.timestampMs = millis();
  msg.score = score;
  msg.source = source;

  // Last argument 0 = "don't wait": if the queue is full, give up immediately
  if (xQueueSend(triggerQueue, &msg, 0) != pdTRUE) {
    Serial.println("[TRIGGER] WARNING: trigger queue is full - this trigger was dropped.");
    return false;
  }
  return true;
}

const char *triggerSourceName(TriggerSource source) {
  switch (source) {
    case TRIGGER_FROM_BUTTON: return "BOOT button";
    case TRIGGER_FROM_SERIAL: return "Serial 't'";
    case TRIGGER_FROM_EEG:    return "EEG";
    default:                  return "unknown";
  }
}

// ============================ RING BUFFER ====================================
// The ring buffer is RING_SIZE "slots". Each new photo goes into the next slot,
// wrapping back to slot 0 at the end, so the oldest photo is always the one
// that gets overwritten.
struct Photo {
  uint8_t *data;            // JPEG bytes (memory reserved in PSRAM at start-up)
  size_t length;            // how many bytes of 'data' this photo uses
  unsigned long takenAtMs;  // millis() when the photo was captured
  unsigned long number;     // photo counter since power-up: 1, 2, 3, ...
};

Photo ring[RING_SIZE];
int ringNextSlot = 0;            // slot the NEXT photo goes into (= the oldest photo once full)
int ringCount = 0;               // how many slots hold a photo so far (0 .. RING_SIZE)
unsigned long photosTaken = 0;   // total photos taken since power-up

// ============================ SESSION + EVENT STATE ==========================
// After setup(), these are only changed by the camera task.
String sessionFolder;  // e.g. "/session_007"
String csvPath;        // e.g. "/session_007/events.csv"

int eventNumber = 0;                       // number of the latest event (0 = none yet)
bool eventInProgress = false;              // true while we still need "after" photos
int afterPhotosSaved = 0;                  // "after" photos saved so far for this event
unsigned long eventTriggerMs = 0;          // trigger time of the current event
String eventFileNames[PHOTOS_PER_EVENT];   // names for a, b, c, d (written to events.csv)
bool anyTriggerAccepted = false;           // false until the first event
unsigned long lastAcceptedTriggerMs = 0;   // used for the 10 s cooldown

// =============================================================================
//                              HELPER FUNCTIONS
// =============================================================================

// Stops the program forever, repeating the message every 5 s (so you still see
// it if you open the Serial Monitor late).
void haltWithError(const String &message) {
  while (true) {
    Serial.println();
    Serial.println("!!! STOPPED: " + message);
    Serial.println("!!! Fix the problem, then press the RESET button on the XIAO.");
    delay(5000);
  }
}

// ---------- PSRAM ----------
bool checkPsram() {
  Serial.println("[PSRAM] Step 1: Checking PSRAM...");
  if (!psramFound()) {
    Serial.println("[PSRAM] ERROR: PSRAM not found! Check board_build.arduino.memory_type = qio_opi");
    return false;
  }
  Serial.printf("[PSRAM] OK: %u KB total, %u KB free\n",
                (unsigned)(ESP.getPsramSize() / 1024), (unsigned)(ESP.getFreePsram() / 1024));
  return true;
}

// ---------- SD card ----------
bool mountSdCard() {
  Serial.println("[SD] Step 2: Mounting SD card...");
  SPI.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);

  if (!SD.begin(SD_CS_PIN, SPI, SD_SPI_FREQUENCY)) {
    Serial.println("[SD] ERROR: SD.begin() failed. Is the card inserted and FAT32 formatted?");
    return false;
  }
  if (SD.cardType() == CARD_NONE) {
    Serial.println("[SD] ERROR: no SD card detected (CARD_NONE).");
    return false;
  }
  Serial.printf("[SD] OK: card mounted, %llu MB\n", SD.cardSize() / (1024ULL * 1024ULL));
  return true;
}

// Looks through the card's top folder for "session_NNN" folders and returns
// the biggest NNN found (0 if there are none).
int findHighestSessionNumber() {
  int highest = 0;
  File root = SD.open("/");
  if (!root) {
    return 0;
  }

  File entry = root.openNextFile();
  while (entry) {
    if (entry.isDirectory()) {
      String name = entry.name();
      if (name.startsWith("/")) {
        name = name.substring(1);  // some core versions include the leading "/"
      }
      if (name.startsWith("session_")) {
        int n = name.substring(8).toInt();  // "session_007" -> 7
        if (n > highest) {
          highest = n;
        }
      }
    }
    entry.close();
    entry = root.openNextFile();
  }
  root.close();
  return highest;
}

// Creates /session_NNN (one higher than any existing session folder) and an
// events.csv inside it with a header row.
bool createSessionFolder() {
  Serial.println("[SD] Step 3: Creating a new session folder...");

  int sessionNumber = findHighestSessionNumber() + 1;
  char path[24];
  snprintf(path, sizeof(path), "/session_%03d", sessionNumber);  // %03d = 3 digits, e.g. 007
  sessionFolder = path;
  csvPath = sessionFolder + "/events.csv";

  if (!SD.mkdir(sessionFolder)) {
    Serial.printf("[SD] ERROR: could not create folder %s\n", sessionFolder.c_str());
    return false;
  }
  Serial.printf("[SD] Created folder %s\n", sessionFolder.c_str());

  // Header row so the CSV opens nicely in Excel / Python.
  // file_a, file_b = before the trigger; file_c, file_d = after.
  String header = "event,trigger_ms";
  for (int i = 0; i < PHOTOS_PER_EVENT; i++) {
    header += ",file_";
    header += (char)('a' + i);
  }

  File file = SD.open(csvPath, FILE_WRITE);
  if (!file) {
    Serial.printf("[SD] ERROR: could not create %s\n", csvPath.c_str());
    return false;
  }
  file.println(header);
  file.close();  // close right after writing
  Serial.printf("[SD] Created %s with header: %s\n", csvPath.c_str(), header.c_str());
  return true;
}

// Saves a block of JPEG bytes to a file. Returns true on success.
bool saveJpegToSd(const String &path, const uint8_t *data, size_t length) {
  unsigned long startMs = millis();

  File file = SD.open(path, FILE_WRITE);
  if (!file) {
    Serial.printf("[SD] ERROR: could not create %s\n", path.c_str());
    return false;
  }
  size_t bytesWritten = file.write(data, length);
  file.close();  // close every file right after writing it

  if (bytesWritten != length) {
    Serial.printf("[SD] ERROR: %s - only wrote %u of %u bytes (card full?)\n",
                  path.c_str(), (unsigned)bytesWritten, (unsigned)length);
    return false;
  }
  Serial.printf("[SD] Saved %s (%u bytes, %lu ms)\n", path.c_str(), (unsigned)length, millis() - startMs);
  return true;
}

// Adds one line for the current event to events.csv, e.g.
//   1,53210,event_01_a.jpg,event_01_b.jpg,event_01_c.jpg,event_01_d.jpg
bool appendEventToCsv() {
  String line = String(eventNumber) + "," + String(eventTriggerMs);
  for (int i = 0; i < PHOTOS_PER_EVENT; i++) {
    line += "," + eventFileNames[i];
  }

  File file = SD.open(csvPath, FILE_APPEND);  // FILE_APPEND = add to the end, keep old lines
  if (!file) {
    Serial.printf("[CSV] ERROR: could not open %s\n", csvPath.c_str());
    return false;
  }
  file.println(line);
  file.close();  // close right after writing
  Serial.printf("[CSV] Added to events.csv: %s\n", line.c_str());
  return true;
}

// ---------- Camera ----------
const char *sensorName(uint16_t pid) {
  switch (pid) {
    case OV2640_PID: return "OV2640";
    case OV3660_PID: return "OV3660";
    case OV5640_PID: return "OV5640";
    default:         return "unknown";
  }
}

// Same camera settings as Stage 2. Returns ESP_OK (= 0) on success.
esp_err_t initCamera() {
  Serial.println("[CAM] Step 4: Starting camera (JPEG, VGA 640x480, quality 12, frame buffers in PSRAM)...");

  camera_config_t config = {};  // "= {}" starts every setting at 0
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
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
  config.xclk_freq_hz = 20000000;

  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size   = FRAMESIZE_VGA;   // 640 x 480
  config.jpeg_quality = 12;              // 0-63, lower = better quality, bigger file

  // 2 frame buffers in PSRAM + GRAB_LATEST: the driver keeps capturing in the
  // background, so every esp_camera_fb_get() returns a FRESH picture
  // (not one that has been sitting in memory since 2 s ago).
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
    return err;
  }

  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor != NULL) {
    Serial.printf("[CAM] OK: camera started. Sensor = %s (ID 0x%x)\n",
                  sensorName(sensor->id.PID), (unsigned int)sensor->id.PID);
    // If photos come out upside down or mirrored, uncomment one of these:
    // sensor->set_vflip(sensor, 1);
    // sensor->set_hmirror(sensor, 1);
  }
  return ESP_OK;
}

// Throw away a few frames so auto-exposure / white balance can settle.
void warmUpCamera() {
  Serial.printf("[CAM] Warming up: discarding %d frames so exposure can adjust...\n", WARMUP_FRAMES);
  for (int i = 0; i < WARMUP_FRAMES; i++) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb != NULL) {
      esp_camera_fb_return(fb);
    }
    delay(100);
  }
  Serial.println("[CAM] Warm-up done.");
}

// ---------- Ring buffer ----------
// Reserve the memory for every ring slot ONCE at start-up, so we never have to
// allocate/free memory while running (that can fragment memory over time).
bool allocateRingBuffer() {
  Serial.printf("[RING] Step 5: Reserving %d x %u KB in PSRAM for the photo ring buffer...\n",
                RING_SIZE, (unsigned)(MAX_JPEG_BYTES / 1024));
  for (int i = 0; i < RING_SIZE; i++) {
    ring[i].data = (uint8_t *)ps_malloc(MAX_JPEG_BYTES);  // ps_malloc = malloc() but in PSRAM
    if (ring[i].data == NULL) {
      Serial.printf("[RING] ERROR: ps_malloc failed for slot %d\n", i);
      return false;
    }
    ring[i].length = 0;
  }
  Serial.printf("[RING] OK. Free PSRAM now: %u KB\n", (unsigned)(ESP.getFreePsram() / 1024));
  return true;
}

// Takes one photo and copies it into the next ring slot (overwriting the oldest
// photo). Returns a pointer to the slot, or NULL if the capture failed.
Photo *capturePhotoIntoRing() {
  camera_fb_t *fb = esp_camera_fb_get();
  unsigned long nowMs = millis();

  if (fb == NULL) {
    Serial.println("[CAM] ERROR: esp_camera_fb_get() returned NULL - photo skipped.");
    return NULL;
  }
  if (fb->len > MAX_JPEG_BYTES) {
    Serial.printf("[CAM] ERROR: photo is %u bytes, bigger than a ring slot (%u bytes) - skipped.\n",
                  (unsigned)fb->len, (unsigned)MAX_JPEG_BYTES);
    esp_camera_fb_return(fb);
    return NULL;
  }

  int slotIndex = ringNextSlot;
  Photo &slot = ring[slotIndex];

  // 1) Copy the JPEG bytes from the camera's buffer into OUR buffer...
  memcpy(slot.data, fb->buf, fb->len);
  slot.length = fb->len;
  slot.takenAtMs = nowMs;
  slot.number = ++photosTaken;

  // 2) ...then give the camera's buffer straight back so it can keep capturing.
  esp_camera_fb_return(fb);

  // Move to the next slot, wrapping around: 0, 1, 0, 1, ...
  ringNextSlot = (ringNextSlot + 1) % RING_SIZE;
  if (ringCount < RING_SIZE) {
    ringCount++;
  }

  if (PRINT_EVERY_PHOTO) {
    Serial.printf("[PHOTO] #%lu at %lu ms, %u bytes -> ring slot %d\n",
                  slot.number, slot.takenAtMs, (unsigned)slot.length, slotIndex);
  }
  return &slot;
}

// =============================================================================
//                         EVENT HANDLING (camera task)
// =============================================================================

// Called by the camera task when a trigger message comes out of the queue.
// Decides whether to accept it, and if so saves the 2 "before" photos.
void handleTrigger(const TriggerMessage &msg) {
  Serial.printf("\n[TRIGGER] Received from %s at %lu ms (score %.2f)\n",
                triggerSourceName(msg.source), msg.timestampMs, msg.score);

  // Rule 1: only one event at a time
  if (eventInProgress) {
    Serial.printf("[TRIGGER] Ignored: event %02d is still collecting its 'after' photos.\n", eventNumber);
    return;
  }

  // Rule 2: ignore triggers within 10 s of the last accepted trigger
  if (anyTriggerAccepted) {
    long msSinceLast = (long)(msg.timestampMs - lastAcceptedTriggerMs);
    if (msSinceLast < (long)TRIGGER_COOLDOWN_MS) {
      Serial.printf("[TRIGGER] Ignored: cooldown active, %.1f s left.\n",
                    ((long)TRIGGER_COOLDOWN_MS - msSinceLast) / 1000.0);
      return;
    }
  }

  // ---- Trigger accepted: start a new event ----
  anyTriggerAccepted = true;
  lastAcceptedTriggerMs = msg.timestampMs;
  eventNumber++;
  eventTriggerMs = msg.timestampMs;
  eventInProgress = true;
  afterPhotosSaved = 0;

  // Build the 4 file names: event_01_a.jpg ... event_01_d.jpg
  for (int i = 0; i < PHOTOS_PER_EVENT; i++) {
    char name[32];
    snprintf(name, sizeof(name), "event_%02d_%c.jpg", eventNumber, 'a' + i);
    eventFileNames[i] = name;
  }

  Serial.printf("[EVENT %02d] ACCEPTED. Saving %d 'before' photos to %s ...\n",
                eventNumber, RING_SIZE, sessionFolder.c_str());

  // Save the buffered photos, oldest first: a = oldest, b = newest.
  // When the ring is full, the oldest photo is in slot ringNextSlot.
  for (int i = 0; i < RING_SIZE; i++) {
    // Right after power-up the ring may not be full yet, so the oldest
    // position(s) can be empty. Those are recorded as "none" in events.csv.
    if (i < RING_SIZE - ringCount) {
      Serial.printf("[EVENT %02d] WARNING: no buffered photo for %s yet (just powered up?) - skipped.\n",
                    eventNumber, eventFileNames[i].c_str());
      eventFileNames[i] = "none";
      continue;
    }

    Photo &photo = ring[(ringNextSlot + i) % RING_SIZE];
    Serial.printf("[EVENT %02d] Before photo %d of %d = photo #%lu, taken %ld ms before the trigger\n",
                  eventNumber, i + 1, RING_SIZE, photo.number, (long)(msg.timestampMs - photo.takenAtMs));

    if (!saveJpegToSd(sessionFolder + "/" + eventFileNames[i], photo.data, photo.length)) {
      eventFileNames[i] = "failed";  // record the failure in events.csv
    }
  }

  Serial.printf("[EVENT %02d] Waiting for the next %d photos ('after' photos)...\n", eventNumber, AFTER_PHOTOS);
}

// Called by the camera task for each new photo while an event is in progress.
// Saves it as the next "after" file (c, then d). After the last one, writes
// the line to events.csv and ends the event.
void saveAfterPhoto(const Photo &photo) {
  int fileIndex = RING_SIZE + afterPhotosSaved;  // 2 -> 'c', 3 -> 'd'

  Serial.printf("[EVENT %02d] After photo %d of %d = photo #%lu, taken %ld ms after the trigger\n",
                eventNumber, afterPhotosSaved + 1, AFTER_PHOTOS, photo.number,
                (long)(photo.takenAtMs - eventTriggerMs));

  if (!saveJpegToSd(sessionFolder + "/" + eventFileNames[fileIndex], photo.data, photo.length)) {
    eventFileNames[fileIndex] = "failed";
  }
  afterPhotosSaved++;

  if (afterPhotosSaved >= AFTER_PHOTOS) {
    appendEventToCsv();
    eventInProgress = false;

    long cooldownLeftMs = (long)TRIGGER_COOLDOWN_MS - (long)(millis() - lastAcceptedTriggerMs);
    Serial.printf("[EVENT %02d] COMPLETE.", eventNumber);
    if (cooldownLeftMs > 0) {
      Serial.printf(" New triggers accepted in %.1f s.\n\n", cooldownLeftMs / 1000.0);
    } else {
      Serial.println(" Ready for the next trigger.\n");
    }
  }
}

// -----------------------------------------------------------------------------
// THE CAMERA TASK
// Runs forever in its own FreeRTOS task. It is the ONLY code that uses the
// camera and the SD card after setup() finishes. (The SD library is not safe
// to use from two tasks at once, so keep it that way when you add EEG code.)
// -----------------------------------------------------------------------------
void cameraTask(void *parameter) {
  Serial.println("[TASK] Camera task started.");
  unsigned long nextPhotoMs = millis();  // take the first photo right away

  while (true) {
    // How long until the next photo is due? (0 if it is already due)
    long waitMs = (long)(nextPhotoMs - millis());
    if (waitMs < 0) {
      waitMs = 0;
    }

    // Sleep until EITHER a trigger arrives in the queue OR it is photo time.
    // xQueueReceive returns pdTRUE if it got a message, pdFALSE if it timed out.
    TriggerMessage msg;
    if (xQueueReceive(triggerQueue, &msg, pdMS_TO_TICKS(waitMs)) == pdTRUE) {
      handleTrigger(msg);
      continue;  // go back to waiting for the rest of the time
    }

    // No trigger arrived before photo time -> take the next photo
    Photo *photo = capturePhotoIntoRing();

    // If an event is waiting for "after" photos, this photo is one of them
    if (eventInProgress && photo != NULL) {
      saveAfterPhoto(*photo);
    }

    // Schedule the next photo 2 s after this one was DUE (not after it
    // finished), so the timing does not slowly drift. If saving took so long
    // that we are already late, restart the schedule from now.
    nextPhotoMs += PHOTO_INTERVAL_MS;
    if ((long)(millis() - nextPhotoMs) >= 0) {
      Serial.println("[CAM] Running late (slow SD write?) - restarting the 2 s schedule from now.");
      nextPhotoMs = millis() + PHOTO_INTERVAL_MS;
    }
  }
}

// =============================================================================
//                        TRIGGER INPUTS (Arduino loop)
// =============================================================================

// Watches the BOOT button. Sends ONE trigger each time it is pressed down.
void checkBootButton() {
  // "static" variables keep their values between calls to this function
  static int lastReading = HIGH;          // HIGH = not pressed (internal pull-up)
  static int stableState = HIGH;
  static unsigned long lastChangeMs = 0;

  int reading = digitalRead(BOOT_BUTTON_PIN);  // LOW = pressed

  // A mechanical button "bounces" (flickers on/off) for a few ms when pressed.
  // Every time the reading changes we restart a timer...
  if (reading != lastReading) {
    lastReading = reading;
    lastChangeMs = millis();
  }

  // ...and only accept the new state once it has been steady for 50 ms.
  if (millis() - lastChangeMs >= BUTTON_DEBOUNCE_MS && reading != stableState) {
    stableState = reading;
    if (stableState == LOW) {  // it just went from "not pressed" to "pressed"
      Serial.println("\n[BUTTON] BOOT button pressed -> sending trigger to the queue");
      sendTrigger(1.0f, TRIGGER_FROM_BUTTON);
    }
  }
}

// Prints a quick summary (type 's'). These variables belong to the camera task;
// reading them here is fine for a status print.
void printStatus() {
  Serial.println("\n------------------ STATUS ------------------");
  Serial.printf(" Uptime         : %lu ms\n", millis());
  Serial.printf(" Session folder : %s\n", sessionFolder.c_str());
  Serial.printf(" Photos taken   : %lu (ring buffer holds %d of %d)\n", photosTaken, ringCount, RING_SIZE);
  Serial.printf(" Events so far  : %d%s\n", eventNumber, eventInProgress ? " (one in progress)" : "");
  Serial.printf(" Queue waiting  : %u message(s)\n", (unsigned)uxQueueMessagesWaiting(triggerQueue));
  Serial.printf(" Free PSRAM     : %u KB\n", (unsigned)(ESP.getFreePsram() / 1024));
  Serial.printf(" Free heap      : %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024));
  Serial.println(" Commands       : t = trigger, s = status");
  Serial.println("--------------------------------------------\n");
}

// Reads characters typed in the Serial Monitor.
void checkSerialInput() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 't' || c == 'T') {
      Serial.println("\n[SERIAL] 't' received -> sending trigger to the queue");
      sendTrigger(1.0f, TRIGGER_FROM_SERIAL);
    } else if (c == 's' || c == 'S') {
      printStatus();
    }
    // Anything else (like the Enter key) is ignored
  }
}

// =============================================================================
//                               SETUP + LOOP
// =============================================================================
void setup() {
  Serial.begin(115200);

  // Wait (up to 5 s) for the USB Serial connection, then a bit longer for the
  // Serial Monitor to attach, so the start-up messages are not lost.
  unsigned long startMs = millis();
  while (!Serial && millis() - startMs < 5000) {
    delay(10);
  }
  delay(1500);

  Serial.println();
  Serial.println("==============================================");
  Serial.println(" STAGE 3: ROLLING BUFFER + TRIGGERED EVENTS");
  Serial.println("==============================================");

  // The BOOT button connects GPIO 0 to ground when pressed
  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);

  if (!checkPsram()) {
    haltWithError("PSRAM not found (see [PSRAM] messages above).");
  }
  if (!mountSdCard()) {
    haltWithError("SD card could not be mounted (see [SD] messages above).");
  }
  if (!createSessionFolder()) {
    haltWithError("Could not create the session folder / events.csv on the SD card.");
  }

  esp_err_t err = initCamera();
  if (err != ESP_OK) {
    haltWithError("esp_camera_init() failed with error 0x" + String((unsigned int)err, HEX) +
                  " (" + esp_err_to_name(err) + ")");
  }
  warmUpCamera();

  if (!allocateRingBuffer()) {
    haltWithError("Not enough PSRAM for the ring buffer.");
  }

  // Create the queue BEFORE starting the task that reads from it.
  // Each message slot is exactly the size of one TriggerMessage.
  Serial.println("[QUEUE] Step 6: Creating the trigger queue...");
  triggerQueue = xQueueCreate(TRIGGER_QUEUE_LENGTH, sizeof(TriggerMessage));
  if (triggerQueue == NULL) {
    haltWithError("xQueueCreate() failed - not enough memory for the trigger queue.");
  }

  // Start the camera task:
  //   cameraTask   = the function to run
  //   8192         = stack size in bytes (SD + Strings need a fair amount)
  //   priority 1   = same priority as loop()
  //   core 0       = loop() runs on core 1, so the camera/SD work runs on the
  //                  other core and never slows down button/Serial (or EEG) code
  Serial.println("[TASK] Step 7: Starting the camera task on core 0...");
  BaseType_t created = xTaskCreatePinnedToCore(cameraTask, "cameraTask", 8192, NULL, 1, NULL, 0);
  if (created != pdPASS) {
    haltWithError("xTaskCreatePinnedToCore() failed - could not start the camera task.");
  }

  Serial.println();
  Serial.println("==============================================");
  Serial.printf(" READY. Taking a photo every %lu s.\n", PHOTO_INTERVAL_MS / 1000);
  Serial.printf(" Saving events to %s\n", sessionFolder.c_str());
  Serial.println(" Trigger an event: press BOOT, or type 't'.");
  Serial.println(" Type 's' for a status summary.");
  Serial.println("==============================================");
  Serial.println();
}

void loop() {
  // loop() only watches the trigger inputs. All camera + SD work happens in
  // cameraTask, so a slow SD write never makes us miss a button press.
  checkBootButton();
  checkSerialInput();
  delay(10);  // check about 100 times per second
}
