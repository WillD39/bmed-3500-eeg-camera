# XIAO ESP32S3 Sense: Camera + SD Rolling Buffer

A PlatformIO project (Arduino framework) for the Seeed XIAO ESP32S3 Sense with its camera and microSD expansion board. It is built in stages. Each stage is a separate program, and you upload one at a time. Stage 5 is the main program: it combines Stages 3 and 4. Stage 6 is a separate test bench for the two EEG amplifier boards, used before they are connected to the camera code.

```
platformio.ini                      <- board settings + the line that picks the stage
include/camera_pins.h               <- official CAMERA_MODEL_XIAO_ESP32S3 pin map
include/wifi_secrets.h              <- your WiFi name + password (Stage 4, kept out of git)
include/wifi_secrets_example.h      <- template copy of wifi_secrets.h for teammates
src/stage1_sd_test/                 <- Stage 1: SD card write/read test
src/stage2_camera_test/             <- Stage 2: one photo -> /test.jpg
src/stage3_rolling_buffer/          <- Stage 3: rolling buffer + triggered events
src/stage4_wifi_files/              <- Stage 4: browse the SD card over WiFi
src/stage5_main/                    <- Stage 5: Stages 3 + 4 in one program, two modes
src/stage6_eeg_test/                <- Stage 6: test bench for the two EEG amp boards
```

## Before you start

