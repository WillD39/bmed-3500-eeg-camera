// =============================================================================
// BROWSER MODE (shared by Stage 5 = env:camera and Stage 8 = env:live_stress;
// no EEG in this mode)
// = Stage 4 (WiFi file browser for the SD card) + a "Camera settings" page.
//
// In this mode:
//   - WiFi is ON. First the board tries your home WiFi (include/wifi_secrets.h)
//     for 10 s. If that fails, it makes its OWN WiFi network called "EEGCam"
//     (an "access point"). Join that network and open http://192.168.4.1
//     Either way, the web pages are exactly the same.
//   - the photo ring buffer and triggers are STOPPED (nothing is recorded)
//   - the camera runs, so the settings page can take test photos
//   - the web server, SD card and camera are all used from loop(), one thing
//     at a time, so the SD card is never used by two tasks at once
//   - with NO SD card, the file pages say "No SD card inserted". The camera
//     settings page and test photos still work, but settings can't be saved.
//     Insert a card and reload the page to use it.
//
// Web addresses this mode answers:
//   /                          the top folder of the SD card
//   /?dir=/session_001         one folder
//   /file?path=/test.jpg       show a file in the browser (used for photos)
//   /download?path=/test.jpg   download a file (the browser saves it)
//   /camera                    the camera settings page
//   /camera/photo?...          take a test photo with the settings in the address
//   /camera/save               (POST) save the settings to /camera_settings.json
//   /recording-mode            (POST) switch back to RECORDING mode
//   /delete                    (POST) delete one file, or one folder with everything in it
//   /delete-sessions           (POST) delete every session_NNN folder
//
// Serial Monitor commands:   i = show the web address again   r = back to RECORDING mode
//                            a = switch to the board's own WiFi network (access point) now
//                            b = BOOT button state (BOOT presses are printed, but do nothing here)
// =============================================================================

#include "camera_app.h"
#include <FS.h>
#include <SD.h>
#include <WiFi.h>       // connects the ESP32 to a WiFi network
#include <WebServer.h>  // a simple web server (comes with the ESP32 Arduino core)
#include <ESPmDNS.h>    // mDNS: lets you type "eegcam.local" instead of the IP address
#include <vector>       // std::vector = a list that can grow (used when deleting folders)

// Your WiFi name and password are in include/wifi_secrets.h. That file is
// listed in .gitignore, so your password is never uploaded to git.
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#else
// Without the file, BROWSER mode skips the home WiFi and starts its own network.
#warning "include/wifi_secrets.h is missing, so BROWSER mode can only use its own network (EEGCam). To use your home WiFi, copy include/wifi_secrets_example.h to include/wifi_secrets.h and fill it in."
const char WIFI_SSID[]     = "YOUR_WIFI_NAME";
const char WIFI_PASSWORD[] = "YOUR_WIFI_PASSWORD";
#endif

// ============================== SETTINGS =====================================
const char *DEVICE_NAME = "eegcam";  // the web address becomes http://eegcam.local

const unsigned long WIFI_CONNECT_TIMEOUT_MS = 10000;  // try the home WiFi for 10 s before giving up
const unsigned long WIFI_RETRY_INTERVAL_MS  = 30000;  // on the home WiFi: check the connection every 30 s

// The board's own WiFi network (the "access point"), used when the home WiFi
// doesn't work. The password must be at least 8 characters.
const char *AP_NAME     = "EEGCam";
const char *AP_PASSWORD = "eegcam123";

const bool SHOW_THUMBNAILS     = true;  // small previews of .jpg photos on the web page
const bool PRINT_EVERY_REQUEST = true;  // set to false to stop the "[WEB] ..." line for every page/file sent

// Before a test photo, let the camera adjust to the new settings for this long
// (frames taken in the meantime are thrown away).
const unsigned long TEST_PHOTO_SETTLE_MS = 1000;

// ============================== GLOBALS ======================================
WebServer server(80);  // port 80 = the normal port for http:// web pages

uint64_t cardTotalBytes = 0;  // shown at the top of the file pages
uint64_t cardUsedBytes  = 0;

bool mdnsStarted = false;           // true once "eegcam.local" has been registered
unsigned long lastWifiCheckMs = 0;  // loopBrowserMode() checks the home WiFi every 30 s

// Which network the web pages are on right now
enum NetworkMode : uint8_t {
  NETWORK_NONE,          // no network yet (or the access point failed to start)
  NETWORK_HOME_WIFI,     // joined your home WiFi (wifi_secrets.h)
  NETWORK_ACCESS_POINT,  // the board's own network, "EEGCam"
};
NetworkMode networkMode = NETWORK_NONE;

// When a connection attempt fails, the WiFi driver reports WHY as a number
// (a "reason code"). onWifiDisconnected() saves the latest one here.
// "volatile" because the WiFi system's own task writes it and our code reads it.
volatile uint8_t lastWifiFailReason = 0;

bool cameraReady = false;          // true if the camera started
CameraSettings liveSettings;       // the settings the camera is using right now
bool settingsLoadedFromFile = false;

// Set when "Return to recording mode" is pressed on the web page. loop() waits
// 1 s (so the browser gets the reply) and then switches.
bool returnToRecordingRequested = false;
unsigned long returnRequestedAtMs = 0;

// =============================================================================
//                              HELPER FUNCTIONS
// =============================================================================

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
  if (name.endsWith(".json")) return "application/json";
  if (name.endsWith(".txt")) return "text/plain";
  return "application/octet-stream";  // = "some file" (the browser just saves it)
}

// =============================================================================
//                                   WIFI
//                           (the same as Stage 4)
// =============================================================================

