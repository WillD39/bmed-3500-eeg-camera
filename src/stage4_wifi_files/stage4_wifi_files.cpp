// =============================================================================
// STAGE 4 - WIFI FILE BROWSER FOR THE SD CARD
// Seeed XIAO ESP32S3 Sense + microSD expansion board (the camera is not used)
//
// What this program does:
//   1. Mounts the microSD card (same pins as the other stages).
//   2. Connects to your WiFi. The name and password come from
//      include/wifi_secrets.h - fill that file in first!
//   3. Prints the board's IP address to the Serial Monitor, and registers the
//      name "eegcam.local" (mDNS), so http://eegcam.local works too.
//   4. Runs a small web server. Open the address in a web browser on a phone or
//      computer on the SAME WiFi network, and you can:
//        - browse every folder on the card (top folder, session_001, ...)
//        - see each file's size, with a small preview of every .jpg photo
//        - click a photo to view it, or click "Download" to save any file
//
// The web page is read-only: it cannot change or delete anything on the card.
//
// NOTE: the ESP32 only works with 2.4 GHz WiFi networks, not 5 GHz.
//
// Serial Monitor command:   i = show the web address again
//
// To build this stage, platformio.ini must contain:
//     build_src_filter = +<stage4_wifi_files/>
// =============================================================================

#include <Arduino.h>
#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include <WiFi.h>       // connects the ESP32 to a WiFi network
#include <WebServer.h>  // a simple web server (comes with the ESP32 Arduino core)
#include <ESPmDNS.h>    // mDNS: lets you type "eegcam.local" instead of the IP address

// Your WiFi name and password are in include/wifi_secrets.h. That file is
// listed in .gitignore, so your password is never uploaded to git.
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#else
#error "include/wifi_secrets.h is missing. Copy include/wifi_secrets_example.h to include/wifi_secrets.h, then fill in your WiFi name and password."
#endif

// ============================== SETTINGS =====================================
const char *DEVICE_NAME = "eegcam";  // the web address becomes http://eegcam.local

const unsigned long WIFI_CONNECT_TIMEOUT_MS = 15000;  // give up on a connection attempt after 15 s
const unsigned long WIFI_RETRY_INTERVAL_MS  = 30000;  // if WiFi is down, try again every 30 s

const bool SHOW_THUMBNAILS     = true;  // small previews of .jpg photos on the web page
const bool PRINT_EVERY_REQUEST = true;  // set to false to stop the "[WEB] ..." line for every page/file sent

// SD card pins on the Sense expansion board (same as Stages 1-3)
const int SD_CS_PIN   = 21;  // Chip Select (shared with the user LED - it may flicker)
const int SD_SCK_PIN  = 7;
const int SD_MISO_PIN = 8;
const int SD_MOSI_PIN = 9;
const uint32_t SD_SPI_FREQUENCY = 4000000;  // 4 MHz: slow but very reliable

// ============================== GLOBALS ======================================
WebServer server(80);  // port 80 = the normal port for http:// web pages

uint64_t cardTotalBytes = 0;  // measured once at start-up and shown on the web page
uint64_t cardUsedBytes  = 0;

bool mdnsStarted = false;           // true once "eegcam.local" has been registered
unsigned long lastWifiCheckMs = 0;  // loop() checks the WiFi every 30 s

// When a connection attempt fails, the WiFi driver reports WHY as a number
// (a "reason code"). onWifiDisconnected() saves the latest one here.
// "volatile" because the WiFi system's own task writes it and our code reads it.
volatile uint8_t lastWifiFailReason = 0;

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

// Makes text safe to show on a web page. For example "&" has a special meaning
// in HTML, so it must be written as "&amp;".
String htmlEscape(const String &text) {
  String out = text;
  out.replace("&", "&amp;");  // must be first, or it would also change the "&" of the ones below
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  out.replace("\"", "&quot;");
  out.replace("'", "&#39;");
  return out;
}