1. Press the Sense expansion board firmly onto the XIAO. Check that the camera ribbon is clicked into its connector.
2. Format a microSD card as **FAT32**. Cards of 32 GB or smaller work best. Insert the card. Stages 1–4 need a card. Stage 5 also runs without one (see [Running without an SD card](#running-without-an-sd-card)), and Stage 6 never uses it.
3. Install the PlatformIO extension in VS Code, then open this folder.

## How to switch between stages

Only one stage is compiled at a time. You choose it with the last line of `platformio.ini`:

```ini
build_src_filter = +<stage1_sd_test/>
```

| To run…  | Set the line to                                |
|----------|------------------------------------------------|
| Stage 1  | `build_src_filter = +<stage1_sd_test/>`        |
| Stage 2  | `build_src_filter = +<stage2_camera_test/>`    |
| Stage 3  | `build_src_filter = +<stage3_rolling_buffer/>` |
| Stage 4  | `build_src_filter = +<stage4_wifi_files/>`     |
| Stage 5  | `build_src_filter = +<stage5_main/>`           |
| Stage 6  | `build_src_filter = +<stage6_eeg_test/>`       |

Then:

1. **Save** `platformio.ini`.
2. Click **Upload** (the → arrow in the blue PlatformIO bar at the bottom of VS Code).
3. Click **Serial Monitor** (the plug icon).

From a terminal, `pio run -t upload -t monitor` does steps 2 and 3 together.

> **Missed the start-up messages?** The XIAO uses native USB, so anything it prints before the monitor opens is lost. Each program waits about 1.5 s for you, but if you still miss the output:
> Stage 1: type `r` · Stage 2: type `r` · Stage 3: type `s` · Stage 4: type `i` · Stage 5: type `s` (RECORDING) or `i` (BROWSER) · Stage 6: type `h` · or press the **RESET** button.

---

## Stage 1: SD card test

This stage mounts the card, writes `/sd_test.txt`, reads it back, compares the two, and lists the files on the card.

A pass ends with:

```
[SD] Read-back text MATCHES what was written.
>>> SD TEST PASSED. You can move on to Stage 2.
```

Type `r` to run the test again.

## Stage 2: Camera test

This stage checks PSRAM, mounts the SD card, and starts the camera (JPEG, 640×480, quality 12, 2 frame buffers in PSRAM). It throws away 10 warm-up frames so the exposure can adjust, then saves one photo as **`/test.jpg`**. To confirm the save, it re-opens the file and checks its size.

A pass ends with:

```
[CAM] OK: camera started. Sensor = OV2640 (ID 0x26)
[CAM] Got a frame in 3 ms: 640 x 480 pixels, 24817 bytes
[SD] Verified: /test.jpg is 24817 bytes on the card.
>>> CAMERA TEST PASSED.
```

If it fails, the exact `esp_camera_init()` error code and name are printed, with a hint about what they mean. Type `r` to take another photo. To view `test.jpg`, put the card in your computer.

## Stage 3: Rolling buffer + triggered events

- The camera takes a photo every **2 s**. Only the **2 newest** photos are kept, in a ring buffer in PSRAM.
- **Trigger** an event by pressing the **BOOT** button or typing **`t`** in the Serial Monitor.
- Each event saves 4 photos:

  ```
  time ──────────[a]──────[b]────TRIGGER────[c]──────[d]──────────▶
                 2–4 s    0–2 s    before    0–2 s    2–4 s after
  ```

- For **10 s** after a trigger fires, new triggers are ignored. The Serial Monitor shows the time left.
- Type **`s`** at any time to see the status: session folder, photos taken, events, and free memory.

### What ends up on the SD card

Every power-up creates a new numbered folder:

```
/session_001/
    events.csv
    event_01_a.jpg   event_01_b.jpg   <- before the trigger
    event_01_c.jpg   event_01_d.jpg   <- after the trigger
    event_02_a.jpg   ...
/session_002/
    ...
```

`events.csv` has a header row, then one line per event. `trigger_ms` is `millis()` at the moment of the trigger, which is the time in milliseconds since power-up:

```
event,trigger_ms,file_a,file_b,file_c,file_d
1,53210,event_01_a.jpg,event_01_b.jpg,event_01_c.jpg,event_01_d.jpg
```

If a photo could not be saved, its column says `failed` instead of a filename. If you trigger within the first couple of seconds after power-up, there may not be 2 buffered photos yet; the missing ones say `none`.

### Settings you can change

All of these are at the top of `stage3_rolling_buffer.cpp`:

| Setting               | Default | Meaning                                      |
|-----------------------|---------|----------------------------------------------|
| `PHOTO_INTERVAL_MS`   | 2000    | Time between photos                          |
| `TRIGGER_COOLDOWN_MS` | 10000   | How long new triggers are ignored            |
| `RING_SIZE`           | 2       | Number of "before" photos kept               |
| `AFTER_PHOTOS`        | 2       | Number of "after" photos saved               |
| `PRINT_EVERY_PHOTO`   | true    | Set to `false` to turn off the `[PHOTO]` line printed every 2 s |

### Adding the EEG trigger later

The button and the Serial input do not touch the camera. All they do is drop a `TriggerMessage` (timestamp + float score) into a FreeRTOS queue, and the camera task reads from that queue. To let the EEG code fire an event, have it call the same function:

```cpp
if (eegScore > MY_THRESHOLD) {
  sendTrigger(eegScore, TRIGGER_FROM_EEG);
}
```

If you put the EEG code in its own `.cpp` file in the same folder, move the `TriggerSource` enum, the `TriggerMessage` struct, and a declaration `bool sendTrigger(float score, TriggerSource source);` into a small header file that both `.cpp` files `#include`.

Two rules to keep:

- **Only the camera task should use the SD card.** The SD library is not safe to use from two tasks at the same time. If the EEG code needs to log data, send it to the camera task (for example, through another queue) instead of writing to the card directly.
- If you ever trigger from an **interrupt handler**, use `xQueueSendFromISR` instead of `sendTrigger`.

## Stage 4: WiFi file browser

This stage turns the board into a small website for the SD card. From a phone or computer on the same WiFi, you can browse every folder and file on the card, view the photos, and download any file without taking the card out. The camera isn't used. The website is read-only, so it can't change or delete anything on the card.

### Step 1: Fill in your WiFi name and password

Open **`include/wifi_secrets.h`** and replace the two placeholders. Keep the quote marks:

```cpp
const char WIFI_SSID[]     = "YOUR_WIFI_NAME";      // your WiFi network name
const char WIFI_PASSWORD[] = "YOUR_WIFI_PASSWORD";  // your WiFi password
```

- Type both exactly as they are. Capital letters and spaces matter.
- **The ESP32 only works with 2.4 GHz WiFi.** If your router shows two networks, such as `MyWiFi` and `MyWiFi-5G`, use the one without `5G`. A router that uses one name for both bands is fine.
- Home WiFi and phone hotspots work. Networks that ask for a username as well as a password (eduroam, most campus WiFi) don't.
- `wifi_secrets.h` is listed in `.gitignore`, so your password stays out of git. A teammate who clones the project copies `include/wifi_secrets_example.h` to `include/wifi_secrets.h` and fills in their own.

Also attach the small antenna that came with the XIAO. It clicks onto the tiny round connector on the board. Without it, the WiFi range is very short.

### Step 2: Upload and get the address

Set the stage line in `platformio.ini` to `build_src_filter = +<stage4_wifi_files/>`, upload, and open the Serial Monitor. Once the board connects, it prints:

```
==============================================
 READY. On a phone or computer connected to the
 SAME WiFi ("MyWiFi"), open a web browser and go to:

     http://192.168.1.42
     http://eegcam.local   (if your device supports .local names)

 WiFi signal: -52 dBm (good)
 Type 'i' to show this address again.
==============================================
```

Your IP address will be different. Type `i` at any time to print it again.

### Step 3: Browse the card

Open either address in a web browser on a phone or computer connected to the **same** WiFi network.

- The first page shows the top folder of the card: `test.jpg`, `sd_test.txt`, and the `session_NNN` folders. Click a folder to open it. Click **↑ Up one folder** to go back. If you see a `System Volume Information` folder, Windows made it, and you can ignore it.
- Every file shows its size, and every `.jpg` has a small preview.
- Click a **photo** (its name or its preview) to view it full size.
- Click **Download** next to any file to save it. Clicking the name of any other file, such as `events.csv`, also downloads it.

A folder with hundreds of photos takes a few seconds to list, and the previews fill in a few at a time as you scroll. The card is read at 4 MHz, and each preview is the full-size photo shrunk by the browser. Setting `SHOW_THUMBNAILS` to `false` turns the previews off.

> **Privacy:** the page has no password. While Stage 4 is running, anyone on your WiFi network can view and download the files on the card.

### If WiFi doesn't connect

The Serial Monitor says what went wrong, then lists the networks the board can see. For example:

```
[WIFI] ERROR: could not connect to "MyWiFi" within 15 s.
[WIFI]   WiFi driver reason: 201 (NO_AP_FOUND)
[WIFI]   Meaning: NETWORK NOT FOUND.
...
[WIFI] The board can see 2 network(s) (2.4 GHz only):
          -48 dBm   MyWiFi-2.4G
          -71 dBm   NeighborNet
[WIFI] "MyWiFi" is NOT in the list. Check the spelling, and that it is a 2.4 GHz network.
```

| Message | What to check |
|---|---|
| `NETWORK NOT FOUND` | The spelling and capital letters of `WIFI_SSID`. The network must be 2.4 GHz, and the antenna must be attached. |
| `WRONG PASSWORD (most likely)` | `WIFI_PASSWORD`, including capital letters. |
| `security type does not match` | The network needs a username (eduroam, campus WiFi), or it has no password but `WIFI_PASSWORD` isn't `""`. |
| `STOPPED: Open include/wifi_secrets.h ...` | The placeholders haven't been replaced yet. |

The board tries again every 30 s. If you change `wifi_secrets.h`, upload again.

### Settings you can change

All of these are at the top of `stage4_wifi_files.cpp`:

| Setting                   | Default    | Meaning                                                  |
|---------------------------|------------|----------------------------------------------------------|
| `DEVICE_NAME`             | `"eegcam"` | The name in `http://eegcam.local`. Your router also lists the board under this name. |
| `SHOW_THUMBNAILS`         | true       | Set to `false` to show a camera symbol instead of photo previews. Big folders load faster. |
| `PRINT_EVERY_REQUEST`     | true       | Set to `false` to turn off the `[WEB]` line printed for each page or file sent |
| `WIFI_CONNECT_TIMEOUT_MS` | 15000      | How long each connection attempt waits before giving up |
| `WIFI_RETRY_INTERVAL_MS`  | 30000      | How often to try again while WiFi is down                |

## Stage 5: Recording + browser modes (main program)

Stage 5 puts Stage 3 and Stage 4 into one program with two modes. Only one mode runs at a time, so the SD card is never used by two tasks at once.

| Mode | What it does | WiFi |
|---|---|---|
| **RECORDING** (default) | Stage 3: a photo every 2 s into the ring buffer, and triggered events saved to the card | **OFF**, so the radio adds no noise to the EEG |
| **BROWSER** | Stage 4's file browser, plus a **Camera settings** page. Nothing is recorded. | ON |

For BROWSER mode on your home WiFi, fill in `include/wifi_secrets.h` ([Stage 4, Step 1](#step-1-fill-in-your-wifi-name-and-password)). Without it, the board makes its own WiFi network instead (see [WiFi networks](#wifi-networks-home-wifi-or-the-boards-own)). The first Stage 5 build downloads the ArduinoJson library, so it needs internet once.

```
src/stage5_main/
    stage5.h             <- shared: pins, modes, sendTrigger(), camera settings
    stage5_main.cpp      <- setup() + loop(): picks the mode, BOOT button, switching modes
    recording_mode.cpp   <- RECORDING mode (Stage 3)
    browser_mode.cpp     <- BROWSER mode (Stage 4 + camera settings page)
    camera.cpp           <- starts the camera, default settings, /camera_settings.json
```

### Switching modes

| From → to | How |
|---|---|
| RECORDING → BROWSER | Type `w` in the Serial Monitor at any time. It tries your home WiFi first. Type `a` instead to go straight to the board's own WiFi network. |
| BROWSER → RECORDING | Press the red **Return to recording mode** button at the top of any page, or type `r` in the Serial Monitor. |

- **At power-up the board starts recording right away.** There's nothing to press. Powering it from a computer, a phone charger or a power bank all work the same.
- The board saves the chosen mode in NVS (flash memory that survives a restart), then restarts into it. If an event is being saved when you type `w`, the board finishes it first.
- **A fresh power-up always starts in RECORDING mode**, even if BROWSER was the last mode. This also applies after the RESET button or a new upload. That way, WiFi can't come on by surprise next to the electrodes. To make BROWSER mode survive a power-off instead, set `POWER_UP_ALWAYS_RECORDS` to `false` in `stage5_main.cpp`.
- **Don't hold BOOT while plugging in or pressing RESET.** That puts the ESP32 into download mode instead of running the program.

Every start prints a banner with a **boot number** that goes up by 1 on every start-up (it's saved in NVS), plus the reason the chip gives for starting. The program can't see the RESET press itself, because RESET restarts the chip before any code runs. If you reopen the Serial Monitor and the boot number went up, the board restarted. A mode switch shows reset reason `SW`, and pressing RESET normally shows `POWERON`. Pressing RESET disconnects the Serial Monitor, so you may miss the banner. Type `s` and the status shows the boot number too.

Start-up looks like this:

```
==================================================
=====    BOARD STARTED (boot #12)    =====
==================================================
 Boot #12, reset reason 1 (POWERON = power-up, or the RESET button)
 Program: STAGE 5 - RECORDING + BROWSER MODES
 Uptime when this was printed: 2410 ms
==================================================
[BUTTON] At start-up: digitalRead(0) = 1 (HIGH = not pressed - correct)
[MODE] Current mode: RECORDING (WiFi OFF)
[MODE] Type 'w' at any time to switch to BROWSER mode (WiFi file browser),
       or 'a' to switch and use the board's own WiFi network (no home WiFi needed).

--------------- RECORDING MODE ---------------
[WIFI] WiFi is OFF (WiFi.getMode() = 0, 0 means off).
```

### RECORDING mode

This mode works exactly like Stage 3, with the same session folders, file names, `events.csv`, triggers (BOOT or `t`), and 10 s cooldown. The differences:

- WiFi is off the whole time.
- The camera starts with the settings saved in `/camera_settings.json` on the SD card. If that file doesn't exist, it uses indoor defaults. The Serial Monitor prints which settings it used.
- The camera warms up for 3 s before the first photo, so auto exposure and white balance have time to adjust.

Serial Monitor commands: `t` = trigger · `s` = status · `w` = switch to BROWSER mode · `a` = switch to BROWSER mode on the board's own WiFi network · `b` = BOOT button state.

### BROWSER mode

The Serial Monitor prints which network the board is on and the address to open. The menu at the top of every page has:

- **SD card files**: the Stage 4 file browser, plus red **Delete** buttons (see [Deleting photos](#deleting-photos)).
- **Camera settings**: tune the camera (see below).
- **Return to recording mode**: turns WiFi off and restarts in RECORDING mode.

Serial Monitor commands: `i` = show the address again · `r` = back to RECORDING mode · `a` = switch to the board's own WiFi network now · `b` = BOOT button state. BOOT presses are printed in this mode, but they do nothing.

### WiFi networks: home WiFi or the board's own

BROWSER mode uses one of two networks. The web pages are the same on both.

1. **Your home WiFi** (network mode `HOME WIFI`). The board tries the network in `include/wifi_secrets.h` for up to 10 s. If that works, open the address it prints, for example `http://192.168.1.42` or `http://eegcam.local`, on a phone or computer connected to the same WiFi.
2. **The board's own network** (network mode `ACCESS POINT`). If the home WiFi doesn't connect, or `wifi_secrets.h` isn't filled in, the board makes its own WiFi network:

   | | |
   |---|---|
   | WiFi name | `EEGCam` |
   | Password | `eegcam123` |
   | Address to open | **`http://192.168.4.1`** |

   On your phone or computer, join the WiFi `EEGCam` like any other network, then open `http://192.168.4.1` in a browser. Your phone may warn that this network has "no internet". Choose to stay connected anyway. If the page still won't load, turn off mobile data for a moment, because some phones send web pages over mobile data when the WiFi has no internet.

In the Serial Monitor, the access point looks like this:

```
[WIFI] Starting the board's own WiFi network, because the home WiFi did not connect...
[WIFI] OK: network mode: ACCESS POINT. WiFi name "EEGCam", address http://192.168.4.1
...
 BROWSER MODE - network mode: ACCESS POINT
 (the board made its OWN WiFi network)

  1. On your phone or computer, join the WiFi "EEGCam"
     Password: eegcam123
     If it says "no internet", choose to stay connected.
  2. Open a web browser and go to:   http://192.168.4.1
```

- **Skip the home WiFi:** type `a`. In RECORDING mode, `a` switches to BROWSER mode and goes straight to the board's own network, so you don't wait 10 s for the home WiFi to fail. In BROWSER mode, `a` switches from the home WiFi to the board's own network right away.
- **If the home WiFi drops** while you're browsing, the board tries to reconnect. If that fails, it switches to its own network by itself, and the Serial Monitor prints the new address.
- **The board's own network has no internet.** It only reaches the board. While your phone is on `EEGCam`, other apps won't work until you switch back to your normal WiFi.
- Anyone near the board who knows the password can open the pages while BROWSER mode is on. The name and password are `AP_NAME` and `AP_PASSWORD` at the top of `browser_mode.cpp`. The password must be at least 8 characters.

### Deleting photos

You can clean up the SD card from the web page, so you don't need a card reader. This only works in BROWSER mode, so nothing is being recorded while you delete.

- **One file or one folder:** press the red **Delete** next to it. Deleting a folder (for example `session_003`) deletes every photo and `events.csv` inside it.
- **Every session at once:** on the top folder page, press **Delete all session folders** at the bottom.

Each one asks "Are you sure?" first, because deleted files can't be brought back. Afterwards a green message at the top of the page says what was deleted. The `System Volume Information` folder has no Delete button.

If you delete `camera_settings.json`, the camera goes back to the default settings. If you delete every session folder, the next recording starts again at `session_001`.

### Tuning the camera

1. Switch to BROWSER mode and open **Camera settings**: the address the Serial Monitor prints, plus `/camera` (for example `http://eegcam.local/camera`, or `http://192.168.4.1/camera` on the board's own network).
2. Change the settings and press **Take test photo**. About 1 s later, a photo taken with those settings appears on the page. Nothing is saved yet.
3. When you like the photo, press **Save settings**. This writes `/camera_settings.json` to the SD card.
4. Press **Return to recording mode**. RECORDING mode now starts the camera with your saved settings.

**Reset to defaults** puts the default values back in the form. Press **Save settings** to keep them.

| Setting | What it does | Default |
|---|---|---|
| Frame size | QVGA 320×240, VGA 640×480, SVGA 800×600, XGA 1024×768 | VGA |
| JPEG quality | 5–40. **Lower** number = better quality, bigger files | 12 |
| Brightness, Contrast | 0 = normal | +1, 0 |
| Saturation | How strong the colors are | 0 |
| Auto exposure + AE level | AE level = how bright auto exposure aims for | on, +1 |
| Auto gain + Gain ceiling | Gain ceiling = how much auto gain may brighten a dark scene | on, 16x |
| Auto white balance + White balance mode | Removes the color tint of the light. Modes: Auto, Sunny, Cloudy, Office, Home | on, Auto |
| Lens correction | Brightens the darker corners | on |
| Flip upside down, Mirror left-right | | off |
| Manual exposure, Manual gain | Used only when auto exposure / auto gain is off | 300, 2 |

The slider ranges depend on the camera chip, and the page shows the right ones. For the OV3660: brightness and contrast −3 to 3, saturation −4 to 4, AE level −5 to 5. For the OV2640, they are all −2 to 2.

**Photos still dark or brownish?** Change one thing at a time and take a test photo after each:

1. Raise **AE level** (try +2 or +3).
2. Raise the **Gain ceiling** to 32x. Photos in dim rooms get brighter, but grainier.
3. If colors still look orange or brown, set **White balance mode** to Home (warm bulbs) or Office (white ceiling lights), or lower **Saturation** to −1 or −2.
4. More light in the room helps more than any setting.

`/camera_settings.json` is a plain text file, so you can also read or edit it on a computer. Values outside the allowed range are corrected, and missing values use the defaults. In it, `wb_mode` is a number: 0 Auto, 1 Sunny, 2 Cloudy, 3 Office, 4 Home.

```json
{
  "frame_size": "VGA",
  "jpeg_quality": 12,
  "brightness": 1,
  "auto_exposure": true,
  "ae_level": 1,
  ...
}
```

### Checking the BOOT button

The BOOT trigger never worked in Stage 3, so Stage 5 reports the button all the time, in every mode. A background task reads GPIO 0 every 5 ms, even while the rest of the program is busy, and prints every press and release:

```
[BUTTON] B pressed (count 3) -> sending trigger to the queue
[BUTTON] B released (held 180 ms)
```

The count starts again at 1 after every restart. Once RECORDING mode is running, a press sends a trigger, like Stage 3. At any other time (while the board is still starting up, or in BROWSER mode), a press is only printed, with `(no action right now)`.

Type **`b`** at any time to see what GPIO 0 reads right now. Hold BOOT down and type `b` to check that the board sees the press:

```
[BUTTON] GPIO 0 right now: digitalRead(0) = 0 = LOW = pressed. Presses so far: 3
[BUTTON] B has been held for 1240 ms.
```

`digitalRead(0)` is also printed at start-up, and again after the camera and SD card start.

| What you see | What it means |
|---|---|
| A `B pressed` and a `B released` line for every press | The button works. |
| No `B pressed` line, and `b` shows `1 = HIGH` while you hold BOOT | The press isn't reaching GPIO 0. Make sure you're pressing **B** (BOOT), not **R** (RESET). |
| `1` at start-up, but `0` after the camera and SD card started | Something pulls GPIO 0 low once the camera or SD card is running, even though Stage 5 sets the pin up again right before this reading. Re-seat the Sense board and check again. |
| `0` at start-up while you aren't pressing anything | Something is holding GPIO 0 low. A pin that's already low when the board starts doesn't count as a press. |

### Testing a trigger

You don't need the physiological signal to test the system. While RECORDING mode is running, either of these sends a test trigger through the same `sendTrigger()` function the signal will use:

- Type **`t`** in the Serial Monitor.
- Press and release **B** (BOOT) on the board.

You should see the `[TRIGGER]` and `[EVENT 01]` lines, four `[SD] Saved ... event_01_?.jpg` lines, and the `[CSV] Added to events.csv` line. After an event, new triggers are ignored for 10 s. To check the button itself, hold B down, type `b`, and press Enter. It should say `digitalRead(0) = 0 = LOW = pressed`.

To look at the saved photos, either put the SD card in your computer, or type `w` to switch to BROWSER mode and open the web address it prints.

### Running without an SD card

Stage 5 keeps running when there is no SD card, or when the card can't be read. Nothing is saved, but everything else works.

**RECORDING mode** prints this warning once at start-up, then carries on:

```
[SD] WARNING: No SD card: photos will NOT be saved, events will only print to Serial.
[SD]   Looking for a card every 10 s: insert one and saving starts by itself.
```

- The camera still takes a photo every 2 s into the ring buffer. Triggers (`t` or BOOT) and the 10 s cooldown work as usual.
- Each event is printed instead of saved: the trigger time, and the number and size of each photo. It ends with one summary line:

  ```
  [EVENT 01] NOT saved (no SD card). Trigger at 53210 ms | a: photo #25, 24817 bytes | b: photo #26, 25010 bytes | c: photo #27, 24990 bytes | d: photo #28, 25102 bytes
  ```

- The camera uses its default settings, because `/camera_settings.json` is kept on the card.
- Every 10 s the board looks for a card. When you push one in, it prints `[SD] SD card found! From now on, events are saved to /session_005`, and the next events are saved. Camera settings saved on that card are only used after you press RESET.
- If saving fails later, for example because the card was pulled out, the board prints the warning again and goes back to printing events and looking for a card. A card put back in gets a new session folder.
- Type `s`: while there is no card, the status has an `SD card` line that says `NONE`.
- The small orange LED blinks briefly every 10 s while the board looks for a card. This is normal: GPIO 21 is both the LED and the SD card's chip select.

**BROWSER mode**: the **SD card files** page shows **No SD card inserted** instead of the file list. The **Camera settings** page and **Take test photo** work as usual. **Save settings** answers "Can't save: no SD card inserted". The camera keeps using those settings until the board restarts, but RECORDING mode starts with the defaults. To use a card, push it in and reload the page.

**To test it with the card removed:**

1. Unplug USB, take the card out, plug USB back in, upload Stage 5 and open the Serial Monitor.
2. Check the start-up: the `[SD] WARNING: No SD card...` lines, `[CAM] No SD card - using the default camera settings.`, and `NO SD CARD: events are only printed here, NOT saved.` in the READY box. Then `[PHOTO]` lines every 2 s.
3. Wait 5 s (so the ring buffer has 2 photos), then type `t`. You should see `[EVENT 01] ACCEPTED, trigger at ... ms. No SD card...`, two `Before photo` lines with their sizes, two `After photo` lines over the next 4 s, and the `NOT saved (no SD card)` summary line. Type `s`: the `SD card` line says `NONE`.
4. If you have a card: push it in. Within 10 s you should see `[SD] OK: card mounted`, `[SD] Created folder /session_...` and `[SD] SD card found!`. Wait for the cooldown, type `t` again, and check for the `[SD] Saved ...` and `[CSV] Added to events.csv` lines. Then take the card out again.
5. Type `a` (BROWSER mode on the board's own network, so no home WiFi is needed). Join the WiFi `EEGCam` and open `http://192.168.4.1`. The page should say **No SD card inserted**. Open **Camera settings**, press **Take test photo** (a photo appears), then **Save settings** (the "Can't save" message appears).
6. Press **Return to recording mode**. The board restarts in RECORDING mode, still without a card.

### Adding the EEG code

The shared header already exists. Make a new `.cpp` file in `src/stage5_main/`, start it with `#include "stage5.h"`, and call:

```cpp
sendTrigger(eegScore, TRIGGER_FROM_EEG);
```

`sendTrigger()` and the queue are exactly the same as in Stage 3. In BROWSER mode there is no queue, so `sendTrigger()` returns `false` and nothing happens. Start the EEG code from `setupRecordingMode()` (for example, as its own FreeRTOS task) so that it only runs in RECORDING mode. The Stage 3 rules still apply: only the camera task writes to the SD card, and use `xQueueSendFromISR` from an interrupt handler.

### Settings you can change

| Setting | File | Default | Meaning |
|---|---|---|---|
| `POWER_UP_ALWAYS_RECORDS` | `stage5_main.cpp` | true | A fresh power-up always starts in RECORDING mode |
| `BUTTON_DEBOUNCE_MS` | `stage5_main.cpp` | 50 | A press or release must be steady this long to count |
| `SD_RETRY_INTERVAL_MS` | `recording_mode.cpp` | 10000 | With no SD card, RECORDING mode looks for one this often |
| `CAMERA_WARMUP_MS` | `camera.cpp` | 3000 | Frames are thrown away for this long after the camera starts |
| `defaultCameraSettings()` | `camera.cpp` | | The camera settings used when there's no `/camera_settings.json` |
| `TEST_PHOTO_SETTLE_MS` | `browser_mode.cpp` | 1000 | How long the camera adjusts before a test photo |
| `WIFI_CONNECT_TIMEOUT_MS` | `browser_mode.cpp` | 10000 | How long BROWSER mode tries the home WiFi before starting its own network |
| `AP_NAME`, `AP_PASSWORD` | `browser_mode.cpp` | `"EEGCam"`, `"eegcam123"` | The board's own WiFi network (the password must be at least 8 characters) |

The Stage 3 settings (`PHOTO_INTERVAL_MS` and the others) are at the top of `recording_mode.cpp`. The other Stage 4 settings (`DEVICE_NAME` and the others) are at the top of `browser_mode.cpp`.

## Stage 6: EEG amplifier test bench

This stage tests the two EEG amplifier boards on their own, before they are connected to the camera code. The camera, the SD card and WiFi aren't used, so the radio adds no noise, and the board works the same with or without an SD card. The first build downloads the arduinoFFT library, so it needs internet once.

- Channel 1 (**CH1**) is read on pin **A0** and channel 2 (**CH2**) on pin **A1**, 250 times per second each. A hardware timer sets the pace, so the samples are exactly 4 ms apart.
- Readings come from `analogReadMilliVolts()` with the 0–3.1 V range, so they are in millivolts at the ADC pin.
- Numbers "at the electrodes" (µV) are the ADC numbers divided by the **total gain**: 1990 (amp board) × 0.667 (divider) = **1327**. So 1 mV at the ADC is 0.75 µV at the electrodes.

### Wiring the two amp boards

Each amp board output goes to its pin through its own 10 kΩ / 20 kΩ voltage divider:

```
  Amp board 1 OUT ──[ 10 kΩ ]──┬──── A0 (D0) on the XIAO
                               │
                           [ 20 kΩ ]
                               │
  Amp board 1 GND ─────────────┴──── GND on the XIAO

  Amp board 2: the same, with its own 10 kΩ + 20 kΩ, to A1 (D1).
  Its GND goes to the same XIAO GND.
```

- **The 10 kΩ goes from the amp output to the pin, and the 20 kΩ from the pin to GND.** The pin then sees 20 / (10 + 20) = 0.667 of the amp output, so the amp's 2.5 V middle becomes about 1.67 V and the pin stays under about 3.1 V, the top of the ADC range. If the two resistors are swapped, the signal sits at 0.83 V and you lose range.
- **Never connect an amp output straight to A0 or A1.** More than about 3.6 V can damage the pin.
- **Connect the grounds.** The GND of both amp boards must be wired to a GND pin of the XIAO. The ADC measures each pin against the XIAO's GND, so without this wire the readings float, drift and pick up a lot of 60 Hz. If the amp boards get their power from the XIAO, this wire is already there.
- Keep the wires from the amp boards to the XIAO short, and away from the USB cable and the laptop charger.
- Optional: a 100 nF capacitor from each ADC pin to GND makes the readings steadier. Together with the divider it only filters out frequencies above about 240 Hz, so the EEG is not affected.
- If you use other resistors, change `DIVIDER_R_TOP_OHMS` and `DIVIDER_R_BOTTOM_OHMS` at the top of `stage6_eeg_test.cpp`. The divider ratio and the total gain are recalculated from them.
- **Safety:** while electrodes are on a person, run the laptop on battery with its charger unplugged, unless your amp boards have medical-grade isolation. This also removes a lot of 60 Hz noise.

### Running it

Set the stage line to `build_src_filter = +<stage6_eeg_test/>`, upload, and open the Serial Monitor. At start-up the program prints the first reading of each pin (with the amp boards connected, expect about 1670 mV), then the menu. **It prints nothing more until you type a command** (until you do, it prints a reminder every 15 s):

| Type | What it does |
|---|---|
| `p` | **PLOT** mode: both channels for a serial plotter, in mV, with the DC average subtracted |
| `f` | **FREQUENCY** mode: every 0.5 s, the band powers, beta/alpha ratio and peak frequency of the last 2 s |
| `n` | **NOISE TEST**: records 10 s, then prints the RMS noise |
| `x` | Stops the output |
| `g` | **FAKE SIGNAL** on/off: a 10 Hz sine + noise made in software instead of the pins |
| `s` | Switches the fake sine between 10 Hz and 20 Hz (and back) |
| `h` | Shows the menu again, with the measured sample rate, any lost samples, and the level of each pin |

### Testing the code without the amp boards (`g`)

Type **`g`**. The pins are no longer read. Instead, each channel gets a fake signal at the ADC: 1670 mV + a 10 Hz sine + 5 mV RMS of random noise. The sine is 30 mV on CH1 and 15 mV on CH2, which is 22.6 µV and 11.3 µV at the electrodes. Then type **`f`**. After 2 s, a table like this appears every 0.5 s:

```
[FREQ] 12.5 s | last 2.0 s of data | FAKE 10 Hz sine + noise
              delta    theta    alpha     beta    gamma  |  beta/alpha      peak
 CH1 uV^2      0.37     0.41   257.02     1.36     1.10  |        0.01   10.0 Hz
 CH1 rel         0%       0%      99%       1%       0%  |
 CH2 uV^2      0.24     0.87    63.90     2.40     0.89  |        0.04   10.0 Hz
 CH2 rel         0%       1%      94%       4%       1%  |
 CH1 check: DC 1670 mV (min 1628, max 1709), AC 21.9 mV RMS, 60 Hz = 0% of band total -> OK
 CH2 check: DC 1670 mV (min 1643, max 1695), AC 11.7 mV RMS, 60 Hz = 1% of band total -> OK
```

If the code works:

- **Alpha** is about **256 µV²** on CH1 and **64 µV²** on CH2 (a sine of A µV has a power of A²/2, and 22.6²/2 = 256), more than 90% relative, and the **peak is 10.0 Hz**. The numbers change a little every time, because the noise is random.
- Type **`s`**. Within 2 s the power moves to **beta**, the peak becomes **20.0 Hz**, and beta/alpha jumps from about 0.01 to several hundred. Type `s` again to go back to 10 Hz.
- Type **`n`**. The RMS noise should be about **21.8 mV** on CH1 and **11.7 mV** on CH2. The program prints these expected values under the result.
- Type **`p`** with Teleplot open (below): two sine waves, CH2 half the size of CH1.

Type **`g`** again to go back to the real pins. Every switch between real and fake throws away the stored 2 s of signal, so the frequency results start again after 2 s.

### Plot mode (`p`) with Teleplot

Install the VS Code extension **Teleplot** (by alexnesnes, ID `alexnesnes.teleplot`): open the Extensions panel (Ctrl+Shift+X), search for "Teleplot", and click Install.

1. **Close PlatformIO's Serial Monitor first.** Only one program can use the serial port at a time. Click in the monitor's terminal and press Ctrl+C, or click its trash-can icon.
2. Click **Teleplot** in the status bar at the bottom of VS Code (or press Ctrl+Shift+P and run "Start teleplot session").
3. At the top left of Teleplot, choose the XIAO's COM port and 115200, then press **Open**.
4. Type **`p`** in Teleplot's box for sending text to the board, and send it. Two graphs appear: `CH1_mV` and `CH2_mV`. To start plotting without typing anything, set `STARTUP_MODE` to `MODE_PLOT` instead.

Every line the board prints that starts with `>` (for example `>CH1_mV:12.34`) becomes a point on a graph. Other lines, such as the menu and warnings, appear in Teleplot's console. The graphs are in mV at the ADC pin. Each channel's DC average is subtracted (the steady level of about 1670 mV, averaged over about the last 2 s), so the signal is centered on 0.

**Before uploading again, or before opening the Serial Monitor, press Close in Teleplot.** While Teleplot has the port open, the upload can't use it.

To use the Arduino IDE's Serial Plotter instead, set `PLOT_FOR_TELEPLOT` to `false`. Each line then looks like `CH1_mV:12.34,CH2_mV:-5.67`.

### Frequency mode (`f`)

Every 0.5 s, the program takes the last 2 s of each channel (500 samples), subtracts the average, applies a Hann window, pads it with zeros to 512 points and runs an FFT. The FFT points are 250 / 512 = 0.49 Hz apart.

| Row | Meaning |
|---|---|
| `uV^2` | **Band power** at the electrodes: delta 0.5–4 Hz, theta 4–8, alpha 8–12, beta 12–30, gamma 30–40. Its square root is that band's RMS size in µV. |
| `rel` | **Relative power**: each band ÷ the five bands added together. The five add up to 100%. |
| `beta/alpha` | Beta power ÷ alpha power. It drops when alpha grows. |
| `peak` | The strongest frequency between 1 and 40 Hz, to about 0.1 Hz. |
| `check` | The DC level and the lowest and highest reading over the 2 s (mV at the ADC), the size of the signal once the DC is removed (`AC`, RMS), and the 58–62 Hz power as a percentage of the five bands. Then a verdict, below. |

| Verdict | What triggered it |
|---|---|
| `OK` | None of the problems below |
| `!! SATURATED HIGH` | A reading reached 3000 mV or more, the top of the ADC range |
| `!! AT 0 V` | A reading fell to 100 mV or less |
| `!! FLAT LINE` | Less than 3 mV RMS of signal: only the ADC's own noise |
| `!! STRONG 60 Hz NOISE` | More power at 58–62 Hz than in all five EEG bands together |

### Checking for alpha with eyes closed

Alpha is strongest at the back of the head (occipital electrodes).

1. Type **`f`**. The person sits still and relaxed.
2. Eyes **open** for about 20 s, then **closed** for about 20 s. Repeat a few times.
3. With eyes closed, within a few seconds, **alpha power goes up** (often several times higher), alpha `rel` goes up, **beta/alpha goes down**, and the **peak moves to 8–12 Hz** (usually near 10 Hz). When the eyes open, these go back.

In plot mode, the eyes-closed alpha looks like bursts of a regular wave, about 10 waves per second.

### Noise test (`n`)

The noise test records 10 s with the input held at a fixed voltage, then prints how much the readings still move. That movement is the noise.

1. Hold the input at a fixed voltage:
   - **ADC only:** disconnect the amp board, and connect the divider's input (the end of the 10 kΩ that normally goes to the amp) to a steady voltage. A 1.5 V AA battery (+ to the divider, − to GND) puts the pin at 1.0 V. The XIAO's 3V3 pin puts it at 2.2 V.
   - **Whole chain (amp + ADC):** keep the amp board connected and short its inputs together, as your amp design describes. The amp output then sits at its middle voltage, and the result shows the noise of the amp and the ADC together.
2. Type **`n`** and don't touch anything for 10 s.

```
========================== NOISE TEST RESULT ==========================
 10 s, 2500 samples per channel, source: REAL (pins A0 + A1), 1 ADC read(s) per sample
          ------------- at the ADC pin ------------ ---- at the electrodes ----
                average     RMS noise  peak-to-peak     RMS noise  peak-to-peak
 CH1 (A0)     1671.3 mV       1.82 mV       11.0 mV       1.37 uV       8.29 uV
 ...
```

(These numbers are only an example of the layout.)

- **RMS noise** is the typical size of the noise. **Peak-to-peak** is the highest reading minus the lowest.
- **At the electrodes** = at the ADC ÷ 1327. This is the smallest EEG signal the system can show. Scalp EEG is usually tens of µV, so you want the noise well below that.
- A slow drift during the 10 s also counts as noise.
- `analogReadMilliVolts()` returns whole millivolts, so the smallest step is 1 mV at the ADC (0.75 µV at the electrodes). To see whether averaging several ADC readings per sample helps, set `ADC_READS_PER_SAMPLE` to 4 or 8, upload, and run `n` again.
- After the test, the output stops so the result stays on the screen.

### What a good and a bad signal look like

**Good signal**

- Plot: an irregular, wavy line of roughly tens of mV (tens of µV at the electrodes). With eyes closed, bursts of a regular wave at about 10 per second.
- `f`: `check ... -> OK`, DC about 1670 mV, and the peak moving to 8–12 Hz with eyes closed.

**60 Hz (mains) noise**

- Plot: a thick, fuzzy band or a dense zigzag that hides the EEG. At 250 samples/s, one 60 Hz wave is only about 4 samples long, so it looks like fuzz rather than a smooth wave.
- `f`: `!! STRONG 60 Hz NOISE`, or a large `60 Hz = ...%` value.
- Usual causes: an electrode not touching the skin well (dry gel, hair), a missing reference or ground electrode, a missing GND wire between the boards, long loose electrode leads, the laptop charger plugged in, or power cords and lights nearby.
- Try: clean the skin and re-gel the electrodes, connect the reference electrode, unplug the laptop charger, twist the electrode leads together, and move away from power cords.
- **A 10 Hz peak that isn't alpha:** at 250 samples/s, mains noise at 240 Hz (4 × 60 Hz) shows up at exactly 10 Hz if the amp board's low-pass filter doesn't remove it. Real alpha comes and goes with eyes closed and open; this false peak doesn't. To check, set `SAMPLE_RATE_HZ` to 256: the false peak moves to 16 Hz, and real alpha stays near 10 Hz.

**Flat line**

- Plot: almost a straight line at 0, with only 1–2 mV of fuzz.
- `f`: `!! FLAT LINE`, or `!! AT 0 V`.
- Type `h` to see the level of each pin. **About 0 mV:** the amp output isn't reaching the pin (wrong pin, loose wire, divider not connected) or the amp board has no power. **About 1670 mV but flat:** the amp is powered but no signal gets through (inputs shorted, or a gain stage isn't working).

**Saturated at a rail**

- The channel's level is stuck at the top (about 3100 mV) or the bottom (0 mV) of the ADC range, or the waveform has flat, clipped tops or bottoms.
- In plot mode the DC average is subtracted, so a channel that stays stuck at a rail turns into a flat line at 0 after a few seconds. Use `f` (the `check` line) or `h` (the levels) to tell it apart from a dead channel.
- `f`: `!! SATURATED HIGH` or `!! AT 0 V`.
- Usual causes: the electrodes were just connected and the amp's filters haven't settled yet (wait 10–30 s), a loose electrode, big movements, or a wrong amp reference voltage (its middle should be 2.5 V, which is about 1.67 V at the pin).

**Other things you'll see**

- A slowly wandering line and a large delta power: movement, sweat, or an electrode slowly shifting. Some of this is normal. Sit still and check the electrode contact.
- Big spikes when the person blinks: eye-blink artifacts, normal in electrodes near the forehead.

### Settings you can change

All of these are at the top of `stage6_eeg_test.cpp`:

| Setting | Default | Meaning |
|---|---|---|
| `EEG_CH1_PIN`, `EEG_CH2_PIN` | `A0`, `A1` | The pins for channel 1 and channel 2 |
| `SAMPLE_RATE_HZ` | 250 | Samples per second, per channel |
| `ADC_READS_PER_SAMPLE` | 1 | ADC readings averaged into each sample |
| `DIVIDER_R_TOP_OHMS`, `DIVIDER_R_BOTTOM_OHMS` | 10000, 20000 | The divider resistors (amp output → pin, pin → GND) |
| `AMP_GAIN` | 1990 | Gain of one amp board. Total gain = `AMP_GAIN` × divider ratio |
| `PLOT_FOR_TELEPLOT` | true | `false` = Arduino IDE Serial Plotter format |
| `DC_AVERAGE_SECONDS` | 2.0 | How long the DC average (subtracted in plot mode) covers |
| `FFT_WINDOW_MS`, `FFT_EVERY_MS` | 2000, 500 | Analyze the last 2 s, every 0.5 s |
| `FFT_SIZE` | 512 | FFT points: a power of 2, at least the samples in the window |
| `BANDS` | delta … gamma | The band names and edges in Hz |
| `LINE_FREQ_HZ` | 60 | Mains frequency for the noise check (50 in Europe) |
| `FLAT_RMS_MV` | 3.0 | Less signal than this (mV RMS) counts as a flat line. Set it a little above what `n` measures with the amp inputs shorted. |
| `NOISE_TEST_SECONDS` | 10 | Length of the noise test |
| `FAKE_...` | | The fake signal: level, sine sizes, noise, and the two frequencies |
| `STARTUP_MODE` | `MODE_QUIET` | The mode at power-up. `MODE_PLOT` starts plotting right away. |

---

## Troubleshooting

| Problem | Fix |
|---|---|
| Upload fails / "No serial data received" / port not found | Put the board in bootloader mode: hold **BOOT**, press and release **RESET** (or plug in USB while holding BOOT), then release BOOT. Upload again, then press **RESET** to run the program. |
| Board doesn't start after holding BOOT | Holding BOOT while the board resets puts it in download mode. Only press BOOT as a trigger *after* the program is running. |
| `SD.begin() failed` (Stages 1–4) | Card not fully inserted, card not FAT32, or the Sense board isn't seated. Try another card. |
| Stage 5 says `No SD card` even though a card is inserted | Same checks as `SD.begin() failed`: push the card all the way in, check it is FAT32, re-seat the Sense board. Stage 5 keeps running meanwhile and finds the card within 10 s once it works. |
| `esp_camera_init() failed with error 0x105 (ESP_ERR_NOT_FOUND)` | The camera wasn't detected. Re-seat the camera ribbon and the Sense board, then unplug USB for 5 s. |
| `error 0x101 (ESP_ERR_NO_MEM)` / `PSRAM not found` | PSRAM isn't enabled. Check that `platformio.ini` still has `board_build.arduino.memory_type = qio_opi`. |
| Photos are upside down or mirrored | Uncomment `set_vflip` / `set_hmirror` in `initCamera()`. In Stage 5, tick **Flip upside down** / **Mirror left-right** on the Camera settings page instead. |
| Opening the monitor resets the board or it shows "waiting for download" | Add `monitor_rts = 0` and `monitor_dtr = 0` under the `[env:...]` section of `platformio.ini`. |
| Random "permission denied" / "file in use" build errors | The project is inside **OneDrive**, which can lock files in the `.pio` build folder. Pause OneDrive syncing while you build, or move the project to a folder outside OneDrive (for example `C:\projects\`). |
| The small orange LED flickers | Normal. GPIO 21 is both the SD card chip select and the user LED. |
| Stage 4: WiFi won't connect | Read the `[WIFI]` lines in the Serial Monitor. See [If WiFi doesn't connect](#if-wifi-doesnt-connect). |
| Stage 4: `http://eegcam.local` doesn't open | Use the IP address instead. Some Android phones and some Windows PCs don't support `.local` names. |
| Stage 4: the page won't load, even with the IP address | The phone or computer must be on the same WiFi as the board: not mobile data, and not a guest network. Turn off any VPN. Type `i` in the Serial Monitor to check the board is still connected and the IP address hasn't changed. |
| Stage 5: the Serial Monitor goes quiet after switching modes | Switching restarts the board. If the monitor lost the connection, close it and open it again, then type `s` (RECORDING) or `i` (BROWSER). |
| Stage 5 starts in RECORDING mode, but I chose BROWSER | Expected after a power-up, RESET, or upload (see `POWER_UP_ALWAYS_RECORDS`). Type `w` to switch. |
| Stage 5: BOOT doesn't trigger or switch modes | See [Checking the BOOT button](#checking-the-boot-button). |
| Stage 5: BROWSER mode always ends up on `EEGCam` instead of the home WiFi | Read the `[WIFI]` lines above the address. They say why the home WiFi failed (see [If WiFi doesn't connect](#if-wifi-doesnt-connect)). If it says `wifi_secrets.h still has the placeholder values`, fill that file in and upload again. |
| Stage 5: `http://192.168.4.1` won't open | Check your phone or computer is joined to the `EEGCam` WiFi (not your normal WiFi), and turn off mobile data for a moment. |
| Stage 5 build: `ArduinoJson.h: No such file or directory` | PlatformIO couldn't download the library. Connect to the internet and build again. |
| Stage 5: "Take test photo" fails | Read the `[CAM]` lines in the Serial Monitor. Try a smaller frame size or a higher JPEG quality number. |
| Stage 6 build: `arduinoFFT.h: No such file or directory` | PlatformIO couldn't download the library. Connect to the internet and build again. |
| Stage 6: upload fails, or Teleplot / the Serial Monitor can't open the port | Only one program can use the port. Press **Close** in Teleplot before uploading or opening the Serial Monitor, and close the Serial Monitor before opening Teleplot. |
| Stage 6: Teleplot shows no graphs | Type `p` (plot mode) in Teleplot's send box. Lines must start with `>`, so check that `PLOT_FOR_TELEPLOT` is `true`. |
| Stage 6: `[WARNING] ... sample(s) were thrown away` | Nothing was reading the output fast enough, usually because no Serial Monitor or Teleplot was open during plot mode. Open one, or type `x`. |
| Stage 6: a channel reads about 0 mV | See [Flat line](#what-a-good-and-a-bad-signal-look-like): check the wire from the amp output through the divider to A0/A1, the GND wire, and the amp board's power. |