// Returns true if include/wifi_secrets.h has been filled in. If not, prints
// what is wrong. (Also used before switching to BROWSER mode, in the other files.)
bool wifiSecretsAreFilledIn() {
  if (strcmp(WIFI_SSID, "YOUR_WIFI_NAME") == 0 || strcmp(WIFI_PASSWORD, "YOUR_WIFI_PASSWORD") == 0) {
    Serial.println("[WIFI] ERROR: include/wifi_secrets.h still has the placeholder values.");
    Serial.println("       Fill in your WiFi name and password there, then upload again.");
    return false;
  }
  if (strlen(WIFI_SSID) == 0 || strlen(WIFI_SSID) > 32) {
    Serial.println("[WIFI] ERROR: WIFI_SSID in include/wifi_secrets.h must be 1 to 32 characters long.");
    return false;
  }
  size_t passwordLength = strlen(WIFI_PASSWORD);
  if (passwordLength > 0 && passwordLength < 8) {
    Serial.println("[WIFI] ERROR: WIFI_PASSWORD in include/wifi_secrets.h is too short. WiFi passwords");
    Serial.println("       are at least 8 characters (use \"\" for a network with no password).");
    return false;
  }
  return true;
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

// Connects to the home WiFi from wifi_secrets.h, waiting up to 10 s.
// Returns true if connected. If it fails, prints why and what to check.
bool connectToWifi() {
  WiFi.mode(WIFI_STA);   // "station" = the board joins an existing WiFi network, like a phone does
  WiFi.setSleep(false);  // WiFi power saving makes the web page much slower, so turn it off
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
    Serial.println("[WIFI] Network mode: HOME WIFI");
    networkMode = NETWORK_HOME_WIFI;
    startMdns();
    return true;
  }

  explainWifiFailure(lastWifiFailReason);
  WiFi.disconnect();  // stop the driver retrying in the background, so we can scan
  listVisibleNetworks();
  return false;
}

// Starts the board's OWN WiFi network (an "access point") for when the home
// WiFi doesn't work. A phone or computer joins it like any other WiFi network,
// and the board is always at the address 192.168.4.1 on it.
// 'why' is printed, so you can see why this happened.
bool startAccessPoint(const char *why) {
  Serial.printf("[WIFI] Starting the board's own WiFi network, because %s...\n", why);
  if (WiFi.getMode() & WIFI_MODE_STA) {
    WiFi.disconnect();  // stop trying to reach the home WiFi
  }
  WiFi.mode(WIFI_AP);  // AP = access point: the board IS the WiFi network

  if (!WiFi.softAP(AP_NAME, AP_PASSWORD)) {
    Serial.println("[WIFI] ERROR: the access point did not start. Type 'r' to go back to RECORDING mode,");
    Serial.println("       then press RESET and try again.");
    networkMode = NETWORK_NONE;
    return false;
  }
  networkMode = NETWORK_ACCESS_POINT;
  Serial.printf("[WIFI] OK: network mode: ACCESS POINT. WiFi name \"%s\", address http://%s\n",
                AP_NAME, WiFi.softAPIP().toString().c_str());
  return true;
}

// Prints which network the board is on and the address to type into the
// browser. Also used by the 'i' command.
void printWebAddress() {
  Serial.println();
  Serial.println("==============================================");
  if (networkMode == NETWORK_ACCESS_POINT) {
    String ip = WiFi.softAPIP().toString();
    Serial.println(" BROWSER MODE - network mode: ACCESS POINT");
    Serial.println(" (the board made its OWN WiFi network)");
    Serial.println();
    Serial.printf("  1. On your phone or computer, join the WiFi \"%s\"\n", AP_NAME);
    Serial.printf("     Password: %s\n", AP_PASSWORD);
    Serial.println("     If it says \"no internet\", choose to stay connected.");
    Serial.printf("  2. Open a web browser and go to:   http://%s\n", ip.c_str());
    Serial.println();
    Serial.printf(" Camera settings page: http://%s/camera\n", ip.c_str());
    Serial.printf(" Devices connected to \"%s\" right now: %d\n", AP_NAME, (int)WiFi.softAPgetStationNum());
  } else if (networkMode == NETWORK_HOME_WIFI && WiFi.status() == WL_CONNECTED) {
    String ip = WiFi.localIP().toString();
    Serial.printf(" BROWSER MODE - network mode: HOME WIFI (\"%s\")\n", WIFI_SSID);
    Serial.println();
    Serial.println(" On a phone or computer connected to the SAME WiFi,");
    Serial.println(" open a web browser and go to:");
    Serial.println();
    Serial.printf("     http://%s\n", ip.c_str());
    if (mdnsStarted) {
      Serial.printf("     http://%s.local   (if your device supports .local names)\n", DEVICE_NAME);
    }
    Serial.println();
    Serial.printf(" Camera settings page: http://%s/camera\n", ip.c_str());
    Serial.printf(" WiFi signal: %d dBm (%s)\n", (int)WiFi.RSSI(), signalQuality(WiFi.RSSI()));
  } else if (networkMode == NETWORK_HOME_WIFI) {
    Serial.println(" BROWSER MODE - network mode: HOME WIFI, but NOT connected right now.");
    Serial.printf(" Checking again within %lu s. If it can't reconnect, the board starts\n",
                  WIFI_RETRY_INTERVAL_MS / 1000);
    Serial.printf(" its own network \"%s\". Type 'a' to do that right now.\n", AP_NAME);
  } else {
    Serial.println(" BROWSER MODE - but there is NO network (see the [WIFI] messages above).");
  }
  printBootInfo();
  Serial.println(" Nothing is being recorded in this mode.");
  if (!sdCardReady) {
    Serial.println(" No SD card: the file pages say \"No SD card inserted\" (reload after inserting one).");
  }
  Serial.println(" Type 'i' to show this again, 'r' to go back to RECORDING mode,");
  Serial.printf(" 'a' to use the board's own network (%s), 'b' to check the BOOT button.\n", AP_NAME);
  Serial.println("==============================================");
  Serial.println();
}