// Makes a file path safe to put inside a link, e.g. "/my photo.jpg" -> "/my%20photo.jpg".
// Letters, digits and  / - _ . ~  are kept; every other byte becomes %XX (hex).
String urlEncode(const String &text) {
  const char *hexDigits = "0123456789ABCDEF";
  String out;
  for (unsigned int i = 0; i < text.length(); i++) {
    unsigned char c = text[i];
    if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hexDigits[c >> 4];    // first hex digit
      out += hexDigits[c & 0x0F];  // second hex digit
    }
  }
  return out;
}

// A basic safety check on paths that arrive from the browser: they must start
// with "/" and must not contain ".." (which would mean "go up a folder").
bool isSafePath(const String &path) {
  return path.startsWith("/") && path.indexOf("..") < 0;
}

// joinPath("/", "test.jpg") -> "/test.jpg"     joinPath("/session_001", "events.csv") -> "/session_001/events.csv"
String joinPath(const String &folder, const String &name) {
  if (folder == "/") {
    return "/" + name;
  }
  return folder + "/" + name;
}

// parentFolder("/session_001") -> "/"     parentFolder("/a/b") -> "/a"
String parentFolder(const String &folder) {
  int lastSlash = folder.lastIndexOf('/');
  if (lastSlash <= 0) {
    return "/";
  }
  return folder.substring(0, lastSlash);
}

// "/session_001/event_01_a.jpg" -> "event_01_a.jpg"
String fileNameFromPath(const String &path) {
  return path.substring(path.lastIndexOf('/') + 1);
}

bool isJpeg(String name) {  // (a copy, because toLowerCase() changes the text)
  name.toLowerCase();
  return name.endsWith(".jpg") || name.endsWith(".jpeg");
}

// The "content type" tells the browser what kind of file it is receiving
const char *contentTypeFor(String name) {
  name.toLowerCase();
  if (name.endsWith(".jpg") || name.endsWith(".jpeg")) return "image/jpeg";
  if (name.endsWith(".csv")) return "text/csv";
  if (name.endsWith(".txt")) return "text/plain";
  return "application/octet-stream";  // = "some file" (the browser just saves it)
}

// =============================================================================
//                                  SD CARD
// =============================================================================
bool mountSdCard() {
  Serial.println("[SD] Step 1: Mounting SD card...");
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

  // Measure the card once here: this stage never writes to it, so the numbers
  // stay correct, and the web page doesn't have to wait for them every time.
  cardTotalBytes = SD.totalBytes();
  cardUsedBytes  = SD.usedBytes();
  Serial.printf("[SD] OK: card mounted, %s used of %s\n",
                formatSize(cardUsedBytes).c_str(), formatSize(cardTotalBytes).c_str());
  return true;
}

// =============================================================================
//                                   WIFI
// =============================================================================

// Stops with a clear message if include/wifi_secrets.h was not filled in.
void checkWifiSecrets() {
  if (strcmp(WIFI_SSID, "YOUR_WIFI_NAME") == 0 || strcmp(WIFI_PASSWORD, "YOUR_WIFI_PASSWORD") == 0) {
    haltWithError("Open include/wifi_secrets.h, fill in your WiFi name and password, then upload again.");
  }
  if (strlen(WIFI_SSID) == 0 || strlen(WIFI_SSID) > 32) {
    haltWithError("WIFI_SSID in include/wifi_secrets.h must be 1 to 32 characters long.");
  }
  size_t passwordLength = strlen(WIFI_PASSWORD);
  if (passwordLength > 0 && passwordLength < 8) {
    haltWithError("WIFI_PASSWORD in include/wifi_secrets.h is too short. WiFi passwords are at least "
                  "8 characters (use \"\" for a network with no password).");
  }
}

