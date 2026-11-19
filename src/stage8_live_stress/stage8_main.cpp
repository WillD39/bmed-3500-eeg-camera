// =============================================================================
// STAGE 8 - LIVE STRESS CAMERA: STAGE 5 + LIVE EEG STRESS DETECTION
// Seeed XIAO ESP32S3 Sense + camera + microSD expansion board + two EEG amp boards
//
// Stage 8 is Stage 5 (same two modes, same camera code) with the EEG stress
// detector added to RECORDING mode:
//
//   RECORDING mode (default)  = Stage 5: a photo every 2 s into a ring buffer,
//                               triggered events saved to the SD card.
//                               WiFi is completely OFF, so the radio adds no
//                               noise to the EEG signals.
//                               PLUS: the EEG is sampled (Fp1 = A0, Fp2 = A1,
//                               250/s, like Stage 7), a 60 s baseline is
//                               recorded, then the stress model predicts once
//                               per second, and 3 high predictions in a row
//                               trigger the camera (eeg_stress.cpp).
//   BROWSER mode              = Stage 4: WiFi file browser for the SD card,
//                               plus a "Camera settings" page for tuning the
//                               camera. The photo ring buffer and the EEG are stopped.
//
// Because only one mode runs, the SD card is never used by two tasks at once.
// (In RECORDING mode only the camera task uses it; the EEG task hands its log
// lines to the camera task through a queue.)
//
// No SD card? Both modes keep running. RECORDING mode prints the events
// instead of saving them and looks for a card every 10 s. BROWSER mode shows
// "No SD card inserted" instead of the files.
//
// At power-up the board goes straight into RECORDING mode - nothing to press.
//
// How to switch:
//   RECORDING -> BROWSER:  type 'w' in the Serial Monitor (tries the home WiFi
//                          first), or 'a' (goes straight to the board's own
//                          WiFi network, "EEGCam").
//   BROWSER -> RECORDING:  press "Return to recording mode" on the web page,
//                          or type 'r' in the Serial Monitor.
// The chosen mode is saved in NVS (a small storage area in flash memory that
// survives a restart), then the board restarts into that mode.
//
// Every start prints a banner with a boot counter (also kept in NVS) and the
// reason for the start, so you can tell the board really restarted.
//
// Serial Monitor command in every mode:   b = show the BOOT button (GPIO 0) right now
// (In RECORDING mode, type a command and press Enter. "help" lists them all.)
//
// This file: setup() + loop(), the start-up banner, choosing the mode, the BOOT
// button, the SD card. See stage8.h for what the other files do.
//
// To build and upload this stage, pick its environment in the PlatformIO bar
// at the bottom of VS Code (or: pio run -e live_stress -t upload). In platformio.ini:
//     [env:live_stress]   build_src_filter = +<stage8_live_stress/> +<camera_common/>
// =============================================================================

#include "stage8.h"
#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include <Preferences.h>  // NVS: small key/value storage in flash memory that survives restarts

// ============================== SETTINGS =====================================
const unsigned long BUTTON_DEBOUNCE_MS = 50;    // ignore button "bounce" shorter than this
const unsigned long BUTTON_POLL_MS     = 5;     // the button task reads GPIO 0 this often

// true  = a fresh power-up (or the RESET button, or a new upload) always starts
//         in RECORDING mode, even if BROWSER mode was selected before. BROWSER
//         mode then only lasts until the board is switched off, so WiFi can
//         never come on by surprise when the board is next to the EEG electrodes.
// false = the board stays in the last selected mode, even after power-off.
const bool POWER_UP_ALWAYS_RECORDS = true;

const char *NVS_NAMESPACE  = "stage8";  // NVS "folder" for this program (max 15 characters)
const char *NVS_MODE_KEY   = "mode";    // the NVS entry that holds the mode
const char *NVS_BOOTS_KEY  = "boots";   // the NVS entry that counts start-ups
const char *NVS_FORCE_AP_KEY = "forceap";  // set by 'a' in RECORDING mode: skip the home WiFi once

