// =============================================================================
// STAGE 8 - RECORDING MODE
// = Stage 5's recording mode + the live EEG stress detector. What's new in Stage 8:
//   - startEeg() (eeg_stress.cpp) runs after the camera has started: a 60 s
//     baseline, then one stress prediction per second. When the stress
//     probability is high 3 times in a row, the EEG task calls
//     sendTrigger(probability, TRIGGER_FROM_EEG) - the same queue as the BOOT
//     button and 't', so the same 10 s cooldown applies.
//   - The EEG task never touches the SD card. It queues one StressLogEntry
//     per baseline section / prediction, and the camera task (the only SD
//     user) writes them to <session folder>/stress_log.csv after each photo.
//   - Commands are typed as words + Enter (t, s, w, a, b still work, plus
//     selftest, rebaseline, fake, fake_stress on/off, help).
//
// Stage 5's differences from Stage 3 still apply:
//   - WiFi is OFF the whole time (it is never started in this mode)
//   - the camera settings come from /camera_settings.json (see camera.cpp)
//   - type 'w' in the Serial Monitor to switch to BROWSER mode
//
// What this mode does (same as Stage 3):
//   - Takes a JPEG photo every 2 seconds and keeps only the 2 newest photos in
//     a "ring buffer" in PSRAM (older photos are simply overwritten).
//   - When a TRIGGER happens, it saves to the SD card:
//         event_01_a.jpg, event_01_b.jpg  = the 2 photos from BEFORE the trigger
//         event_01_c.jpg, event_01_d.jpg  = the next 2 photos AFTER the trigger
//     and adds one line to events.csv describing the event.
//   - Triggers: press the BOOT button, or type 't' in the Serial Monitor.
//   - After a trigger fires, new triggers are ignored for 10 seconds.
//   - Every start of RECORDING mode makes a new folder: /session_001, /session_002, ...
//
// No SD card? Everything above still runs (photos into the ring buffer,
// triggers, cooldown), but nothing is saved: each event is printed to Serial
// instead, with the trigger time and the size of each photo. The camera task
// looks for a card every 10 s, so inserting one starts the saving by itself
// (in a new session folder). If saving fails later (card taken out), it goes
// back to printing and looking for a card.
//
// How the pieces talk to each other:
//
//   buttonTask + loop()  (core 1)                  cameraTask  (our task, core 0)
//   -----------------------------                  ------------------------------
//   buttonTask watches BOOT, loop() watches        Waits on the trigger queue.
//   Serial. On a trigger they call        ----->   Every 2 s: takes a photo into
//   sendTrigger(), which drops a          QUEUE    the ring buffer. On a trigger:
//   TriggerMessage (timestamp + score)             saves the "before" photos, then
//   into the queue.                                the next 2 "after" photos, then
//                                                  writes a line to events.csv.
//   eegTask (eeg_stress.cpp, core 1) calls        After each photo it also writes
//   sendTrigger() too, and puts its log  ----->   the waiting stress log entries
//   entries in the stress log queue.     QUEUE    to stress_log.csv.
//
// (buttonTask is in stage8_main.cpp. In this mode its "role" is
//  BUTTON_SENDS_TRIGGER, so every BOOT press calls sendTrigger().)
//
// Serial Monitor commands (type the command, then press Enter):
//   t = trigger an event          s = print status         b = BOOT button state
//   w = switch to BROWSER mode    a = switch to BROWSER mode on the board's own WiFi network
//   selftest, rebaseline, fake, fake on, fake off, fake_stress on, fake_stress off (EEG, see eeg_stress.cpp)
//   help = list the commands
// =============================================================================

#include "stage8.h"
#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include <WiFi.h>            // only used to make sure WiFi is OFF
#include <freertos/queue.h>  // FreeRTOS queues (FreeRTOS is the multitasking system on the ESP32)

// ============================== SETTINGS =====================================
const unsigned long PHOTO_INTERVAL_MS   = 2000;   // take a photo every 2 s
const unsigned long TRIGGER_COOLDOWN_MS = 10000;  // ignore new triggers for 10 s after one fires

