# include/

Headers shared by the firmware programs. PlatformIO puts this folder on the
include path of every environment, so `#include "hardware_config.h"` works
everywhere.

| File | Written by | What it is |
|---|---|---|
| `hardware_config.h` | hand | **The hardware in one place:** SD/BOOT/Trigger pins, EEG pins, sample rate, oversampling, the amp boards' supply and resting level, voltage divider (none on our boards), `AMP_GAIN`. Used by all four programs and the Stage 8 laptop test; the laptop app and `check_firmware` read their numbers from it. |
| `camera_pins.h` | hand (copied from Espressif) | The official camera pin map; included by `hardware_config.h` |
| `bandpass_filter.h` | hand | Butterworth band-pass / low-pass filter (Stages 6, 7, 8) |
| `notch_filter.h` | hand | 60 Hz notch filter (Stage 6) |
| `wifi_secrets_example.h` | hand | Template: copy it to `wifi_secrets.h` and fill in your WiFi |
| `wifi_secrets.h` | you | Your WiFi name and password. **Git-ignored**: never commit it |
| `stress_model.h` | **generated** by `python -m analysis.run` | The trained stress model and every number Stage 8 uses |
| `stress_model_testvector.h` | **generated** by `python -m analysis.run` | One 4-s section + Python's expected results, for Stage 8's `selftest` |

**Don't edit the generated files by hand.** Change `python/analysis/settings.py`,
rerun the analysis, then upload env:live_stress. Settings:
[docs/07_settings_guide.md](../docs/07_settings_guide.md).