RunMode currentMode = MODE_RECORDING;  // decided once, in setup()
uint32_t bootNumber = 0;               // this start-up's number (1, 2, 3, ...)
esp_reset_reason_t resetReason;        // why the board started this time

// =============================================================================
//                         SHARED HELPER FUNCTIONS
//                (used by both modes - declared in stage8.h)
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

// Turns a number of bytes into easy-to-read text, e.g. 24817 -> "24.2 KB"
String formatSize(uint64_t bytes) {
  if (bytes < 1024) {
    return String((unsigned)bytes) + " B";
  } else if (bytes < 1024ULL * 1024) {
    return String(bytes / 1024.0, 1) + " KB";
  } else if (bytes < 1024ULL * 1024 * 1024) {
    return String(bytes / (1024.0 * 1024), 1) + " MB";
  }
  return String(bytes / (1024.0 * 1024 * 1024), 1) + " GB";
}

const char *modeName(RunMode mode) {
  return (mode == MODE_BROWSER) ? "BROWSER" : "RECORDING";
}

// =============================================================================
//                                 SD CARD
// =============================================================================
// Stage 8 keeps running without an SD card. sdCardReady says whether one is
// mounted right now. Only one task uses the card at a time (the camera task in
// RECORDING mode, loop() in BROWSER mode), and only that task changes this flag.
// ("volatile" because other code, like the 's' status, reads it.)
volatile bool sdCardReady = false;

// Starts SPI and tries ONCE to mount the SD card. Returns true if it worked.
// It prints nothing when there is no card: each mode prints what a missing
// card means for it. With no card inserted, this takes about 1 second.
//   quiet = true: don't print "Mounting SD card..." (for the retries every 10 s)
bool mountSdCard(bool quiet) {
  if (!quiet) {
    Serial.println("[SD] Mounting SD card...");
  }
  SPI.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);  // (does nothing if SPI is already running)

  if (!SD.begin(SD_CS_PIN, SPI, SD_SPI_FREQUENCY)) {
    sdCardReady = false;  // no card, or a card that isn't FAT32
    return false;
  }
  if (SD.cardType() == CARD_NONE) {
    SD.end();  // without this, the next SD.begin() would say "OK" without really trying again
    sdCardReady = false;
    return false;
  }
  Serial.printf("[SD] OK: card mounted, %llu MB\n", SD.cardSize() / (1024ULL * 1024ULL));
  sdCardReady = true;
  return true;
}

// Stops using the card (for example after it was taken out). The next
// mountSdCard() starts from scratch.
void unmountSdCard() {
  sdCardReady = false;
  SD.end();
}

// =============================================================================
//                     START-UP BANNER + BOOT COUNTER
// =============================================================================
// The code can't see the RESET button itself (pressing it restarts the chip
// before any code runs). Instead, every start-up adds 1 to a counter saved in
// NVS and prints it, with the reason the chip gives for starting. If the boot
// number went up, the board really restarted.

// Adds 1 to the boot counter in NVS and returns the new number.
uint32_t countThisBoot() {
  Preferences prefs;
  prefs.begin(NVS_NAMESPACE, false);  // false = read and write
  uint32_t boots = prefs.getUInt(NVS_BOOTS_KEY, 0) + 1;
  prefs.putUInt(NVS_BOOTS_KEY, boots);
  prefs.end();
  return boots;
}

// esp_reset_reason() says why the chip started, as a number. This turns it into words.
const char *resetReasonText(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:   return "POWERON = power-up, or the RESET button";
    case ESP_RST_SW:        return "SW = software restart (ESP.restart), e.g. a mode switch";
    case ESP_RST_USB:       return "USB = reset over USB, e.g. after an upload";
    case ESP_RST_PANIC:     return "PANIC = the program crashed";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:       return "WDT = a watchdog restarted the board (the program got stuck)";
    case ESP_RST_BROWNOUT:  return "BROWNOUT = the supply voltage dropped too low";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP = woke up from deep sleep";
    case ESP_RST_EXT:       return "EXT = external reset pin";
    default:                return "OTHER";
  }
}