const int RING_SIZE        = 2;                       // photos kept in memory = "before" photos
const int AFTER_PHOTOS     = 2;                       // photos saved after the trigger
const int PHOTOS_PER_EVENT = RING_SIZE + AFTER_PHOTOS; // = 4 files: a, b, c, d

const int TRIGGER_QUEUE_LENGTH = 10;  // how many trigger messages can wait in the queue

const bool PRINT_EVERY_PHOTO = true;  // set to false to stop the "[PHOTO] ..." line every 2 s

// How long to wait for an event in progress to finish saving before switching to BROWSER mode
const unsigned long STOP_TIMEOUT_MS = 15000;

// With no SD card, the camera task looks for one this often
const unsigned long SD_RETRY_INTERVAL_MS = 10000;

// ============================ TRIGGER QUEUE ==================================
// (TriggerSource and TriggerMessage are in stage8.h, so the EEG code can use them)

QueueHandle_t triggerQueue = NULL;  // created in setupRecordingMode()

// -----------------------------------------------------------------------------
// Put a trigger message into the queue. Safe to call from any task.
//
// The EEG stress detector (eeg_stress.cpp) calls
//     sendTrigger(probability, TRIGGER_FROM_EEG);
// (If you ever call it from an interrupt handler, use xQueueSendFromISR instead.)
// In BROWSER mode the queue doesn't exist, so this just returns false.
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
    case TRIGGER_FROM_BUTTON: return "a button (BOOT or Trigger)";
    case TRIGGER_FROM_SERIAL: return "Serial 't'";
    case TRIGGER_FROM_EEG:    return "EEG stress detector";
    default:                  return "unknown";
  }
}

// The short name written in the "source" column of events.csv
const char *triggerSourceCode(TriggerSource source) {
  return source == TRIGGER_FROM_EEG ? "eeg" : (source == TRIGGER_FROM_BUTTON ? "button" : "serial");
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
// After setupRecordingMode(), these are only changed by the camera task.

// e.g. "/session_007". A fixed-size char array rather than a String: the
// camera task may set it while the 's' status (in loop) prints it, and
// reading a String while another task replaces it could crash.
char sessionFolder[24] = "";
String csvPath;        // e.g. "/session_007/events.csv" (only the camera task uses this)
String stressLogPath;  // e.g. "/session_007/stress_log.csv" (only the camera task uses this)

// Stress log counts (written by the camera task, printed by 's')
volatile uint32_t stressLogLinesSaved = 0;
volatile uint32_t stressLogLinesNotSaved = 0;  // no SD card, or the write failed

int eventNumber = 0;                       // number of the latest event (0 = none yet)
bool eventInProgress = false;              // true while we still need "after" photos
int afterPhotosTaken = 0;                  // "after" photos taken so far for this event
unsigned long eventTriggerMs = 0;          // trigger time of the current event
const char *eventSourceCode = "";          // who triggered it: "button", "serial" or "eeg" (events.csv)
float eventScore = 0.0f;                   // its score: the EEG's probability, 1.00 for button/serial
String eventFileNames[PHOTOS_PER_EVENT];   // names for a, b, c, d (written to events.csv)
bool anyTriggerAccepted = false;           // false until the first event
unsigned long lastAcceptedTriggerMs = 0;   // used for the 10 s cooldown

// For events WITHOUT an SD card (their details are printed instead of saved)
bool eventSavesToSd = false;                         // decided when each event starts
size_t eventPhotoBytes[PHOTOS_PER_EVENT];            // size of photos a, b, c, d (0 = no photo)
unsigned long eventPhotoNumbers[PHOTOS_PER_EVENT];   // their photo numbers

bool sdSaveFailed = false;          // a file could not be saved during this event (card taken out?)
unsigned long lastSdAttemptMs = 0;  // when the camera task last looked for a card

// ============================ SWITCHING TO BROWSER MODE ======================
// loop() sets stopRequested. The camera task finishes any event in progress,
// then stops and sets cameraTaskStopped. Only then is it safe to restart,
// because nothing is writing to the SD card any more.
// ("volatile" because one task writes these and another task reads them.)
volatile bool stopRequested = false;
volatile bool cameraTaskStopped = false;

CameraSettings recordingSettings;     // the camera settings this session uses
bool settingsFromFile = false;        // true if they came from /camera_settings.json

// =============================================================================
//                              SD CARD HELPERS
// =============================================================================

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
  Serial.println("[SD] Creating a new session folder...");

  int sessionNumber = findHighestSessionNumber() + 1;
  snprintf(sessionFolder, sizeof(sessionFolder), "/session_%03d", sessionNumber);  // %03d = 3 digits, e.g. 007
  csvPath = String(sessionFolder) + "/events.csv";

  if (!SD.mkdir(sessionFolder)) {
    Serial.printf("[SD] ERROR: could not create folder %s\n", sessionFolder);
    return false;
  }
  Serial.printf("[SD] Created folder %s\n", sessionFolder);

  // Header row so the CSV opens nicely in Excel / Python.
  // source = button, serial or eeg; score = the EEG's stress probability (1.00 for button/serial).
  // file_a, file_b = before the trigger; file_c, file_d = after.
  // A button press / 't' that was ignored (cooldown, or an event still busy)
  // gets a row too: event = "ignored", file_a = the reason, no photos
  // (see logIgnoredTrigger).
  String header = "event,trigger_ms,source,score";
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

  // The stress log: one row per baseline section and per live prediction
  stressLogPath = String(sessionFolder) + "/stress_log.csv";
  file = SD.open(stressLogPath, FILE_WRITE);
  if (!file) {
    Serial.printf("[SD] ERROR: could not create %s\n", stressLogPath.c_str());
    return false;
  }
  file.println(STRESS_LOG_HEADER);
  file.close();
  Serial.printf("[SD] Created %s\n", stressLogPath.c_str());
  return true;
}