// Switches to the board's own network while the web server is already
// running (the 'a' command, or when the home WiFi is lost).
void switchToAccessPoint(const char *why) {
  startAccessPoint(why);
  server.begin();  // restart the web server so it answers on the new network
  printWebAddress();
}

// =============================================================================
//                         WEB PAGES: SHARED PARTS
// =============================================================================

// The start of every web page: settings for phones, the tab title, the
// styling (CSS) that controls how the page looks, and the menu bar at the top
// with the "Return to recording mode" button.
const char PAGE_TOP[] = R"HTML(<!DOCTYPE html>
<html><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>EEG Cam</title>
<style>
  body   { font-family: system-ui, sans-serif; margin: 16px; max-width: 1000px; color: #222; background: #fff; }
  h1     { font-size: 1.4em; margin: 0; }
  h1 a   { color: inherit; }
  h2     { font-size: 1.1em; margin: 16px 0 8px; word-break: break-all; }
  a      { color: #0057b8; text-decoration: none; }
  a:hover { text-decoration: underline; }
  nav    { display: flex; flex-wrap: wrap; align-items: center; gap: 8px 16px; padding-bottom: 8px; border-bottom: 1px solid #ddd; }
  nav form { margin: 0 0 0 auto; }
  button { font: inherit; padding: 6px 14px; border: 1px solid #0057b8; border-radius: 6px; background: #0057b8; color: #fff; cursor: pointer; }
  button.record { background: #c62828; border-color: #c62828; }
  table  { border-collapse: collapse; width: 100%; }
  th, td { padding: 6px; border-bottom: 1px solid #ddd; text-align: left; vertical-align: middle; }
  .icon  { width: 84px; text-align: center; font-size: 1.5em; }
  .icon img { width: 80px; height: 60px; object-fit: cover; border-radius: 4px; background: #eee; display: block; }
  .name  { word-break: break-all; }
  .size  { text-align: right; white-space: nowrap; color: #555; }
  .info  { color: #555; }
  .actions { white-space: nowrap; }
  form.del { display: inline; margin: 0 0 0 10px; }
  form.del button { padding: 2px 8px; font-size: 0.85em; background: #fff; color: #c62828; border-color: #c62828; }
  .notice { background: #eef6ee; border: 1px solid #b5d6b5; border-radius: 6px; padding: 8px 12px; }
  fieldset { border: 1px solid #ddd; border-radius: 6px; margin: 0 0 12px; }
  legend { font-weight: 600; }
  .row   { display: grid; grid-template-columns: 9.5em 1fr 2.5em; align-items: center; gap: 2px 8px; margin: 8px 0; }
  .row small { grid-column: 1 / -1; color: #666; }
  .row input[type=checkbox] { justify-self: start; width: 1.2em; height: 1.2em; margin: 0; }
  .camera { display: grid; gap: 16px; }
  @media (min-width: 800px) {
    .camera  { grid-template-columns: 1fr 1fr; }
    .preview { position: sticky; top: 8px; align-self: start; }
  }
  #photo { display: block; max-width: 100%; margin-top: 8px; border-radius: 4px; }
</style>
</head><body>
<nav>
  <h1><a href="/">EEG Cam</a></h1>
  <a href="/">&#128193; SD card files</a>
  <a href="/camera">&#128247; Camera settings</a>
  <form method="post" action="/recording-mode"
        onsubmit="return confirm('Turn WiFi off and go back to RECORDING mode?')">
    <button class="record">Return to recording mode</button>
  </form>
</nav>
)HTML";

// A page can be too big to build in memory all at once (a folder may hold
// hundreds of photos), so we send it in pieces as we go. pageAdd() collects
// text and sends it in ~2 KB pieces (many tiny pieces would be slow).
String pageBuffer;

void pageAdd(const String &text) {
  pageBuffer += text;
  if (pageBuffer.length() >= 2048) {
    server.sendContent(pageBuffer);
    pageBuffer = "";
  }
}

// Starts a page whose length we don't know yet ("chunked"), and adds PAGE_TOP
void pageStart() {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");
  pageAdd(PAGE_TOP);
}

// Sends whatever is left, then an empty piece, which means "the page is complete".
void pageFinish() {
  pageAdd("</body></html>\n");
  server.sendContent(pageBuffer);
  pageBuffer = "";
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

// Returns true if an SD card is mounted. If none is, it tries to mount one
// first, so a card inserted while BROWSER mode runs is found when you reload
// the page. (With no card, the try takes about 1 second.)
bool ensureSdCard() {
  if (sdCardReady) {
    return true;
  }
  if (!mountSdCard(true)) {
    return false;
  }
  cardTotalBytes = SD.totalBytes();
  cardUsedBytes  = SD.usedBytes();
  Serial.printf("[SD] SD card found: %s used of %s\n", formatSize(cardUsedBytes).c_str(),
                formatSize(cardTotalBytes).c_str());
  return true;
}

// The page shown instead of the file list when there is no SD card
void sendNoCardPage() {
  pageStart();
  if (server.hasArg("msg")) {
    pageAdd("<p class=\"notice\">" + htmlEscape(server.arg("msg")) + "</p>\n");
  }
  pageAdd("<h2>&#128193; No SD card inserted</h2>\n"
          "<p>The board can't find an SD card, so there are no files to show.</p>\n"
          "<p>The <a href=\"/camera\">Camera settings</a> page still works, including test photos, "
          "but settings can't be saved without a card.</p>\n"
          "<p class=\"info\">To use a card: push a FAT32 microSD card all the way into the slot on the "
          "Sense board, then reload this page.</p>\n");
  pageFinish();
  if (PRINT_EVERY_REQUEST) {
    Serial.println("[WEB] Sent the \"No SD card inserted\" page");
  }
}

// =============================================================================
//                        WEB PAGES: SD CARD FILES
//                           (the same as Stage 4)
// =============================================================================

// A small red "Delete" button for one file or folder. Pressing it asks "are you
// sure?" first. (The question reads the path from the form itself, so odd
// characters in a file name can't break it.)
String deleteButtonHtml(const String &path) {
  return "<form class=\"del\" method=\"post\" action=\"/delete\" "
         "onsubmit=\"return confirm('Delete ' + this.elements.path.value + ' ?\\nThis cannot be undone.')\">"
         "<input type=\"hidden\" name=\"path\" value=\"" + htmlEscape(path) + "\"><button>Delete</button></form>";
}

// One table row for a sub-folder: click it to open that folder.
void addFolderRow(const String &path, const String &name) {
  String row = "<tr><td class=\"icon\">&#128193;</td>"
               "<td class=\"name\"><a href=\"/?dir=" + urlEncode(path) + "\">" + htmlEscape(name) + "/</a></td>"
               "<td class=\"size\">folder</td><td class=\"actions\">";
  if (!name.equalsIgnoreCase("System Volume Information")) {  // Windows' own folder: leave it alone
    row += deleteButtonHtml(path);
  }
  row += "</td></tr>\n";
  pageAdd(row);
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
  row += "<td class=\"actions\"><a href=\"" + downloadUrl + "\">Download</a>" + deleteButtonHtml(path) + "</td></tr>\n";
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
  if (!ensureSdCard()) {
    sendNoCardPage();
    return;
  }

  File dir = SD.open(folder);
  if (!dir || !dir.isDirectory()) {
    if (dir) {
      dir.close();
    }
    if (folder == "/") {
      // Even the top folder can't be opened: the card was most likely taken
      // out. Stop using it, so the next reload looks for a card again.
      Serial.println("[SD] The SD card stopped working (taken out?).");
      unmountSdCard();
      sendNoCardPage();
      return;
    }
    sendErrorPage(404, "Folder not found: " + folder);
    return;
  }

  pageStart();
  pageAdd("<p class=\"info\">Card: " + formatSize(cardUsedBytes) + " used of " + formatSize(cardTotalBytes) +
          ". Nothing is being recorded while this page is on (BROWSER mode).</p>\n");
  if (server.hasArg("msg")) {
    // A message from the last action, e.g. "Deleted /session_003 (41 file(s))."
    pageAdd("<p class=\"notice\">" + htmlEscape(server.arg("msg")) + "</p>\n");
  }
  if (folder == "/") {
    pageAdd("<h2>&#128193; / (top folder)</h2>\n");
  } else {
    pageAdd("<h2>&#128193; " + htmlEscape(folder) + "</h2>\n");
    pageAdd("<p><a href=\"/?dir=" + urlEncode(parentFolder(folder)) + "\">&#8593; Up one folder</a></p>\n");
  }
  pageAdd("<table><tr><th></th><th>Name</th><th class=\"size\">Size</th><th></th></tr>\n");

  // Go through everything in the folder, one entry at a time. Entries appear
  // in the order they are stored on the card (usually the order they were made).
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
          formatSize(bytesInFolder) + "</p>\n");

  // On the top folder only: one button that deletes every session folder
  if (folder == "/") {
    pageAdd("<form method=\"post\" action=\"/delete-sessions\" onsubmit=\"return confirm("
            "'Delete ALL session folders and every photo in them?\\nThis cannot be undone.')\">"
            "<button class=\"record\">Delete all session folders</button></form>\n");
  }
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
  if (!sdCardReady) {
    sendErrorPage(503, "No SD card inserted.");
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

// =============================================================================
//                     WEB PAGES: DELETING FILES AND FOLDERS
// =============================================================================
// Safe here because in BROWSER mode nothing else uses the SD card (the camera
// task that saves photos only runs in RECORDING mode).

// Deletes a file, or a folder with everything inside it. Adds the number of
// files deleted to 'filesDeleted'. Returns false if something couldn't be deleted.
bool deletePath(const String &path, int &filesDeleted, int depth = 0) {
  File entry = SD.open(path);
  if (!entry) {
    return false;  // it doesn't exist
  }

  // A file: just remove it
  if (!entry.isDirectory()) {
    entry.close();
    if (!SD.remove(path)) {
      return false;
    }
    filesDeleted++;
    return true;
  }

  // A folder can only be removed once it is empty. So first make a list of
  // everything inside it, then delete those one by one, then the folder.
  std::vector<String> files;
  std::vector<String> subFolders;
  bool isFolder = false;
  String childPath = entry.getNextFileName(&isFolder);  // full path, e.g. "/session_001/events.csv"
  while (childPath.length() > 0) {
    if (isFolder) {
      subFolders.push_back(childPath);
    } else {
      files.push_back(childPath);
    }
    childPath = entry.getNextFileName(&isFolder);
  }
  entry.close();

  bool allOk = true;
  for (const String &file : files) {  // "for each file in the list"
    if (SD.remove(file)) {
      filesDeleted++;
    } else {
      allOk = false;
    }
  }
  for (const String &subFolder : subFolders) {
    // A folder inside a folder: the same function deletes it (at most 8 levels deep)
    if (depth >= 8 || !deletePath(subFolder, filesDeleted, depth + 1)) {
      allOk = false;
    }
  }
  return SD.rmdir(path) && allOk;
}

// Sends the browser back to a folder page, with a message shown at the top.
// (303 = "see other page": the browser loads that address instead.)
void goBackToFolder(const String &folder, const String &message) {
  server.sendHeader("Location", "/?dir=" + urlEncode(folder) + "&msg=" + urlEncode(message));
  server.send(303);
}

// POST /delete   (a red "Delete" button next to a file or folder)
void handleDelete() {
  String path = server.arg("path");  // e.g. "/session_003" or "/session_003/event_01_a.jpg"
  String message;

  if (!sdCardReady) {
    goBackToFolder("/", "No SD card inserted - nothing was deleted.");
    return;
  }
  if (!isSafePath(path) || path == "/" || path.startsWith("/System Volume Information")) {
    message = "Not allowed to delete " + path;
  } else {
    unsigned long startMs = millis();
    int filesDeleted = 0;
    if (deletePath(path, filesDeleted)) {
      message = "Deleted " + path + " (" + String(filesDeleted) + " file(s)).";
    } else {
      message = "ERROR: could not delete all of " + path + " (" + String(filesDeleted) + " file(s) deleted).";
    }
    cardUsedBytes = SD.usedBytes();  // the card has more free space now
    Serial.printf("[WEB] %s (%lu ms)\n", message.c_str(), millis() - startMs);
  }
  goBackToFolder(parentFolder(path), message);
}

// POST /delete-sessions   (the "Delete all session folders" button on the top folder page)
void handleDeleteAllSessions() {
  unsigned long startMs = millis();

  if (!sdCardReady) {
    goBackToFolder("/", "No SD card inserted - nothing was deleted.");
    return;
  }

  // First make a list of the session_NNN folders, then delete them
  std::vector<String> sessions;
  File root = SD.open("/");
  if (root) {
    bool isFolder = false;
    String path = root.getNextFileName(&isFolder);
    while (path.length() > 0) {
      if (isFolder && fileNameFromPath(path).startsWith("session_")) {
        sessions.push_back(path);
      }
      path = root.getNextFileName(&isFolder);
    }
    root.close();
  }

  int foldersDeleted = 0;
  int filesDeleted = 0;
  bool allOk = true;
  for (const String &session : sessions) {
    if (deletePath(session, filesDeleted)) {
      foldersDeleted++;
    } else {
      allOk = false;
    }
  }
  cardUsedBytes = SD.usedBytes();

  String message = "Deleted " + String(foldersDeleted) + " session folder(s) (" + String(filesDeleted) + " file(s)).";
  if (!allOk) {
    message += " ERROR: some could not be deleted.";
  }
  Serial.printf("[WEB] %s (%lu ms)\n", message.c_str(), millis() - startMs);
  goBackToFolder("/", message);
}

// =============================================================================
//                       WEB PAGES: CAMERA SETTINGS
// =============================================================================

// Small helpers that each add one row of the settings form.

// A slider, e.g.   Brightness  [-------o-----]  1
void addSliderRow(const char *name, const char *label, int value, int minValue, int maxValue, const char *hint) {
  String html = "<div class=\"row\"><label for=\"" + String(name) + "\">" + label + "</label>";
  html += "<input type=\"range\" id=\"" + String(name) + "\" name=\"" + name + "\" min=\"" + String(minValue) +
          "\" max=\"" + String(maxValue) + "\" value=\"" + String(value) + "\">";
  html += "<output>" + String(value) + "</output>";  // the number next to the slider
  if (hint != NULL) {
    html += "<small>" + String(hint) + "</small>";
  }
  html += "</div>\n";
  pageAdd(html);
}

// A tick box, e.g.   Auto exposure  [x]
void addCheckboxRow(const char *name, const char *label, bool checked, const char *hint) {
  String html = "<div class=\"row\"><label for=\"" + String(name) + "\">" + label + "</label>";
  html += "<input type=\"checkbox\" id=\"" + String(name) + "\" name=\"" + name + "\"" +
          (checked ? " checked" : "") + "><span></span>";
  if (hint != NULL) {
    html += "<small>" + String(hint) + "</small>";
  }
  html += "</div>\n";
  pageAdd(html);
}

// One choice inside a drop-down list
String optionHtml(const String &value, const String &text, bool selected) {
  return "<option value=\"" + value + "\"" + (selected ? " selected" : "") + ">" + text + "</option>";
}

// A drop-down list, e.g.   Frame size  [VGA (640 x 480) v]
void addSelectRow(const char *name, const char *label, const String &options, const char *hint) {
  String html = "<div class=\"row\"><label for=\"" + String(name) + "\">" + label + "</label>";
  html += "<select id=\"" + String(name) + "\" name=\"" + name + "\">" + options + "</select><span></span>";
  if (hint != NULL) {
    html += "<small>" + String(hint) + "</small>";
  }
  html += "</div>\n";
  pageAdd(html);
}

// The buttons, the message line, the photo, and the small JavaScript program
// that makes "Take test photo" and "Save settings" work without leaving the page.
const char CAMERA_PAGE_END[] = R"HTML(
<div class="preview">
  <p>
    <button type="button" onclick="takePhoto()">Take test photo</button>
    <button type="button" onclick="saveSettings()">Save settings</button>
    <a href="/camera?defaults=1">Reset to defaults</a>
  </p>
  <p id="message" class="info">Press "Take test photo" to see what the camera sees with these settings.</p>
  <img id="photo" alt="">
</div>
</div>
<script>
  // Show each slider's number next to it while you drag it
  document.querySelectorAll('input[type=range]').forEach(function (slider) {
    slider.oninput = function () { slider.nextElementSibling.value = slider.value; };
  });

  // All the settings in the form, as "name=value&name=value..."
  function formValues() {
    return new URLSearchParams(new FormData(document.getElementById('settings')));
  }

  function show(text) {
    document.getElementById('message').textContent = text;
  }

  // Asks the board for a photo taken with the settings in the form. The board
  // uses the settings right away, but does NOT save them.
  function takePhoto() {
    show('Taking a photo (about 1 second)...');
    var photo = document.getElementById('photo');
    photo.onload = function () { show('Test photo taken with these settings. They are NOT saved yet.'); };
    photo.onerror = function () { show('The photo failed - see the Serial Monitor.'); };
    photo.src = '/camera/photo?' + formValues() + '&t=' + Date.now();  // t = stops the browser re-using an old photo
  }

  // Sends the settings to the board, which writes them to /camera_settings.json
  function saveSettings() {
    show('Saving...');
    fetch('/camera/save', { method: 'POST', body: formValues() })
      .then(function (reply) { return reply.text(); })
      .then(show)
      .catch(function () { show('Could not reach the board. Is it still in BROWSER mode?'); });
  }
</script>
)HTML";

// The "Camera settings" page:  /camera   (or /camera?defaults=1 to show the defaults)
void handleCameraPage() {
  pageStart();
  pageAdd("<h2>&#128247; Camera settings</h2>\n");

  if (!cameraReady) {
    pageAdd("<p>The camera did not start, so this page can't take photos. Check the camera's ribbon cable, "
            "read the [CAM] messages in the Serial Monitor, then press RESET.</p>\n");
    pageFinish();
    return;
  }

  // Show the settings the camera is using now, or the defaults after "Reset to defaults"
  CameraSettings s = liveSettings;
  bool showingDefaults = server.hasArg("defaults");
  if (showingDefaults) {
    s = defaultCameraSettings();
    clampCameraSettings(s);
  }
  SensorLimits limits = cameraLimits();

  String info = "<p class=\"info\">Camera chip: " + String(cameraSensorName()) + ". ";
  if (showingDefaults) {
    info += "Showing the <b>default</b> settings. Take a test photo to try them, and save them to keep them.";
  } else if (settingsLoadedFromFile) {
    info += "Started with the settings saved in " + String(CAMERA_SETTINGS_PATH) + ".";
  } else if (!sdCardReady) {
    info += "<b>No SD card inserted</b>, so the camera started with the default settings. Test photos work, "
            "but settings can't be saved until a card is inserted.";
  } else {
    info += "There is no " + String(CAMERA_SETTINGS_PATH) + " yet, so the camera started with the default settings.";
  }
  pageAdd(info + "</p>\n");
  pageAdd("<p>Change the settings, press <b>Take test photo</b> to see the result, and press "
          "<b>Save settings</b> when you like it. RECORDING mode starts the camera with the saved settings.</p>\n");

  pageAdd("<div class=\"camera\">\n<form id=\"settings\" onsubmit=\"return false\">\n");

  // --- Picture ---
  pageAdd("<fieldset><legend>Picture</legend>\n");
  String sizeOptions;
  for (int i = 0; i < FRAME_SIZE_OPTION_COUNT; i++) {
    const FrameSizeOption &option = FRAME_SIZE_OPTIONS[i];
    sizeOptions += optionHtml(option.name, String(option.name) + " (" + option.pixels + ")", option.size == s.frameSize);
  }
  addSelectRow("framesize", "Frame size", sizeOptions,
               "Bigger = more detail, but bigger files and slower saving to the SD card.");
  addSliderRow("quality", "JPEG quality", s.jpegQuality, JPEG_QUALITY_MIN, JPEG_QUALITY_MAX,
               "LOWER number = better quality and bigger files.");
  pageAdd("</fieldset>\n");

  // --- Brightness and color ---
  pageAdd("<fieldset><legend>Brightness and color</legend>\n");
  addSliderRow("brightness", "Brightness", s.brightness, limits.levelMin, limits.levelMax, NULL);
  addSliderRow("contrast", "Contrast", s.contrast, limits.levelMin, limits.levelMax, NULL);
  addSliderRow("saturation", "Saturation", s.saturation, limits.saturationMin, limits.saturationMax,
               "How strong the colors are. Lower it if colors look too strong or brownish.");
  pageAdd("</fieldset>\n");

  // --- Exposure ---
  pageAdd("<fieldset><legend>Exposure (how long each photo collects light)</legend>\n");
  addCheckboxRow("aec", "Auto exposure", s.autoExposure, NULL);
  addSliderRow("ae_level", "AE level", s.aeLevel, limits.aeLevelMin, limits.aeLevelMax,
               "How bright auto exposure aims for. Raise it if photos are too dark.");
  addSliderRow("aec_value", "Manual exposure", s.manualExposure, 0, limits.manualExposureMax,
               "Only used when auto exposure is OFF.");
  pageAdd("</fieldset>\n");

  // --- Gain ---
  pageAdd("<fieldset><legend>Gain (electronic brightening)</legend>\n");
  addCheckboxRow("agc", "Auto gain", s.autoGain, NULL);
  String gainOptions;
  for (int i = 0; i < GAIN_CEILING_OPTION_COUNT; i++) {
    int x = GAIN_CEILING_OPTIONS[i];
    gainOptions += optionHtml(String(x), String(x) + "x", x == s.gainCeiling);
  }
  addSelectRow("gainceiling", "Gain ceiling", gainOptions,
               "The most auto gain may brighten a dark scene. Higher = brighter in dim rooms, but grainier.");
  addSliderRow("agc_gain", "Manual gain", s.manualGain, 0, limits.manualGainMax,
               "Only used when auto gain is OFF.");
  pageAdd("</fieldset>\n");

  // --- White balance ---
  pageAdd("<fieldset><legend>White balance (color tint)</legend>\n");
  addCheckboxRow("awb", "Auto white balance", s.autoWhiteBalance,
                 "Corrects the orange/brown tint of indoor lights. Keep it ON.");
  String wbOptions;
  for (int i = 0; i < WB_MODE_COUNT; i++) {
    wbOptions += optionHtml(String(i), WB_MODE_NAMES[i], i == s.wbMode);
  }
  addSelectRow("wb_mode", "White balance mode", wbOptions,
               "Auto adjusts by itself. If photos still look orange, try Home (warm bulbs) or Office (white ceiling lights).");
  pageAdd("</fieldset>\n");

  // --- Lens and orientation ---
  pageAdd("<fieldset><legend>Lens and orientation</legend>\n");
  addCheckboxRow("lenc", "Lens correction", s.lensCorrection, "Brightens the darker corners of the photo.");
  addCheckboxRow("vflip", "Flip upside down", s.vflip, NULL);
  addCheckboxRow("hmirror", "Mirror left-right", s.hmirror, NULL);
  pageAdd("</fieldset>\n");

  pageAdd("</form>\n");
  pageAdd(CAMERA_PAGE_END);
  pageFinish();
}

// Copies the values sent by the settings form into 'settings'. A checkbox that
// is not ticked is simply missing from the form, so missing = OFF.
void readSettingsFromForm(CameraSettings &settings) {
  settings.frameSize        = frameSizeFromName(server.arg("framesize"), settings.frameSize);
  settings.jpegQuality      = server.arg("quality").toInt();
  settings.brightness       = server.arg("brightness").toInt();
  settings.contrast         = server.arg("contrast").toInt();
  settings.saturation       = server.arg("saturation").toInt();
  settings.autoExposure     = server.hasArg("aec");
  settings.aeLevel          = server.arg("ae_level").toInt();
  settings.manualExposure   = server.arg("aec_value").toInt();
  settings.autoGain         = server.hasArg("agc");
  settings.gainCeiling      = server.arg("gainceiling").toInt();
  settings.manualGain       = server.arg("agc_gain").toInt();
  settings.autoWhiteBalance = server.hasArg("awb");
  settings.wbMode           = server.arg("wb_mode").toInt();
  settings.lensCorrection   = server.hasArg("lenc");
  settings.vflip            = server.hasArg("vflip");
  settings.hmirror          = server.hasArg("hmirror");
  clampCameraSettings(settings);  // keep every value inside the range the camera accepts
}

// /camera/photo?framesize=VGA&quality=12&...   Uses the settings in the
// address (without saving them), takes a photo, and sends it to the browser.
void handleTestPhoto() {
  if (!cameraReady) {
    server.send(503, "text/plain", "The camera is not running.");
    return;
  }

  // "framesize" is always in the form, so if it's there, the settings came from the page
  if (server.hasArg("framesize")) {
    readSettingsFromForm(liveSettings);
    applyCameraSettings(liveSettings);
  }

  // Frames taken right after a change may still use the old settings, and
  // auto exposure needs a moment to adjust, so throw frames away for 1 s.
  unsigned long startMs = millis();
  while (millis() - startMs < TEST_PHOTO_SETTLE_MS) {
    camera_fb_t *oldFrame = esp_camera_fb_get();
    if (oldFrame != NULL) {
      esp_camera_fb_return(oldFrame);
    }
  }

  camera_fb_t *fb = esp_camera_fb_get();  // fb = "frame buffer": the picture + its info
  if (fb == NULL) {
    server.send(500, "text/plain", "The camera did not return a photo.");
    Serial.println("[CAM] ERROR: test photo failed (esp_camera_fb_get() returned NULL).");
    return;
  }

  // Send the JPEG straight from the camera's memory (it is NOT saved on the SD card)
  server.sendHeader("Cache-Control", "no-store");  // never show an old copy of this photo
  server.setContentLength(fb->len);
  server.send(200, "image/jpeg", "");
  server.sendContent((const char *)fb->buf, fb->len);
  Serial.printf("[CAM] Test photo: %u x %u pixels, %s\n",
                (unsigned)fb->width, (unsigned)fb->height, formatSize(fb->len).c_str());

  // IMPORTANT: always give the frame buffer back when you are done with it
  esp_camera_fb_return(fb);
}

// POST /camera/save   Uses the settings from the page and writes them to
// /camera_settings.json, so RECORDING mode starts with them.
void handleSaveSettings() {
  if (!server.hasArg("framesize")) {
    server.send(400, "text/plain", "No settings were received.");
    return;
  }
  readSettingsFromForm(liveSettings);
  if (cameraReady) {
    applyCameraSettings(liveSettings);
  }

  // No card? (ensureSdCard() also finds a card inserted since the page was opened)
  if (!ensureSdCard()) {
    Serial.println("[CAM] Can't save the camera settings: no SD card inserted.");
    server.send(503, "text/plain",
                "Can't save: no SD card inserted. The camera uses these settings until the board restarts, "
                "but they are NOT saved, so RECORDING mode will start with the default settings.");
    return;
  }

  if (saveCameraSettings(liveSettings)) {
    settingsLoadedFromFile = true;
    cardUsedBytes = SD.usedBytes();  // the card has one more file now
    server.send(200, "text/plain",
                "Saved to /camera_settings.json on the SD card. RECORDING mode will use these settings.");
  } else {
    server.send(500, "text/plain", "ERROR: could not write /camera_settings.json to the SD card.");
  }
}

// =============================================================================
//                   GOING BACK TO RECORDING MODE + OTHER PAGES
// =============================================================================

// Turns WiFi off and restarts in RECORDING mode.
void returnToRecordingMode() {
  Serial.println("\n[MODE] Going back to RECORDING mode. Turning WiFi off...");
  server.stop();
  WiFi.mode(WIFI_OFF);  // turns the WiFi radio off (home WiFi or the board's own network)
  SD.end();             // only loop() uses the card in this mode, so nothing is writing to it now
  saveModeAndRestart(MODE_RECORDING);  // never returns
}

// POST /recording-mode   (the red "Return to recording mode" button)
void handleReturnToRecording() {
  String html = PAGE_TOP;
  html += "<h2>Switching to RECORDING mode</h2>\n"
          "<p>WiFi is turning off now, so this page will stop working. The board restarts and starts "
          "taking photos again in about 10 seconds.</p>\n"
          "<p>To come back here later, type <b>w</b> in the Serial Monitor.</p>\n"
          "</body></html>\n";
  server.send(200, "text/html; charset=utf-8", html);

  // Don't switch yet: loopBrowserMode() waits 1 s so this page reaches the browser first
  returnToRecordingRequested = true;
  returnRequestedAtMs = millis();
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
  Serial.println("[WEB] Starting the web server...");
  // Tell the server which function answers which web address
  server.on("/", handleFolderPage);
  server.on("/file", handleViewFile);
  server.on("/download", handleDownloadFile);
  server.on("/camera", handleCameraPage);
  server.on("/camera/photo", handleTestPhoto);
  server.on("/camera/save", HTTP_POST, handleSaveSettings);
  server.on("/recording-mode", HTTP_POST, handleReturnToRecording);
  server.on("/delete", HTTP_POST, handleDelete);
  server.on("/delete-sessions", HTTP_POST, handleDeleteAllSessions);
  server.on("/favicon.ico", handleFavicon);
  server.onNotFound(handleNotFound);
  server.begin();
  Serial.println("[WEB] OK: web server running on port 80.");
}

// =============================================================================
//                               SERIAL INPUT
// =============================================================================
void handleBrowserSerialInput() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'i' || c == 'I') {
      printWebAddress();
    } else if (c == 'r' || c == 'R') {
      Serial.println("\n[SERIAL] 'r' received.");
      returnToRecordingMode();
    } else if (c == 'a' || c == 'A') {
      Serial.println("\n[SERIAL] 'a' received.");
      if (networkMode == NETWORK_ACCESS_POINT) {
        Serial.println("[WIFI] Already using the board's own network.");
        printWebAddress();
      } else {
        switchToAccessPoint("you typed 'a'");
      }
    } else if (c == 'b' || c == 'B') {
      printBootButtonState();
    }
    // Anything else (like the Enter key) is ignored
  }
}

// =============================================================================
//                         SETUP + LOOP FOR THIS MODE
//        (called by setup() and loop() in stage5_main.cpp / stage8_main.cpp)
// =============================================================================
void setupBrowserMode() {
  Serial.println();
  Serial.println("---------------- BROWSER MODE ----------------");
  Serial.println(" WiFi file browser + camera settings page.");
  Serial.println(" The photo ring buffer is STOPPED: nothing is recorded in this mode.");
  Serial.println("----------------------------------------------");

  // SD card. If there is none, keep going: the pages say "No SD card inserted".
  if (mountSdCard()) {
    cardTotalBytes = SD.totalBytes();
    cardUsedBytes  = SD.usedBytes();
    Serial.printf("[SD] %s used of %s\n", formatSize(cardUsedBytes).c_str(), formatSize(cardTotalBytes).c_str());
  } else {
    Serial.println("[SD] WARNING: No SD card: the file pages will say \"No SD card inserted\".");
    Serial.println("[SD]   The camera settings page and test photos still work, but settings can't be saved.");
    Serial.println("[SD]   Insert a card and reload the web page to use it.");
  }

  // Start the camera with the saved settings (the defaults if there is no
  // card), so the settings page shows them and can take test photos. If the
  // camera fails, the file browser still works.
  liveSettings = defaultCameraSettings();
  settingsLoadedFromFile = loadCameraSettings(liveSettings);
  cameraReady = initCamera(liveSettings);
  if (!cameraReady) {
    Serial.println("[CAM] The file browser still works, but the camera settings page can't take photos.");
  }

  // Set up the BOOT button pin again now that the camera and SD card are
  // running, and print its level. (BOOT presses are still printed by the
  // button task in this mode, but they do nothing.)
  recheckBootButtonPin("After the camera + SD card started");

  // Network: the home WiFi first; if that doesn't work, the board's own network
  WiFi.setHostname(DEVICE_NAME);  // the name your router shows for the board (must come before WiFi.mode)
  WiFi.onEvent(onWifiDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  if (takeForceAccessPoint()) {
    // 'a' was typed in RECORDING mode: skip the home WiFi
    startAccessPoint("you typed 'a'");
  } else if (!wifiSecretsAreFilledIn()) {
    startAccessPoint("include/wifi_secrets.h is not filled in");
  } else {
    Serial.printf("[WIFI] Trying your home WiFi for up to %lu s (2.4 GHz networks only)...\n",
                  WIFI_CONNECT_TIMEOUT_MS / 1000);
    if (!connectToWifi()) {
      startAccessPoint("the home WiFi did not connect");
    }
  }
  lastWifiCheckMs = millis();

  startWebServer();
  printWebAddress();
}

void loopBrowserMode() {
  server.handleClient();       // answer a web browser, if one is asking for a page or file
  handleBrowserSerialInput();  // 'i' = web address, 'r' = RECORDING mode, 'a' = own network, 'b' = BOOT

  // "Return to recording mode" was pressed on the web page 1 s ago
  if (returnToRecordingRequested && millis() - returnRequestedAtMs >= 1000) {
    returnToRecordingMode();
  }

  // On the home WiFi, check the connection every 30 s. Short drops usually fix
  // themselves before then (the ESP32 reconnects automatically). If it is
  // still down, try once more, and if that fails too, switch to the board's
  // own network. (On the board's own network there is nothing to check.)
  if (networkMode == NETWORK_HOME_WIFI && millis() - lastWifiCheckMs >= WIFI_RETRY_INTERVAL_MS) {
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("\n[WIFI] Lost the home WiFi - trying again...");
      if (connectToWifi()) {
        printWebAddress();
      } else {
        switchToAccessPoint("the home WiFi was lost");
      }
    }
    lastWifiCheckMs = millis();
  }
  delay(2);
}