// One line: the boot number and the reset reason. Also used by the 's' and 'i' commands.
void printBootInfo() {
  Serial.printf(" Boot #%lu, reset reason %d (%s)\n",
                (unsigned long)bootNumber, (int)resetReason, resetReasonText(resetReason));
}

void printStartupBanner() {
  Serial.println();
  Serial.println();
  Serial.println("==================================================");
  Serial.printf("=====    BOARD STARTED (boot #%lu)    =====\n", (unsigned long)bootNumber);
  Serial.println("==================================================");
  printBootInfo();
  Serial.println(" Program: STAGE 8 - CAMERA RECORDING + LIVE EEG STRESS DETECTION");
  Serial.printf(" Uptime when this was printed: %lu ms\n", millis());
  Serial.println("==================================================");
}

// =============================================================================
//                               BOOT BUTTON
// =============================================================================
// The BOOT button connects GPIO 0 to ground (0 V) while it is pressed. With the
// chip's internal pull-up resistor turned on (INPUT_PULLUP), digitalRead(0) is:
//     1 (HIGH) = not pressed        0 (LOW) = pressed        ("active LOW")
//
// A small background task (buttonTask) reads the button every 5 ms, all the
// time and in every mode - even while loop() is busy (connecting to WiFi,
// taking a test photo, ...). For every press it prints, for example:
//     [BUTTON] B pressed (count 3) -> sending trigger to the queue
//     [BUTTON] B released (held 180 ms)
// and then does what buttonRole says: in RECORDING mode a press sends a
// trigger; at any other time it is only printed.
//
// Why there is NO LED blink: GPIO 21 drives BOTH the orange user LED and the
// SD card's chip-select (CS) line - it's one wire. The LED lights when CS is
// LOW, and CS LOW tells the SD card "listen to me". In RECORDING mode the
// camera task writes to the card on the other CPU core at any moment, so a
// blink could land in the middle of a write and corrupt that file (or the
// card's file system). So GPIO 21 is left to the SD card, and all button
// feedback goes to the Serial Monitor. (The red LED is the battery-charge LED:
// the charger chip controls it, not our code.)
//
// THE TRIGGER BUTTON (D4): Ty's central board has its own push button
// ("Trigger", SW3) between D4 and GND, with a 10 kOhm pull-up resistor. The
// same task watches it the same way, and a press does the same as BOOT (a
// trigger in RECORDING mode; "button" in events.csv):
//     [BUTTON] Trigger pressed (count 1) -> sending trigger to the queue
// The chip's own pull-up is turned on too, so D4 stays HIGH (= not pressed)
// when the XIAO is not plugged into the central board.

volatile ButtonRole buttonRole = BUTTON_NO_ACTION;
volatile uint32_t buttonPressCount = 0;         // presses since this start-up
volatile bool buttonIsDown = false;             // true while BOOT is held (after debouncing)
volatile unsigned long buttonPressedAtMs = 0;   // when the current/last press started

// ("volatile" because the button task writes these and other code reads them.)

void setButtonRole(ButtonRole role) {
  buttonRole = role;
}

// Called by the button task once a press has been steady for 50 ms.
void onBootButtonPressed(unsigned long pressedAtMs) {
  buttonPressCount = buttonPressCount + 1;  // (only this task changes it)
  buttonIsDown = true;
  buttonPressedAtMs = pressedAtMs;
  unsigned long count = buttonPressCount;

  ButtonRole role = buttonRole;  // read it once, in case it changes while we work
  if (role == BUTTON_SENDS_TRIGGER) {
    Serial.printf("[BUTTON] B pressed (count %lu) -> sending trigger to the queue\n", count);
    sendTrigger(1.0f, TRIGGER_FROM_BUTTON);  // safe to call from any task
  } else {
    Serial.printf("[BUTTON] B pressed (count %lu) (no action right now)\n", count);
  }
}