void stopSavingAfterSdError();  // (further down in this file)

// Camera task, after every photo: writes every waiting stress log entry to
// stress_log.csv in one go (one file open per batch, about 2 entries).
// Without an SD card the entries are thrown away - they were already printed
// to the Serial Monitor by the EEG task.
void writeStressLog() {
  StressLogEntry entry;
  if (!sdCardReady) {
    while (takeStressLogEntry(entry)) {
      stressLogLinesNotSaved = stressLogLinesNotSaved + 1;
    }
    return;
  }
  if (!takeStressLogEntry(entry)) {
    return;  // nothing waiting
  }
  File file = SD.open(stressLogPath, FILE_APPEND);
  char line[320];
  int saved = 0, notSaved = 0;
  do {
    formatStressLogLine(entry, line, sizeof(line));
    if (file && file.println(line) > 0) {
      saved++;
    } else {
      notSaved++;
    }
  } while (takeStressLogEntry(entry));
  if (file) {
    file.close();
  }
  stressLogLinesSaved = stressLogLinesSaved + saved;
  stressLogLinesNotSaved = stressLogLinesNotSaved + notSaved;
  if (notSaved > 0) {
    Serial.printf("[SD] ERROR: could not write %d line(s) to %s\n", notSaved, stressLogPath.c_str());
    sdSaveFailed = true;
    if (!eventInProgress) {
      stopSavingAfterSdError();  // (during an event, the end of the event does this)
    }
  }
}

// Saves a block of JPEG bytes to a file. Returns true on success.
// A failure also sets sdSaveFailed, so the camera task can check the card.
bool saveJpegToSd(const String &path, const uint8_t *data, size_t length) {
  unsigned long startMs = millis();

  File file = SD.open(path, FILE_WRITE);
  if (!file) {
    Serial.printf("[SD] ERROR: could not create %s\n", path.c_str());
    sdSaveFailed = true;
    return false;
  }
  size_t bytesWritten = file.write(data, length);
  file.close();  // close every file right after writing it

  if (bytesWritten != length) {
    Serial.printf("[SD] ERROR: %s - only wrote %u of %u bytes (card full?)\n",
                  path.c_str(), (unsigned)bytesWritten, (unsigned)length);
    sdSaveFailed = true;
    return false;
  }
  Serial.printf("[SD] Saved %s (%u bytes, %lu ms)\n", path.c_str(), (unsigned)length, millis() - startMs);
  return true;
}