// The WiFi system calls this function by itself every time a connection
// attempt fails or the connection drops. We just remember WHY, so that
// connectToWifi() can explain it.
void onWifiDisconnected(WiFiEvent_t event, WiFiEventInfo_t info) {
  uint8_t reason = info.wifi_sta_disconnected.reason;
  if (reason != WIFI_REASON_ASSOC_LEAVE) {  // ASSOC_LEAVE = we disconnected on purpose (not an error)
    lastWifiFailReason = reason;
  }
}

// Signal strength (RSSI) is in dBm. It is always negative: closer to 0 = stronger.
const char *signalQuality(int rssi) {
  if (rssi >= -60) return "good";
  if (rssi >= -70) return "OK";
  return "weak - move the board closer to the router";
}

// Prints what the reason code from the WiFi driver means, and what to check.
void explainWifiFailure(uint8_t reason) {
  Serial.printf("[WIFI] ERROR: could not connect to \"%s\" within %lu s.\n",
                WIFI_SSID, WIFI_CONNECT_TIMEOUT_MS / 1000);
  if (reason == 0) {
    Serial.println("[WIFI]   The WiFi driver gave no reason (the router never answered).");
  } else {
    Serial.printf("[WIFI]   WiFi driver reason: %u (%s)\n",
                  reason, WiFi.disconnectReasonName((wifi_err_reason_t)reason));
  }

  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:                    // 201
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:  // 212
      Serial.println("[WIFI]   Meaning: NETWORK NOT FOUND.");
      Serial.println("[WIFI]   - Check WIFI_SSID in include/wifi_secrets.h (spelling AND capital letters).");
      Serial.println("[WIFI]   - The ESP32 only works with 2.4 GHz WiFi. It cannot see 5 GHz networks.");
      Serial.println("[WIFI]   - Check the antenna is attached, and move the board closer to the router.");
      break;

    case WIFI_REASON_AUTH_FAIL:               // 202
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:  // 15
    case WIFI_REASON_HANDSHAKE_TIMEOUT:       // 204
      Serial.println("[WIFI]   Meaning: WRONG PASSWORD (most likely). The network was found, but the");
      Serial.println("[WIFI]   router did not accept the password.");
      Serial.println("[WIFI]   - Check WIFI_PASSWORD in include/wifi_secrets.h (capital letters matter).");
      break;

    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:  // 210
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:  // 211
      Serial.println("[WIFI]   Meaning: the network was found, but its security type does not match.");
      Serial.println("[WIFI]   - Home WiFi (WPA2/WPA3 Personal) and phone hotspots work. Networks that");
      Serial.println("[WIFI]     need a username as well (eduroam, most campus WiFi) do NOT.");
      Serial.println("[WIFI]   - For a network with no password, set WIFI_PASSWORD to \"\".");
      break;

    default:
      Serial.println("[WIFI]   - Double-check the name and password in include/wifi_secrets.h.");
      Serial.println("[WIFI]   - The ESP32 only works with 2.4 GHz WiFi. It cannot see 5 GHz networks.");
      Serial.println("[WIFI]   - Try restarting the router, or test with a phone hotspot.");
      break;
  }
}