// Called by the button task once a release has been steady for 50 ms.
void onBootButtonReleased(unsigned long releasedAtMs) {
  if (buttonIsDown) {
    Serial.printf("[BUTTON] B released (held %lu ms)\n", releasedAtMs - buttonPressedAtMs);
  } else {
    // GPIO 0 was already LOW when the task started, so we never saw the press
    Serial.println("[BUTTON] B released (it was already pressed when the board started)");
  }
  buttonIsDown = false;
}

// ---- The Trigger button (D4): the same as BOOT, with its own counters ----
volatile uint32_t triggerPressCount = 0;        // Trigger-button presses since this start-up
volatile bool triggerIsDown = false;            // true while the Trigger button is held (after debouncing)
volatile unsigned long triggerPressedAtMs = 0;  // when the current/last Trigger press started

// Called by the button task once a Trigger press has been steady for 50 ms.
void onTriggerButtonPressed(unsigned long pressedAtMs) {
  triggerPressCount = triggerPressCount + 1;  // (only this task changes it)
  triggerIsDown = true;
  triggerPressedAtMs = pressedAtMs;
  unsigned long count = triggerPressCount;

  ButtonRole role = buttonRole;  // read it once, in case it changes while we work
  if (role == BUTTON_SENDS_TRIGGER) {
    Serial.printf("[BUTTON] Trigger pressed (count %lu) -> sending trigger to the queue\n", count);
    sendTrigger(1.0f, TRIGGER_FROM_BUTTON);  // safe to call from any task
  } else {
    Serial.printf("[BUTTON] Trigger pressed (count %lu) (no action right now)\n", count);
  }
}

// Called by the button task once a Trigger release has been steady for 50 ms.
void onTriggerButtonReleased(unsigned long releasedAtMs) {
  if (triggerIsDown) {
    Serial.printf("[BUTTON] Trigger released (held %lu ms)\n", releasedAtMs - triggerPressedAtMs);
  } else {
    // D4 was already LOW when the task started (held, or nothing pulled it up yet)
    Serial.println("[BUTTON] Trigger released (D4 was already LOW when the board started)");
  }
  triggerIsDown = false;
}

// THE BUTTON TASK: runs forever, reading GPIO 0 (BOOT) and D4 (Trigger) every 5 ms.
void buttonTask(void *parameter) {
  // Start from the level the pin has NOW. That way a button that is already
  // held down (or a pin stuck LOW) does not count as a press.
  int lastReading = digitalRead(BOOT_BUTTON_PIN);
  int stableLevel = lastReading;
  unsigned long lastChangeMs = millis();
  // The same three numbers for the Trigger button
  int triggerLastReading = digitalRead(TRIGGER_BUTTON_PIN);
  int triggerStableLevel = triggerLastReading;
  unsigned long triggerLastChangeMs = millis();

  while (true) {
    int reading = digitalRead(BOOT_BUTTON_PIN);  // LOW = pressed

    // A mechanical button "bounces" (flickers on/off) for a few ms when
    // pressed. Every time the raw reading changes we restart a timer...
    if (reading != lastReading) {
      lastReading = reading;
      lastChangeMs = millis();
    }

    // ...and only accept the new level once it has been steady for 50 ms.
    if (reading != stableLevel && millis() - lastChangeMs >= BUTTON_DEBOUNCE_MS) {
      stableLevel = reading;
      if (stableLevel == LOW) {
        onBootButtonPressed(lastChangeMs);   // lastChangeMs = when the press really began
      } else {
        onBootButtonReleased(lastChangeMs);
      }
    }

    // The Trigger button (D4): exactly the same steps
    int triggerReading = digitalRead(TRIGGER_BUTTON_PIN);  // LOW = pressed
    if (triggerReading != triggerLastReading) {
      triggerLastReading = triggerReading;
      triggerLastChangeMs = millis();
    }
    if (triggerReading != triggerStableLevel && millis() - triggerLastChangeMs >= BUTTON_DEBOUNCE_MS) {
      triggerStableLevel = triggerReading;
      if (triggerStableLevel == LOW) {
        onTriggerButtonPressed(triggerLastChangeMs);
      } else {
        onTriggerButtonReleased(triggerLastChangeMs);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));  // sleep 5 ms, letting other tasks run
  }
}

