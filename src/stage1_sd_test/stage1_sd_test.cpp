// =============================================================================
// STAGE 1 - SD CARD TEST
// Seeed XIAO ESP32S3 Sense + microSD expansion board
//
// What this program does:
//   1. Starts the SPI bus and mounts (connects to) the microSD card.
//   2. Prints information about the card (type, size, free space).
//   3. Writes a small text file  /sd_test.txt  to the card.
//   4. Reads the file back and checks the text matches what was written.
//   5. Lists the files in the card's top folder.
//
// Everything is printed to the Serial Monitor. Type 'r' in the Serial Monitor
// to run the whole test again (handy if you opened the monitor too late).
//
// To build this stage, platformio.ini must contain:
//     build_src_filter = +<stage1_sd_test/>
// =============================================================================

#include <Arduino.h>
#include <SPI.h>  // SPI = the 4-wire bus the SD card talks over
#include <FS.h>   // generic file system classes (File, etc.)
#include <SD.h>   // SD card library (uses SPI + FAT file system)

// ----------------------------- SD card pins ----------------------------------
// The microSD slot on the Sense expansion board is wired to these GPIOs.
// (GPIO 21 is also the XIAO's small orange user LED, so the LED may flicker
// while the SD card is busy - that is normal.)
const int SD_CS_PIN   = 21;  // Chip Select: tells the SD card "I'm talking to you"
const int SD_SCK_PIN  = 7;   // SPI clock
const int SD_MISO_PIN = 8;   // SPI data: card -> ESP32
const int SD_MOSI_PIN = 9;   // SPI data: ESP32 -> card

// SPI speed for the SD card. 4 MHz is slow but very reliable.
const uint32_t SD_SPI_FREQUENCY = 4000000;

// Name of the test file (the leading "/" means "top folder of the card")
const char *TEST_FILE_PATH = "/sd_test.txt";

// -----------------------------------------------------------------------------
// Turns the card type code into readable text.
// -----------------------------------------------------------------------------
const char *cardTypeName(uint8_t type) {
  switch (type) {
    case CARD_MMC:  return "MMC";
    case CARD_SD:   return "SDSC (standard capacity, up to 2 GB)";
    case CARD_SDHC: return "SDHC/SDXC (high capacity)";
    default:        return "UNKNOWN";
  }
}

// -----------------------------------------------------------------------------
// Step 1: start SPI and mount the SD card. Returns true if it worked.
// -----------------------------------------------------------------------------
bool mountSdCard() {
  Serial.println("[SD] Step 1: Starting SPI bus (SCK=7, MISO=8, MOSI=9, CS=21)...");
  SPI.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);

  Serial.println("[SD] Mounting SD card...");
  if (!SD.begin(SD_CS_PIN, SPI, SD_SPI_FREQUENCY)) {
    Serial.println("[SD] ERROR: SD.begin() failed - card could not be mounted.");
    Serial.println("     Things to check:");
    Serial.println("       - Is a microSD card pushed all the way into the slot?");
    Serial.println("       - Is the card formatted as FAT32? (32 GB or smaller works best)");
    Serial.println("       - Is the Sense expansion board pressed firmly onto the XIAO?");
    return false;
  }

  uint8_t type = SD.cardType();
  if (type == CARD_NONE) {
    Serial.println("[SD] ERROR: SD.begin() worked but no card was detected (CARD_NONE).");
    SD.end();
    return false;
  }

  Serial.println("[SD] SUCCESS: card mounted.");
  Serial.printf("[SD]   Card type : %s\n", cardTypeName(type));
  // Sizes come back in bytes; divide by 1024*1024 to get megabytes (MB)
  Serial.printf("[SD]   Card size : %llu MB\n", SD.cardSize() / (1024ULL * 1024ULL));
  Serial.printf("[SD]   FAT total : %llu MB\n", SD.totalBytes() / (1024ULL * 1024ULL));
  Serial.printf("[SD]   FAT used  : %llu MB\n", SD.usedBytes() / (1024ULL * 1024ULL));
  return true;
}