// Adds one line for the current event to events.csv, e.g.
//   1,53210,eeg,0.83,event_01_a.jpg,event_01_b.jpg,event_01_c.jpg,event_01_d.jpg
bool appendEventToCsv() {
  String line = String(eventNumber) + "," + String(eventTriggerMs) + "," + eventSourceCode + "," +
                String(eventScore, 2);
  for (int i = 0; i < PHOTOS_PER_EVENT; i++) {
    line += "," + eventFileNames[i];
  }

  File file = SD.open(csvPath, FILE_APPEND);  // FILE_APPEND = add to the end, keep old lines
  if (!file) {
    Serial.printf("[CSV] ERROR: could not open %s\n", csvPath.c_str());
    sdSaveFailed = true;
    return false;
  }
  file.println(line);
  file.close();  // close right after writing
  Serial.printf("[CSV] Added to events.csv: %s\n", line.c_str());
  return true;
}

// A button press (or 't') that handleTrigger() IGNORES still gets a row in
// events.csv, without photos. Why: in a wearable test nobody watches the
// Serial Monitor, and the button is the wearer's "I feel stressed now" mark.
// When the EEG detector fires often, a press can land in its 10 s cooldown;
// without this row that press would be lost. The row looks like
//   ignored,188182,button,1.00,cooldown,none,none,none
// (event = "ignored", file_a = the reason: "cooldown" or "busy" = an event
// was still collecting its photos). Rows are added when they happen, so an
// ignored press can come before the event that blocked it: sort by trigger_ms.
// Ignored EEG triggers are NOT written: stress_log.csv already has every
// prediction. Runs in the camera task (the only SD card user).
void logIgnoredTrigger(const TriggerMessage &msg, const char *reason) {
  if (msg.source == TRIGGER_FROM_EEG || !sdCardReady) {
    return;  // without a card, the Serial line printed by handleTrigger() is all there is
  }
  String line = String("ignored,") + String(msg.timestampMs) + "," + triggerSourceCode(msg.source) + "," +
                String(msg.score, 2) + "," + reason;
  for (int i = 1; i < PHOTOS_PER_EVENT; i++) {
    line += ",none";
  }

  File file = SD.open(csvPath, FILE_APPEND);
  if (!file || file.println(line) == 0) {
    if (file) {
      file.close();
    }
    Serial.printf("[CSV] ERROR: could not add the ignored trigger to %s\n", csvPath.c_str());
    sdSaveFailed = true;  // same handling as writeStressLog()
    if (!eventInProgress) {
      stopSavingAfterSdError();  // (during an event, the end of the event does this)
    }
    return;
  }
  file.close();
  Serial.printf("[CSV] Added to events.csv: %s\n", line.c_str());
}

// =============================================================================
//                           RUNNING WITHOUT AN SD CARD
// =============================================================================

// The one warning printed when there is no card (at start-up, or when a card
// stops working)
void printNoCardWarning() {
  Serial.println("[SD] WARNING: No SD card: photos will NOT be saved, events will only print to Serial.");
  Serial.printf("[SD]   Looking for a card every %lu s: insert one and saving starts by itself.\n",
                SD_RETRY_INTERVAL_MS / 1000);
}

// Camera task, every 10 s while there is no card: tries to mount one. If that
// works, it makes a new session folder, and the next events are saved again.
void lookForSdCard() {
  if (!mountSdCard(true)) {
    return;  // still no card. Say nothing, so the Serial Monitor isn't flooded every 10 s.
  }
  if (!createSessionFolder()) {
    Serial.println("[SD] A card was found, but it can't be used (full or write-protected?). Trying again in 10 s.");
    unmountSdCard();
    return;
  }
  Serial.printf("[SD] SD card found! From now on, events are saved to %s\n", sessionFolder);
  if (SD.exists(CAMERA_SETTINGS_PATH)) {
    Serial.printf("[SD] (The camera keeps the settings it started with. Press RESET to use %s.)\n",
                  CAMERA_SETTINGS_PATH);
  }
}

// Called at the end of an event in which a file couldn't be saved. The card
// was probably taken out (or is full), so stop using it and go back to
// looking for a card every 10 s. A card that comes back gets a NEW session folder.
void stopSavingAfterSdError() {
  Serial.println("[SD] Saving to the SD card failed (card taken out, or full?).");
  printNoCardWarning();
  unmountSdCard();
  lastSdAttemptMs = millis();
}