// Sets up GPIO 0 (BOOT) and D4 (Trigger) and starts the button task. Called
// first thing in setup(), so presses are noticed from the very start.
void startButtonTask() {
  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  pinMode(TRIGGER_BUTTON_PIN, INPUT_PULLUP);  // HIGH when nothing is connected (no false presses)
  delay(5);  // give the pull-up resistor a moment to pull the pin HIGH

  //   buttonTask = the function to run
  //   4096       = stack size in bytes (enough for Serial.printf)
  //   priority 2 = higher than loop() (1), so the button is read even while loop() is busy
  //   core 1     = the same core as loop(); the camera task (RECORDING mode) uses core 0
  xTaskCreatePinnedToCore(buttonTask, "buttonTask", 4096, NULL, 2, NULL, 1);
}

// Sets up GPIO 0 again and prints its level. Called at start-up, and again
// after the camera and SD card have started, in case starting one of them
// changed the pin. 'when' is just a label for the printout.
void recheckBootButtonPin(const char *when) {
  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  delay(5);
  int level = digitalRead(BOOT_BUTTON_PIN);
  Serial.printf("[BUTTON] %s: digitalRead(0) = %d (%s)\n", when, level,
                level == HIGH ? "HIGH = not pressed - correct" : "LOW = pressed");
  if (level == LOW && !buttonIsDown) {
    Serial.println("[BUTTON] WARNING: GPIO 0 reads LOW. If you are not holding BOOT right now,");
    Serial.println("         something is pulling the pin low and the button will not work.");
  }
  // The same for the Trigger button on D4
  pinMode(TRIGGER_BUTTON_PIN, INPUT_PULLUP);
  delay(5);
  int trigger = digitalRead(TRIGGER_BUTTON_PIN);
  Serial.printf("[BUTTON] %s: Trigger button (D4) = %d (%s)\n", when, trigger,
                trigger == HIGH ? "HIGH = not pressed - correct"
                                : "LOW = pressed, or nothing pulls it up (check the amp switch and wiring)");
}

// The 'b' command: prints what GPIO 0 (BOOT) and D4 (Trigger) read right now.
// Hold a button and type b to check that the board sees the press.
void printBootButtonState() {
  int level = digitalRead(BOOT_BUTTON_PIN);
  Serial.printf("[BUTTON] GPIO 0 right now: digitalRead(0) = %d = %s. Presses so far: %lu\n", level,
                level == HIGH ? "HIGH = not pressed" : "LOW = pressed", (unsigned long)buttonPressCount);
  if (buttonIsDown) {
    Serial.printf("[BUTTON] B has been held for %lu ms.\n", millis() - buttonPressedAtMs);
  }
  int trigger = digitalRead(TRIGGER_BUTTON_PIN);
  Serial.printf("[BUTTON] Trigger button (D4) right now: %d = %s. Presses so far: %lu\n", trigger,
                trigger == HIGH ? "HIGH = not pressed" : "LOW = pressed (or check the amp switch and wiring)",
                (unsigned long)triggerPressCount);
}

// =============================================================================
//                         MODES (stored in NVS)
// =============================================================================

// Reads the saved mode from NVS. RECORDING if nothing has been saved yet.
RunMode loadSavedMode() {
  Preferences prefs;
  prefs.begin(NVS_NAMESPACE, true);  // true = read-only
  uint8_t saved = prefs.getUChar(NVS_MODE_KEY, MODE_RECORDING);
  prefs.end();
  return (saved == MODE_BROWSER) ? MODE_BROWSER : MODE_RECORDING;
}