// Lists the WiFi networks the board can see, then says whether yours is one of
// them. The ESP32 can only see 2.4 GHz networks, so 5 GHz ones never appear.
void listVisibleNetworks() {
  Serial.println("[WIFI] Scanning for the networks the board can see (a few seconds)...");
  int count = WiFi.scanNetworks();
  if (count < 0) {
    Serial.println("[WIFI] The scan failed.");
    return;
  }
  if (count == 0) {
    Serial.println("[WIFI] The board cannot see ANY networks. Is the antenna attached?");
    return;
  }

  const int MAX_TO_PRINT = 15;  // keeps the list readable in a crowded apartment building
  Serial.printf("[WIFI] The board can see %d network(s) (2.4 GHz only):\n", count);
  bool exactMatch = false;
  String caseMismatch = "";  // a network with the same name but different capital letters
  for (int i = 0; i < count; i++) {
    String ssid = WiFi.SSID(i);
    if (i < MAX_TO_PRINT) {
      Serial.printf("         %4d dBm   %s\n", (int)WiFi.RSSI(i), ssid.length() > 0 ? ssid.c_str() : "(hidden name)");
    }
    if (ssid == WIFI_SSID) {
      exactMatch = true;
    } else if (ssid.equalsIgnoreCase(WIFI_SSID)) {
      caseMismatch = ssid;
    }
  }
  if (count > MAX_TO_PRINT) {
    Serial.printf("         ...and %d more\n", count - MAX_TO_PRINT);
  }
  WiFi.scanDelete();  // free the memory used by the scan results

  if (exactMatch) {
    Serial.printf("[WIFI] \"%s\" IS in the list, so the network name is right.\n", WIFI_SSID);
  } else if (caseMismatch.length() > 0) {
    Serial.printf("[WIFI] The list has \"%s\" - same name, different capital letters.\n", caseMismatch.c_str());
    Serial.println("[WIFI] Copy it EXACTLY into include/wifi_secrets.h.");
  } else {
    Serial.printf("[WIFI] \"%s\" is NOT in the list. Check the spelling, and that it is a 2.4 GHz network.\n",
                  WIFI_SSID);
  }
}

// Registers the name "eegcam.local" on your network (mDNS), so a browser can
// use http://eegcam.local instead of the IP address. Only needs to run once.
void startMdns() {
  if (mdnsStarted) {
    return;
  }
  if (!MDNS.begin(DEVICE_NAME)) {
    Serial.println("[MDNS] WARNING: mDNS did not start. Use the IP address instead.");
    return;
  }
  MDNS.addService("http", "tcp", 80);  // announces "this name has a web page on port 80"
  mdnsStarted = true;
  Serial.printf("[MDNS] OK: also reachable as http://%s.local\n", DEVICE_NAME);
}

// Connects to the WiFi network from wifi_secrets.h, waiting up to 15 s.
// Returns true if connected. If it fails, prints why and what to check.
bool connectToWifi() {
  Serial.printf("[WIFI] Connecting to \"%s\" ", WIFI_SSID);

  WiFi.disconnect();  // stop any earlier attempt that may still be running
  delay(100);
  lastWifiFailReason = 0;
  unsigned long startMs = millis();
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  // Wait until connected, printing a dot every half second
  while (WiFi.status() != WL_CONNECTED && millis() - startMs < WIFI_CONNECT_TIMEOUT_MS) {
    Serial.print(".");
    delay(500);
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WIFI] OK: connected in %.1f s. IP address: %s\n",
                  (millis() - startMs) / 1000.0, WiFi.localIP().toString().c_str());
    Serial.printf("[WIFI] Signal strength: %d dBm (%s)\n", (int)WiFi.RSSI(), signalQuality(WiFi.RSSI()));
    startMdns();
    return true;
  }

  explainWifiFailure(lastWifiFailReason);
  WiFi.disconnect();  // stop the driver retrying in the background, so we can scan
  listVisibleNetworks();
  Serial.printf("[WIFI] Trying again in %lu s. (If you edited wifi_secrets.h, upload again.)\n",
                WIFI_RETRY_INTERVAL_MS / 1000);
  return false;
}

// Prints the address to type into the browser. Also used by the 'i' command.
void printWebAddress() {
  Serial.println();
  Serial.println("==============================================");
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println(" WiFi is NOT connected right now.");
    Serial.printf(" Retrying every %lu s - see the [WIFI] messages.\n", WIFI_RETRY_INTERVAL_MS / 1000);
  } else {
    Serial.println(" READY. On a phone or computer connected to the");
    Serial.printf(" SAME WiFi (\"%s\"), open a web browser and go to:\n", WIFI_SSID);
    Serial.println();
    Serial.printf("     http://%s\n", WiFi.localIP().toString().c_str());
    if (mdnsStarted) {
      Serial.printf("     http://%s.local   (if your device supports .local names)\n", DEVICE_NAME);
    }
    Serial.println();
    Serial.printf(" WiFi signal: %d dBm (%s)\n", (int)WiFi.RSSI(), signalQuality(WiFi.RSSI()));
    Serial.println(" Type 'i' to show this address again.");
  }
  Serial.println("==============================================");
  Serial.println();
}