// Without a card: one line with what events.csv would have held, e.g.
//   [EVENT 01] NOT saved (no SD card). Trigger at 53210 ms | a: photo #25, 24817 bytes | b: ...
void printEventSummary() {
  Serial.printf("[EVENT %02d] NOT saved (no SD card). Trigger at %lu ms from %s (score %.2f)", eventNumber,
                eventTriggerMs, eventSourceCode, eventScore);
  for (int i = 0; i < PHOTOS_PER_EVENT; i++) {
    if (eventPhotoBytes[i] == 0) {
      Serial.printf(" | %c: none", 'a' + i);
    } else {
      Serial.printf(" | %c: photo #%lu, %u bytes", 'a' + i, eventPhotoNumbers[i], (unsigned)eventPhotoBytes[i]);
    }
  }
  Serial.println();
}

// =============================================================================
//                               RING BUFFER
// =============================================================================

// Reserve the memory for every ring slot ONCE at start-up, so we never have to
// allocate/free memory while running (that can fragment memory over time).
bool allocateRingBuffer() {
  Serial.printf("[RING] Reserving %d x %u KB in PSRAM for the photo ring buffer...\n",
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
    logIgnoredTrigger(msg, "busy");  // button / 't' only (see logIgnoredTrigger)
    return;
  }

  // Rule 2: ignore triggers within 10 s of the last accepted trigger
  if (anyTriggerAccepted) {
    long msSinceLast = (long)(msg.timestampMs - lastAcceptedTriggerMs);
    if (msSinceLast < (long)TRIGGER_COOLDOWN_MS) {
      Serial.printf("[TRIGGER] Ignored: cooldown active, %.1f s left.\n",
                    ((long)TRIGGER_COOLDOWN_MS - msSinceLast) / 1000.0);
      logIgnoredTrigger(msg, "cooldown");  // button / 't' only (see logIgnoredTrigger)
      return;
    }
  }

  // ---- Trigger accepted: start a new event ----
  anyTriggerAccepted = true;
  lastAcceptedTriggerMs = msg.timestampMs;
  eventNumber++;
  eventTriggerMs = msg.timestampMs;
  eventSourceCode = triggerSourceCode(msg.source);
  eventScore = msg.score;
  eventInProgress = true;
  afterPhotosTaken = 0;

  // Decide ONCE whether this event is saved, so a card that appears halfway
  // through doesn't leave a half-saved event
  eventSavesToSd = sdCardReady;
  sdSaveFailed = false;

  // Build the 4 file names: event_01_a.jpg ... event_01_d.jpg
  for (int i = 0; i < PHOTOS_PER_EVENT; i++) {
    char name[32];
    snprintf(name, sizeof(name), "event_%02d_%c.jpg", eventNumber, 'a' + i);
    eventFileNames[i] = name;
    eventPhotoBytes[i] = 0;
    eventPhotoNumbers[i] = 0;
  }

  if (eventSavesToSd) {
    Serial.printf("[EVENT %02d] ACCEPTED. Saving %d 'before' photos to %s ...\n",
                  eventNumber, RING_SIZE, sessionFolder);
  } else {
    Serial.printf("[EVENT %02d] ACCEPTED, trigger at %lu ms. No SD card: the photos are NOT saved, "
                  "only their details are printed.\n", eventNumber, msg.timestampMs);
  }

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
    eventPhotoBytes[i] = photo.length;
    eventPhotoNumbers[i] = photo.number;
    Serial.printf("[EVENT %02d] Before photo %d of %d = photo #%lu, %u bytes, taken %ld ms before the trigger\n",
                  eventNumber, i + 1, RING_SIZE, photo.number, (unsigned)photo.length,
                  (long)(msg.timestampMs - photo.takenAtMs));

    if (eventSavesToSd && !saveJpegToSd(String(sessionFolder) + "/" + eventFileNames[i], photo.data, photo.length)) {
      eventFileNames[i] = "failed";  // record the failure in events.csv
    }
  }

  Serial.printf("[EVENT %02d] Waiting for the next %d photos ('after' photos)...\n", eventNumber, AFTER_PHOTOS);
}