void saveMode(RunMode mode) {
  Preferences prefs;
  prefs.begin(NVS_NAMESPACE, false);  // false = read and write
  prefs.putUChar(NVS_MODE_KEY, mode);
  prefs.end();
}

// The 'a' command in RECORDING mode restarts into BROWSER mode, which should
// then skip the home WiFi and go straight to the board's own network. The
// restart wipes normal memory, so this "skip the home WiFi" note is kept in NVS.
void setForceAccessPoint(bool force) {
  Preferences prefs;
  prefs.begin(NVS_NAMESPACE, false);
  prefs.putBool(NVS_FORCE_AP_KEY, force);
  prefs.end();
}

// Returns the note above and clears it, so it only works for one start-up.
bool takeForceAccessPoint() {
  Preferences prefs;
  prefs.begin(NVS_NAMESPACE, false);
  bool force = prefs.getBool(NVS_FORCE_AP_KEY, false);
  if (force) {
    prefs.putBool(NVS_FORCE_AP_KEY, false);
  }
  prefs.end();
  return force;
}

// Saves the new mode, then restarts the board, which then starts in that mode.
// The caller must make sure nothing is writing to the SD card at this moment.
void saveModeAndRestart(RunMode newMode) {
  saveMode(newMode);
  Serial.printf("\n[MODE] Saved %s mode. Restarting now...\n\n", modeName(newMode));
  Serial.flush();  // wait until the message has actually been sent
  delay(300);
  ESP.restart();   // never returns
}

// =============================================================================
//                               SETUP + LOOP
// =============================================================================
void setup() {
  // A bigger output buffer, so the EEG task's messages rarely have to wait for
  // the laptop. (Set it BEFORE Serial.begin.)
  Serial.setTxBufferSize(4096);
  Serial.begin(115200);
  startButtonTask();  // watch the BOOT button from the very start

  // Remember this start-up (the counter is printed in the banner below)
  bootNumber = countThisBoot();
  resetReason = esp_reset_reason();

  // Wait (up to 5 s) for the USB Serial connection, then a bit longer for the
  // Serial Monitor to attach, so the start-up messages are not lost. (If you
  // miss them anyway, type 's' - the status shows the boot number too.)
  unsigned long startMs = millis();
  while (!Serial && millis() - startMs < 5000) {
    delay(10);
  }
  delay(1500);

  printStartupBanner();
  recheckBootButtonPin("At start-up");

  // Which mode? It is saved in NVS.
  RunMode mode = loadSavedMode();

  // ESP_RST_SW means ESP.restart() was called, i.e. a mode switch. Anything
  // else is a fresh power-up, the RESET button, a new upload, or a crash.
  if (mode == MODE_BROWSER && POWER_UP_ALWAYS_RECORDS && resetReason != ESP_RST_SW) {
    Serial.println("[MODE] BROWSER mode was saved, but this is a fresh start (not a mode switch),");
    Serial.println("       so starting in RECORDING mode. (See POWER_UP_ALWAYS_RECORDS in stage8_main.cpp.)");
    mode = MODE_RECORDING;
    saveMode(mode);
  }
  Serial.printf("[MODE] Current mode: %s\n", mode == MODE_BROWSER ? "BROWSER (WiFi ON)" : "RECORDING (WiFi OFF)");

  if (mode == MODE_RECORDING) {
    Serial.println("[MODE] Type 'w' + Enter at any time to switch to BROWSER mode (WiFi file browser),");
    Serial.println("       or 'a' + Enter to switch and use the board's own WiFi network (no home WiFi needed).");
  } else {
    Serial.println("[MODE] To go back to RECORDING mode: type 'r', or use the button on the web page.");
  }

  currentMode = mode;
  if (currentMode == MODE_RECORDING) {
    setupRecordingMode();
  } else {
    setupBrowserMode();
  }
}

void loop() {
  if (currentMode == MODE_RECORDING) {
    loopRecordingMode();
  } else {
    loopBrowserMode();
  }
}