// =============================================================================
//                                WEB SERVER
// =============================================================================
// Web addresses this server answers:
//   /                              the top folder of the card
//   /?dir=/session_001             one folder
//   /file?path=/test.jpg           show a file in the browser (used for photos)
//   /download?path=/test.jpg       download a file (the browser saves it)

// The start of every web page: settings for phones, the tab title, and the
// styling (CSS) that controls how the page looks.
const char PAGE_TOP[] = R"HTML(<!DOCTYPE html>
<html><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>EEG Cam SD card</title>
<style>
  body   { font-family: system-ui, sans-serif; margin: 16px; max-width: 900px; color: #222; background: #fff; }
  h1     { font-size: 1.4em; margin: 0 0 4px; }
  h1 a   { color: inherit; }
  h2     { font-size: 1.1em; margin: 16px 0 8px; word-break: break-all; }
  a      { color: #0057b8; text-decoration: none; }
  a:hover { text-decoration: underline; }
  table  { border-collapse: collapse; width: 100%; }
  th, td { padding: 6px; border-bottom: 1px solid #ddd; text-align: left; vertical-align: middle; }
  .icon  { width: 84px; text-align: center; font-size: 1.5em; }
  .icon img { width: 80px; height: 60px; object-fit: cover; border-radius: 4px; background: #eee; display: block; }
  .name  { word-break: break-all; }
  .size  { text-align: right; white-space: nowrap; color: #555; }
  .info  { color: #555; }
</style>
</head><body>
<h1><a href="/">EEG Cam SD card</a></h1>
)HTML";

// A folder can hold hundreds of photos, so instead of building the whole page
// in memory and then sending it, we send it in pieces while reading the card.
// pageAdd() collects text and sends it in ~2 KB pieces (many tiny pieces would be slow).
String pageBuffer;

void pageAdd(const String &text) {
  pageBuffer += text;
  if (pageBuffer.length() >= 2048) {
    server.sendContent(pageBuffer);
    pageBuffer = "";
  }
}

// Sends whatever is left, then an empty piece, which means "the page is complete".
void pageFinish() {
  if (pageBuffer.length() > 0) {
    server.sendContent(pageBuffer);
    pageBuffer = "";
  }
  server.sendContent("");
}

// Sends a short error page, e.g. "File not found".
void sendErrorPage(int code, const String &message) {
  String html = PAGE_TOP;
  html += "<p>" + htmlEscape(message) + "</p>";
  html += "<p><a href=\"/\">Back to the top folder</a></p></body></html>";
  server.send(code, "text/html; charset=utf-8", html);
  Serial.printf("[WEB] Error %d: %s\n", code, message.c_str());
}

// One table row for a sub-folder: click it to open that folder.
void addFolderRow(const String &path, const String &name) {
  pageAdd("<tr><td class=\"icon\">&#128193;</td>"
          "<td class=\"name\"><a href=\"/?dir=" + urlEncode(path) + "\">" + htmlEscape(name) + "/</a></td>"
          "<td class=\"size\">folder</td><td></td></tr>\n");
}

// One table row for a file. Photos (.jpg) get a preview and open in the browser
// when clicked. Other files download when clicked. Every file gets a Download link.
void addFileRow(const String &path, const String &name, size_t size) {
  String viewUrl     = "/file?path=" + urlEncode(path);
  String downloadUrl = "/download?path=" + urlEncode(path);

  String row = "<tr><td class=\"icon\">";
  if (isJpeg(name)) {
    if (SHOW_THUMBNAILS) {
      // The preview is the full photo, shrunk by the browser. loading="lazy"
      // means the browser only fetches the previews that are on screen.
      row += "<a href=\"" + viewUrl + "\"><img src=\"" + viewUrl +
             "\" loading=\"lazy\" width=\"80\" height=\"60\" alt=\"\"></a>";
    } else {
      row += "&#128247;";  // camera symbol
    }
    row += "</td><td class=\"name\"><a href=\"" + viewUrl + "\">" + htmlEscape(name) + "</a></td>";
  } else {
    row += "&#128196;";  // page symbol
    row += "</td><td class=\"name\"><a href=\"" + downloadUrl + "\">" + htmlEscape(name) + "</a></td>";
  }
  row += "<td class=\"size\">" + formatSize(size) + "</td>";
  row += "<td><a href=\"" + downloadUrl + "\">Download</a></td></tr>\n";
  pageAdd(row);
}

// The page that lists one folder:  /  (top folder)  or  /?dir=/session_001
void handleFolderPage() {
  unsigned long startMs = millis();

  String folder = server.arg("dir");  // "" if the address has no ?dir=
  if (folder.length() == 0) {
    folder = "/";
  }
  if (folder.length() > 1 && folder.endsWith("/")) {
    folder.remove(folder.length() - 1);  // "/session_001/" -> "/session_001"
  }
  if (!isSafePath(folder)) {
    sendErrorPage(400, "Not a valid folder: " + folder);
    return;
  }

  File dir = SD.open(folder);
  if (!dir || !dir.isDirectory()) {
    if (dir) {
      dir.close();
    }
    sendErrorPage(404, "Folder not found: " + folder);
    return;
  }

  // We don't know how long the page will be until we have read the whole
  // folder, so tell the browser "length unknown" and send it in pieces.
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");

  pageAdd(PAGE_TOP);
  pageAdd("<p class=\"info\">Card: " + formatSize(cardUsedBytes) + " used of " + formatSize(cardTotalBytes) + "</p>\n");
  if (folder == "/") {
    pageAdd("<h2>&#128193; / (top folder)</h2>\n");
  } else {
    pageAdd("<h2>&#128193; " + htmlEscape(folder) + "</h2>\n");
    pageAdd("<p><a href=\"/?dir=" + urlEncode(parentFolder(folder)) + "\">&#8593; Up one folder</a></p>\n");
  }
  pageAdd("<table><tr><th></th><th>Name</th><th class=\"size\">Size</th><th></th></tr>\n");

  // Go through everything in the folder, one entry at a time (same idea as
  // listRootFolder() in Stage 1). Entries appear in the order they are stored
  // on the card, which is usually the order they were created.
  int folderCount = 0;
  int fileCount = 0;
  uint64_t bytesInFolder = 0;

  File entry = dir.openNextFile();
  while (entry) {
    String name = entry.name();
    name = name.substring(name.lastIndexOf('/') + 1);  // keep only the name, in case a full path came back
    String path = joinPath(folder, name);

    if (entry.isDirectory()) {
      folderCount++;
      addFolderRow(path, name);
    } else {
      fileCount++;
      bytesInFolder += entry.size();
      addFileRow(path, name, entry.size());
    }
    entry.close();
    entry = dir.openNextFile();
  }
  dir.close();

  pageAdd("</table>\n");
  if (folderCount + fileCount == 0) {
    pageAdd("<p>This folder is empty.</p>\n");
  }
  pageAdd("<p class=\"info\">" + String(folderCount) + " folder(s), " + String(fileCount) + " file(s), " +
          formatSize(bytesInFolder) + "</p>\n</body></html>\n");
  pageFinish();

  if (PRINT_EVERY_REQUEST) {
    Serial.printf("[WEB] Listed folder %s (%d folders, %d files) in %lu ms\n",
                  folder.c_str(), folderCount, fileCount, millis() - startMs);
  }
}

// Sends one file from the SD card to the browser.
//   asDownload = false -> the browser shows it (used for photos)
//   asDownload = true  -> the browser saves it to your Downloads folder
void sendFileFromSd(bool asDownload) {
  unsigned long startMs = millis();

  String path = server.arg("path");  // e.g. "/session_001/event_01_a.jpg" (already decoded from %20 etc.)
  if (!isSafePath(path)) {
    sendErrorPage(400, "Not a valid file path: " + path);
    return;
  }

  File file = SD.open(path, FILE_READ);
  if (!file || file.isDirectory()) {
    if (file) {
      file.close();
    }
    sendErrorPage(404, "File not found: " + path);
    return;
  }

  String name = fileNameFromPath(path);
  if (asDownload) {
    // This extra line in the reply tells the browser "save this file" instead of showing it
    server.sendHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");
  }
  size_t bytesSent = server.streamFile(file, contentTypeFor(name));  // reads the card and sends it in pieces
  file.close();

  if (PRINT_EVERY_REQUEST) {
    Serial.printf("[WEB] %s %s (%s in %lu ms)\n", asDownload ? "Downloaded" : "Sent",
                  path.c_str(), formatSize(bytesSent).c_str(), millis() - startMs);
  }
}

void handleViewFile() {
  sendFileFromSd(false);
}

void handleDownloadFile() {
  sendFileFromSd(true);
}

// Browsers automatically ask for a tab icon (/favicon.ico). We have none, so
// answer "204 = nothing here" instead of an error.
void handleFavicon() {
  server.send(204);
}

void handleNotFound() {
  sendErrorPage(404, "Page not found: " + server.uri());
}

void startWebServer() {
  Serial.println("[WEB] Step 3: Starting the web server...");
  // Tell the server which function answers which web address
  server.on("/", handleFolderPage);
  server.on("/file", handleViewFile);
  server.on("/download", handleDownloadFile);
  server.on("/favicon.ico", handleFavicon);
  server.onNotFound(handleNotFound);
  server.begin();
  Serial.println("[WEB] OK: web server running on port 80.");
}

// =============================================================================
//                               SERIAL INPUT
// =============================================================================
void checkSerialInput() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'i' || c == 'I') {
      printWebAddress();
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
  Serial.println(" STAGE 4: WIFI FILE BROWSER");
  Serial.println("==============================================");

  if (!mountSdCard()) {
    haltWithError("SD card could not be mounted (see [SD] messages above).");
  }
  checkWifiSecrets();  // stops here with a message if wifi_secrets.h still has the placeholders

  // "Station" mode = the board joins an existing WiFi network, like a phone does
  WiFi.setHostname(DEVICE_NAME);  // the name your router shows for the board (must come before WiFi.mode)
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // WiFi power saving makes the web page much slower, so turn it off
  WiFi.onEvent(onWifiDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  Serial.println("[WIFI] Step 2: Connecting to WiFi (2.4 GHz networks only)...");
  connectToWifi();
  lastWifiCheckMs = millis();

  startWebServer();
  printWebAddress();
}

void loop() {
  server.handleClient();  // answer a web browser, if one is asking for a page or file
  checkSerialInput();     // 'i' = show the web address again

  // Every 30 s, check the WiFi. If it is down (it failed at start-up, or the
  // router restarted), try to connect again. Short drops usually fix
  // themselves before then: the ESP32 reconnects automatically.
  if (millis() - lastWifiCheckMs >= WIFI_RETRY_INTERVAL_MS) {
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("\n[WIFI] Not connected - trying again...");
      if (connectToWifi()) {
        printWebAddress();
      }
    }
    lastWifiCheckMs = millis();
  }
  delay(2);
}