// Called by the camera task for each new photo while an event is in progress.
// Saves it as the next "after" file (c, then d). After the last one, writes
// the line to events.csv (or, without a card, prints the summary) and ends
// the event.
void saveAfterPhoto(const Photo &photo) {
  int fileIndex = RING_SIZE + afterPhotosTaken;  // 2 -> 'c', 3 -> 'd'
  eventPhotoBytes[fileIndex] = photo.length;
  eventPhotoNumbers[fileIndex] = photo.number;

  Serial.printf("[EVENT %02d] After photo %d of %d = photo #%lu, %u bytes, taken %ld ms after the trigger\n",
                eventNumber, afterPhotosTaken + 1, AFTER_PHOTOS, photo.number, (unsigned)photo.length,
                (long)(photo.takenAtMs - eventTriggerMs));

  if (eventSavesToSd &&
      !saveJpegToSd(String(sessionFolder) + "/" + eventFileNames[fileIndex], photo.data, photo.length)) {
    eventFileNames[fileIndex] = "failed";
  }
  afterPhotosTaken++;

  if (afterPhotosTaken >= AFTER_PHOTOS) {
    if (eventSavesToSd) {
      appendEventToCsv();
    } else {
      printEventSummary();
    }
    eventInProgress = false;

    // A file couldn't be saved: the card was probably taken out
    if (eventSavesToSd && sdSaveFailed) {
      stopSavingAfterSdError();
    }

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
// camera and the SD card after setupRecordingMode() finishes. (The SD library
// is not safe to use from two tasks at once, so keep it that way when you add
// EEG code.)
// -----------------------------------------------------------------------------
void cameraTask(void *parameter) {
  Serial.println("[TASK] Camera task started.");
  unsigned long nextPhotoMs = millis();  // take the first photo right away

  while (true) {
    // Switching to BROWSER mode? Stop here - but never in the middle of an
    // event, so all 4 photos and the events.csv line get saved first.
    if (stopRequested && !eventInProgress) {
      writeStressLog();  // save the last stress log lines first
      Serial.println("[TASK] Camera task stopped. Nothing is writing to the SD card now.");
      cameraTaskStopped = true;
      vTaskDelete(NULL);  // NULL = delete THIS task. Nothing after this line runs.
    }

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

    // Stage 8: save the stress log lines the EEG task queued since the last photo
    writeStressLog();

    // Schedule the next photo 2 s after this one was DUE (not after it
    // finished), so the timing does not slowly drift. If saving took so long
    // that we are already late, restart the schedule from now.
    nextPhotoMs += PHOTO_INTERVAL_MS;
    if ((long)(millis() - nextPhotoMs) >= 0) {
      Serial.println("[CAM] Running late (slow SD write?) - restarting the 2 s schedule from now.");
      nextPhotoMs = millis() + PHOTO_INTERVAL_MS;
    }

    // No SD card? Look for one every 10 s. This happens right after a photo,
    // so there are almost 2 s free before the next one, and never during an
    // event. With no card, one look takes about 1 s. A trigger that arrives
    // meanwhile waits in the queue with its time already stamped, and the
    // "before" photos are already in the ring buffer, so nothing is lost.
    if (!sdCardReady && !eventInProgress && millis() - lastSdAttemptMs >= SD_RETRY_INTERVAL_MS) {
      lookForSdCard();
      lastSdAttemptMs = millis();
    }
  }
}

// =============================================================================
//                        TRIGGER INPUTS (Arduino loop)
// =============================================================================

// (The BOOT button is watched by buttonTask in stage8_main.cpp, which calls
//  sendTrigger() itself on every press while in this mode.)

// Prints a quick summary (type 's'). These variables belong to the camera task;
// reading them here is fine for a status print.
void printStatus() {
  Serial.println("\n------------------ STATUS ------------------");
  printBootInfo();
  Serial.println(" Mode           : RECORDING (WiFi OFF)");
  Serial.printf(" Uptime         : %lu ms\n", millis());
  if (sdCardReady) {
    Serial.printf(" Session folder : %s\n", sessionFolder);
  } else {
    Serial.printf(" SD card        : NONE - events are only printed, NOT saved (looking every %lu s)\n",
                  SD_RETRY_INTERVAL_MS / 1000);
  }
  Serial.printf(" Camera         : %s, %s\n", cameraSensorName(),
                settingsFromFile ? "settings from /camera_settings.json" : "default settings");
  Serial.printf(" Photos taken   : %lu (ring buffer holds %d of %d)\n", photosTaken, ringCount, RING_SIZE);
  Serial.printf(" Events so far  : %d%s\n", eventNumber, eventInProgress ? " (one in progress)" : "");
  Serial.printf(" Queue waiting  : %u message(s)\n", (unsigned)uxQueueMessagesWaiting(triggerQueue));
  Serial.printf(" Free PSRAM     : %u KB\n", (unsigned)(ESP.getFreePsram() / 1024));
  Serial.printf(" Free heap      : %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024));
  Serial.printf(" Stress log     : %lu line(s) saved to stress_log.csv, %lu not saved (no card / error)\n",
                (unsigned long)stressLogLinesSaved, (unsigned long)stressLogLinesNotSaved);
  printEegStatus();
  Serial.println(" Commands (+ Enter): t = trigger, s = status, w = switch to BROWSER mode,");
  Serial.println("                  a = BROWSER mode on the board's own WiFi, b = BOOT button state,");
  Serial.println("                  help = all commands (EEG: selftest, rebaseline, fake, fake_stress on/off)");
  Serial.println("--------------------------------------------\n");
}

void printRecordingHelp() {
  Serial.println("\n------------------ COMMANDS ------------------");
  Serial.println(" Type a command and press Enter:");
  Serial.println("   t                trigger a camera event (like the BOOT button)");
  Serial.println("   s                status");
  Serial.println("   w                switch to BROWSER mode (WiFi file browser)");
  Serial.println("   a                switch to BROWSER mode on the board's own WiFi network");
  Serial.println("   b                BOOT button state");
  printEegHelp();
  Serial.println("----------------------------------------------\n");
}

// Stops the camera task safely, then restarts in BROWSER mode.
//   forceAccessPoint = false ('w'): BROWSER mode tries the home WiFi first
//   forceAccessPoint = true  ('a'): BROWSER mode goes straight to the board's own network
void switchToBrowserMode(bool forceAccessPoint) {
  if (forceAccessPoint) {
    Serial.println("\n[MODE] 'a' received: switching to BROWSER mode on the board's own WiFi network.");
  } else {
    Serial.println("\n[MODE] 'w' received: switching to BROWSER mode.");
  }
  setForceAccessPoint(forceAccessPoint);  // remembered across the restart

  setButtonRole(BUTTON_NO_ACTION);  // no new triggers from BOOT while we stop
  stopEeg();                        // ... and none from the EEG (no more stress log lines either)
  if (eventInProgress) {
    Serial.printf("[MODE] Waiting for event %02d to finish saving first...\n", eventNumber);
  }
  stopRequested = true;
  unsigned long startMs = millis();
  while (!cameraTaskStopped && millis() - startMs < STOP_TIMEOUT_MS) {
    delay(50);
  }

  if (cameraTaskStopped) {
    SD.end();  // every file is closed already; this un-mounts the card cleanly
  } else {
    Serial.println("[MODE] WARNING: the camera task did not stop in time - restarting anyway.");
  }
  saveModeAndRestart(MODE_BROWSER);  // never returns
}

// Runs one command typed in the Serial Monitor (already trimmed + lower case)
void runRecordingCommand(const String &command) {
  if (command == "t") {
    Serial.println("\n[SERIAL] 't' received -> sending trigger to the queue");
    sendTrigger(1.0f, TRIGGER_FROM_SERIAL);
  } else if (command == "s") {
    printStatus();
  } else if (command == "w") {
    switchToBrowserMode(false);  // try the home WiFi first
  } else if (command == "a") {
    switchToBrowserMode(true);   // go straight to the board's own WiFi network
  } else if (command == "b") {
    printBootButtonState();
  } else if (command == "help" || command == "h") {
    printRecordingHelp();
  } else if (!handleEegCommand(command)) {
    Serial.printf("[SERIAL] Unknown command \"%s\". Type help and press Enter.\n", command.c_str());
  }
}

// Collects the characters typed in the Serial Monitor. Stage 8 has commands
// longer than one letter ("selftest"), so a command runs when Enter arrives.
char commandText[40];
int commandLength = 0;

void handleRecordingSerialInput() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (commandLength > 0) {
        commandText[commandLength] = '\0';
        commandLength = 0;
        String command(commandText);
        command.trim();
        command.toLowerCase();
        if (command.length() > 0) {
          runRecordingCommand(command);
        }
      }
    } else if (commandLength < (int)sizeof(commandText) - 1) {
      commandText[commandLength++] = c;
    }
  }
}