// -----------------------------------------------------------------------------
// Step 2: write a text file. Returns true if every byte was written.
// -----------------------------------------------------------------------------
bool writeTestFile(const String &text) {
  Serial.printf("[SD] Step 2: Writing %u bytes to %s ...\n", (unsigned)text.length(), TEST_FILE_PATH);

  // FILE_WRITE creates the file, or erases it first if it already exists
  File file = SD.open(TEST_FILE_PATH, FILE_WRITE);
  if (!file) {
    Serial.println("[SD] ERROR: SD.open() for writing failed.");
    return false;
  }

  size_t bytesWritten = file.print(text);
  file.close();  // always close right away so the data is really saved to the card

  if (bytesWritten != text.length()) {
    Serial.printf("[SD] ERROR: only wrote %u of %u bytes (card full or removed?).\n",
                  (unsigned)bytesWritten, (unsigned)text.length());
    return false;
  }
  Serial.println("[SD] Write OK, file closed.");
  return true;
}

// -----------------------------------------------------------------------------
// Step 3: read the whole file back into a String.
// Returns true if the file could be opened.
// -----------------------------------------------------------------------------
bool readTestFile(String &textOut) {
  Serial.printf("[SD] Step 3: Reading %s back...\n", TEST_FILE_PATH);

  File file = SD.open(TEST_FILE_PATH, FILE_READ);
  if (!file) {
    Serial.println("[SD] ERROR: SD.open() for reading failed (file missing?).");
    return false;
  }

  Serial.printf("[SD] File size on card: %u bytes\n", (unsigned)file.size());
  textOut = "";
  while (file.available()) {
    textOut += (char)file.read();  // read one character at a time (fine for small files)
  }
  file.close();

  Serial.println("[SD] ----- file contents start -----");
  Serial.print(textOut);
  Serial.println("[SD] ----- file contents end -------");
  return true;
}

// -----------------------------------------------------------------------------
// Step 4: list what is in the top folder of the card.
// -----------------------------------------------------------------------------
void listRootFolder() {
  Serial.println("[SD] Step 4: Files in the top folder of the card:");
  File root = SD.open("/");
  if (!root || !root.isDirectory()) {
    Serial.println("[SD] ERROR: could not open the top folder.");
    return;
  }

  File entry = root.openNextFile();
  while (entry) {
    if (entry.isDirectory()) {
      Serial.printf("       [folder] %s\n", entry.name());
    } else {
      Serial.printf("       %-24s %u bytes\n", entry.name(), (unsigned)entry.size());
    }
    entry.close();
    entry = root.openNextFile();
  }
  root.close();
}

// -----------------------------------------------------------------------------
// Runs the whole test once and prints PASS or FAIL at the end.
// -----------------------------------------------------------------------------
void runSdTest() {
  Serial.println();
  Serial.println("==============================================");
  Serial.println(" STAGE 1: SD CARD TEST");
  Serial.println("==============================================");

  if (!mountSdCard()) {
    Serial.println("\n>>> SD TEST FAILED (could not mount card). Type 'r' to try again.");
    return;
  }

  // The text we will write. Including millis() makes it different every run,
  // so we know we are reading NEW data, not an old file.
  String textToWrite = "Hello from the XIAO ESP32S3 Sense!\n";
  textToWrite += "This line was written at millis() = " + String(millis()) + "\n";

  bool passed = false;
  String textReadBack;
  if (writeTestFile(textToWrite) && readTestFile(textReadBack)) {
    passed = (textReadBack == textToWrite);
    if (passed) {
      Serial.println("[SD] Read-back text MATCHES what was written.");
    } else {
      Serial.println("[SD] ERROR: read-back text does NOT match what was written!");
    }
  }

  listRootFolder();

  // Unmount the card so the test can be run again cleanly with 'r'
  SD.end();
  Serial.println("[SD] Card unmounted.");

  if (passed) {
    Serial.println("\n>>> SD TEST PASSED. You can move on to Stage 2.");
  } else {
    Serial.println("\n>>> SD TEST FAILED. Read the [SD] ERROR lines above.");
  }
  Serial.println("    (Type 'r' in the Serial Monitor to run the test again.)");
}

void setup() {
  Serial.begin(115200);

  // The XIAO talks to the PC over native USB. Messages printed before the
  // Serial Monitor is open are lost, so wait (up to 5 s) for the USB
  // connection, then pause a little longer to let the monitor attach.
  unsigned long startMs = millis();
  while (!Serial && millis() - startMs < 5000) {
    delay(10);
  }
  delay(1500);

  runSdTest();
}

void loop() {
  // Type 'r' in the Serial Monitor to repeat the test
  if (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') {
      runSdTest();
    }
  }
  delay(10);
}
