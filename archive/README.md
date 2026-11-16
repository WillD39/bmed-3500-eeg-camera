# Archive

Old programs and notes that are **no longer used**, kept for reference. Nothing
here is built: PlatformIO only compiles the four programs in `src/` (see
`platformio.ini` and [docs/03_firmware.md](../docs/03_firmware.md)).

## The first four stages

The camera program was built in small steps. Each step became part of the
next, and all of them ended up in **Stage 5** (`src/stage5_main/`, `env:camera`),
which is also the camera half of **Stage 8** (`env:live_stress`).

| Folder | What it did | Replaced by |
|---|---|---|
| `stage1_sd_test/` | Mounted the microSD card, printed its size, wrote `/sd_test.txt`, read it back and listed the files. Serial `r` = run again. | Stages 5 and 8 mount and check the card themselves, and keep running without one. |
| `stage2_camera_test/` | Checked PSRAM, started the camera (VGA JPEG) and saved one photo as `/test.jpg`. Serial `r` = another photo. | Stage 5's BROWSER mode: the "Camera settings" page has a "Take test photo" button. |
| `stage3_rolling_buffer/` | A photo every 2 s into a 2-photo ring buffer in PSRAM; a trigger (BOOT or `t`) saved 2 photos before + 2 after, plus a line in `events.csv`, with a 10 s cooldown. | Stage 5's RECORDING mode (same design, plus camera settings and running without an SD card). |
| `stage4_wifi_files/` | Joined your WiFi (`include/wifi_secrets.h`) and served a read-only web page to browse and download the SD card's files (`http://eegcam.local`). | Stage 5's BROWSER mode (same pages, plus camera settings and the board's own WiFi network). |

**To run one again** (for example to test a new SD card on its own):

1. Copy its folder back into `src/`, e.g. `archive/stage1_sd_test/` → `src/stage1_sd_test/`.
2. Add an environment at the bottom of `platformio.ini`:
   ```ini
   [env:sd_test]
   build_src_filter = +<stage1_sd_test/>
   ```
3. Pick `env:sd_test` in the PlatformIO bar and upload.

They still use their own copies of the SD-card pins (written before
`include/hardware_config.h` existed). Those pins are the same.

## Notes

`notes/SUMMARY_FOR_WILL.md` and `notes/TODO_FOR_WILL.md` are the hand-off notes
written after the data-collection, analysis and Stage 8 work (November 2026).
Their open items now live in the docs:
[docs/08_testing_guide.md](../docs/08_testing_guide.md) ("Open items") and
[docs/07_settings_guide.md](../docs/07_settings_guide.md) (`AMP_GAIN`).