// =============================================================================
//                         SETUP + LOOP FOR THIS MODE
//              (called by setup() and loop() in stage8_main.cpp)
// =============================================================================
void setupRecordingMode() {
  Serial.println();
  Serial.println("--------------- RECORDING MODE ---------------");

  // WiFi must stay OFF in this mode: the radio adds noise to the EEG signals.
  // It is never started in RECORDING mode. This line just makes that certain.
  WiFi.mode(WIFI_OFF);
  Serial.printf("[WIFI] WiFi is OFF (WiFi.getMode() = %d, 0 means off).\n", (int)WiFi.getMode());

  // SD card. If there is none (or it can't be used), keep going without it:
  // the camera task looks for a card every 10 s.
  if (mountSdCard() && !createSessionFolder()) {
    Serial.println("[SD] The card mounted, but a session folder could not be made (card full or write-protected?).");
    unmountSdCard();
  }
  if (!sdCardReady) {
    printNoCardWarning();
    Serial.println("[SD]   (If a card IS inserted: is it FAT32, and pushed all the way in?)");
  }
  lastSdAttemptMs = millis();

  // Camera settings: from /camera_settings.json if it exists, otherwise the
  // defaults (also the defaults when there is no SD card)
  recordingSettings = defaultCameraSettings();
  settingsFromFile = loadCameraSettings(recordingSettings);
  if (!initCamera(recordingSettings)) {
    haltWithError("The camera did not start (see [CAM] messages above).");
  }

  // Set up the BOOT button pin again now that the camera and SD card are
  // running, and print its level, in case starting them changed the pin.
  recheckBootButtonPin("After the camera + SD card started");

  if (!allocateRingBuffer()) {
    haltWithError("Not enough PSRAM for the ring buffer.");
  }

  // Create the queue BEFORE starting the task that reads from it.
  // Each message slot is exactly the size of one TriggerMessage.
  Serial.println("[QUEUE] Creating the trigger queue...");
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
  Serial.println("[TASK] Starting the camera task on core 0...");
  BaseType_t created = xTaskCreatePinnedToCore(cameraTask, "cameraTask", 8192, NULL, 1, NULL, 0);
  if (created != pdPASS) {
    haltWithError("xTaskCreatePinnedToCore() failed - could not start the camera task.");
  }

  // The queue and the camera task exist now, so a BOOT press may send triggers
  setButtonRole(BUTTON_SENDS_TRIGGER);

  Serial.println();
  Serial.println("==============================================");
  Serial.printf(" RECORDING. Taking a photo every %lu s. WiFi is OFF.\n", PHOTO_INTERVAL_MS / 1000);
  if (sdCardReady) {
    Serial.printf(" Saving events + stress_log.csv to %s\n", sessionFolder);
  } else {
    Serial.println(" NO SD CARD: events and stress predictions are only printed here, NOT saved.");
  }
  Serial.println(" Trigger an event: press BOOT, or type t + Enter.");
  Serial.println(" The EEG stress detector triggers it too (after its 60 s baseline).");
  Serial.println(" Type s + Enter for a status summary, help + Enter for all commands.");
  Serial.println(" Type w + Enter to switch to BROWSER mode (WiFi file browser), or a + Enter");
  Serial.println(" to switch and use the board's own WiFi network (no home WiFi needed).");
  Serial.println("==============================================");
  Serial.println();

  // Stage 8: the EEG starts AFTER the camera, so the baseline isn't disturbed
  // by the camera starting up. (eeg_stress.cpp)
  startEeg();
}

void loopRecordingMode() {
  // loop() only watches the Serial Monitor. The BOOT button is watched by
  // buttonTask, and all camera + SD work happens in cameraTask, so a slow SD
  // write never makes us miss a button press.
  handleRecordingSerialInput();
  delay(10);  // check about 100 times per second
}
