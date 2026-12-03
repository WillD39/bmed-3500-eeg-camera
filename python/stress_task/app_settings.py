"""
app_settings.py - EVERY setting of the stress-study app, in one place.

Change the study, the signal checks, Capture mode or the gains HERE; the
other files only use these names:
    stress_task.py       the study screens (durations, task, debrief, folders)
    eeg_link.py          the board link (signal-check limits, timing)
    capture_mode.py /
    capture_features.py  Capture mode (labels, duration, bands, warm-up)
    calibration_mode.py /
    calibration_math.py  Calibration mode (duration, settle time, attenuator, sweep)

docs/07_settings_guide.md lists every setting with its safe range and what
breaks if it is wrong. Keep that file up to date when you change one.

Not here on purpose:
  * the analysis and model settings: python/analysis/settings.py
  * the board's hardware numbers (pins, sample rate, gain, divider, the amp
    boards' supply and resting level): include/hardware_config.h. The app
    reads the few it needs from that file (hardware_constant() below).
  * the SIMULATED board's fake signal sizes: the FakeEeg class in eeg_link.py
    (test data, not a study setting)
  * screen colors and fonts: the top of each screen file
"""

import json
import re
from pathlib import Path

PROJECT_FOLDER = Path(__file__).resolve().parents[2]  # the BMED3500_Project folder

# =============================================================================
#        THE BOARD'S HARDWARE NUMBERS (read from include/hardware_config.h)
# =============================================================================
# Hardware numbers live in ONE place: include/hardware_config.h (the firmware's
# file). Instead of copying them here, the app reads the ones it needs from it.
HARDWARE_CONFIG = PROJECT_FOLDER / "include" / "hardware_config.h"


def hardware_constant(name: str) -> float:
    """Reads 'const <type> NAME = <number>;' from include/hardware_config.h.
    Only real code lines count (a line starting with 'const'), never comments."""
    text = HARDWARE_CONFIG.read_text(encoding="utf-8")
    pattern = r"^\s*const\s+(?:unsigned\s+)?\w+\s+" + re.escape(name) + r"\s*=\s*(-?[0-9.]+)\s*;"
    match = re.search(pattern, text, re.MULTILINE)
    if not match:
        raise RuntimeError(f"{name} is not in {HARDWARE_CONFIG} (expected 'const float {name} = <number>;')")
    return float(match.group(1))


# The amp boards' output with no signal: half of their 3.3 V supply (~1650 mV).
# Calibration mode reports each channel's DC level against it.
AFE_BIAS_MV = hardware_constant("AFE_BIAS_MV")
AFE_SUPPLY_MV = hardware_constant("AFE_SUPPLY_MV")  # the amp output can't go outside 0 .. this
# The gain and divider the firmware is built with. A real board reports its own
# in its "info" line; these are used when it doesn't, and by the simulated board.
BOARD_AMP_GAIN = hardware_constant("AMP_GAIN")
_DIVIDER_R_TOP, _DIVIDER_R_BOTTOM = hardware_constant("DIVIDER_R_TOP_OHMS"), hardware_constant("DIVIDER_R_BOTTOM_OHMS")
BOARD_DIVIDER_RATIO = _DIVIDER_R_BOTTOM / (_DIVIDER_R_TOP + _DIVIDER_R_BOTTOM)  # 1.0 = no divider
ADC_MAX_MV = hardware_constant("ADC_MAX_MV")  # top of the ADC range

# =============================================================================
#                     THE STUDY SESSION (stress_task.py)
# =============================================================================

# ---- Durations, in seconds ----
BASELINE_S = 60             # eyes open, fixation cross
PRACTICE_S = 60             # practice arithmetic (measures the average response time; ~20-30
                            # answers in 1 min is enough, and the analysis doesn't use the practice EEG)
BLOCKS_PER_CONDITION = 5    # blocks in the easy condition, and again in the hard one
TASK_BLOCK_S = 30           # arithmetic in each block
REST_S = 20                 # rest after each block (after the stress rating)

# ---- Quick test (tick "Quick test" on the start screen: whole flow in ~3 minutes) ----
QUICK_BASELINE_S = 10
QUICK_PRACTICE_S = 30
QUICK_BLOCKS_PER_CONDITION = 2
QUICK_TASK_BLOCK_S = 10
QUICK_REST_S = 5

# ---- The task ----
CONDITION_ORDER = ("easy", "hard")  # to counterbalance, use ("hard", "easy") for half the participants
EASY_TIME_LIMIT_FACTOR = 3.0        # easy: time limit per question = 3 x average practice time
HARD_TIME_LIMIT_FACTOR = 0.9        # hard: 0.9 x average practice time
HARD_MIN_TIME_LIMIT_S = 1.0         # never less than this, even for a very fast participant
PRACTICE_TIME_LIMIT_S = 10.0        # practice: questions time out after this (not counted in the average)
DEFAULT_RT_S = 3.0                  # used if practice gave no usable response times
FEEDBACK_S = 0.7                    # how long feedback stays on screen before the next question
DIFFICULTY = {"practice": 2, "easy": 2, "hard": 2}  # question level per phase (1, 2 or 3, see arithmetic.py)

# The hard condition's performance bar shows a fake "average" that is always
# above the participant: at least FAKE_AVERAGE_MIN_PCT, and at least
# FAKE_AVERAGE_MARGIN_PCT points above the participant's own score.
FAKE_AVERAGE_MIN_PCT = 75
FAKE_AVERAGE_MARGIN_PCT = 15

# ---- Screen ----
PLOT_SECONDS = 5                # signal check: how much of each channel is shown
SHOW_OPERATOR_STATUS = True     # small grey EEG status line at the bottom of every screen
DEBRIEF_TEXT = ("Thank you for taking part. Please note: the \"average\" score shown during the "
                "timed blocks was not real, and the time limits and messages were designed to be "
                "stressful. Your actual performance is not being judged. The researcher will "
                "answer any questions you have.")

# Where the sessions are saved: <project folder>/data (git-ignored, never commit it!)
DATA_FOLDER = PROJECT_FOLDER / "data"

# =============================================================================
#                                   GAINS
# =============================================================================
# ---- Amp gain of each channel (electrodes -> amp output, before the voltage divider) ----
# Which gain the app uses for each channel, first match wins:
#   1. CHANNEL_AMP_GAINS below, if that channel's entry is not None (a manual override)
#   2. the gain Calibration mode saved in CALIBRATION_FILE ("Save gains")
#   3. the gain the board reports (AMP_GAIN in include/hardware_config.h, sent by Stage 7)
# Capture mode uses them for µV at the electrodes, and sessions save them in
# meta.json ("channel_amp_gains"). (The analysis and Stage 8 still use the
# board's single AMP_GAIN.) Normally leave this at (None, None) and calibrate.
CHANNEL_AMP_GAINS = (None, None)

# =============================================================================
#                   SIGNAL CHECKS + BOARD LINK (eeg_link.py)
# =============================================================================
STALL_SECONDS = 2.0         # no data for this long while recording = "stream_stalled"

# ---- Reconnect by itself when the board stops sending (eeg_link.py) ----
# The board has sometimes stopped sending in the middle of a session, with no
# error, until someone pressed RESET or restarted the app. Now the app does that:
#   - after STALL_SECONDS without data: "stream_stalled", and "start" is sent
#     again (every STALL_SECONDS while no data comes)
#   - after RECONNECT_AFTER_S without data: the USB port is closed and opened again
#   - still nothing: every RECONNECT_EVERY_S the board is reset (like its RESET
#     button, through the USB cable) and the port opened again, until data comes back
# The session goes on meanwhile. The missed time stays a hole in eeg.csv
# (missing sample_index values) and the analysis leaves it out.
AUTO_RECONNECT = True           # False = only send "start" again (the old behavior)
RECONNECT_AFTER_S = 5.0         # seconds without data before the first reopen
RECONNECT_EVERY_S = 6.0         # seconds between the later tries
RESET_BOARD_ON_RECONNECT = True # the tries after the first also reset the XIAO

FLUSH_EVERY_SECONDS = 0.5   # how often eeg.csv is pushed to the disk
RECENT_SECONDS = 10         # how much signal is kept in memory for the live plot

# ---- Signal-quality checks on the signal-check screen (mV at the ADC pin) ----
QUALITY_SECONDS = 2.0       # the checks look at the last 2 s of each channel
CLIP_LOW_MV = 100.0         # a reading below this = stuck at the bottom of the ADC range
CLIP_HIGH_MV = 3000.0       # a reading above this = at the top of the ADC range
FLAT_RMS_MV = 1.0           # less signal than this (RMS) = flat line, nothing connected / amp dead
LARGE_RMS_MV = 300.0        # more than this (RMS) = very large: movement, loose electrode, artifacts
LARGE_PEAK_TO_PEAK_MV = 2000.0
HUM_SHARE = 0.5             # 60 Hz is "strong" if it is more than half of the signal's power...
HUM_MIN_MV = 5.0            # ...and bigger than this (so tiny hum on a quiet signal isn't flagged)
LINE_FREQ_HZ = 60.0         # mains frequency (50 in Europe)

# =============================================================================
#              CAPTURE MODE (capture_mode.py, capture_features.py)
# =============================================================================
CAPTURE_DEFAULT_SECONDS = 10
CAPTURE_LABELS = ("off-head shorted", "saline sponge", "eyes open", "eyes closed", "blink", "jaw clench")
CAPTURE_FOLDER = PROJECT_FOLDER / "data_captures"  # git-ignored

# Several captures with one click (the "Captures" box): e.g. 20 x 10 s of
# "eyes closed" without touching the laptop while the electrodes are on.
CAPTURE_REPEAT_MAX = 100       # the most captures one click may start
CAPTURE_COUNTDOWN_S = 3        # a run of 2 or more starts after a 3-2-1 countdown (a single capture starts at once)
CAPTURE_REPEAT_GAP_S = 0.0     # pause between the captures of a run (0 = back to back; each still drops 1 s warm-up)
CAPTURE_BEEP = True            # a short beep on each countdown second and when the run ends (useful with eyes closed)

# Frequency bands for Capture mode. Low edge included, high edge excluded
# (8.0 Hz counts as alpha), like python/analysis. (The stress MODEL's bands are
# in python/analysis/settings.py; Capture mode's "total" 1 - 40 Hz is there too.)
CAPTURE_BANDS = {
    "delta": (1.0, 4.0),
    "theta": (4.0, 8.0),
    "alpha": (8.0, 13.0),
    "beta": (13.0, 30.0),
    "gamma": (30.0, 40.0),
}

# Recorded before each capture, filtered, then left out of the numbers: the
# 1 Hz high-pass needs about a second to settle after a signal starts.
CAPTURE_FILTER_WARMUP_S = 1.0

# (The time-domain features - RMS, peak-to-peak, ... - are a list of functions,
#  so they are in capture_features.py: TIME_DOMAIN_FEATURES.)

# =============================================================================
#            CALIBRATION MODE (calibration_mode.py, calibration_math.py)
# =============================================================================
# Measures each channel's amp gain: function generator -> resistor attenuator
# -> one channel's amp board, with NO person connected. docs/04_stress_app.md.
CALIBRATION_SECONDS = 10           # recording length of one measurement
CALIBRATION_SETTLE_S = 2           # the first 2 s are thrown away: the AFE's ~0.45 Hz high-pass settles
CALIBRATION_MIN_CYCLES = 5         # low frequencies record longer: at least 5 cycles after the settle time
CALIBRATION_DEFAULT_HZ = 10.0      # the test frequency the screen starts with
CALIBRATION_REFERENCE_HZ = 10.0    # "Save gains" uses the measurements at this frequency (median),
                                   # and the frequency response's -3 dB line is relative to it
CALIBRATION_SWEEP_HZ = (0.2, 0.5, 1, 2, 5, 10, 20, 30, 40, 50, 60, 80)  # the suggested sweep
CALIBRATION_R_TOP_OHMS = 100000.0  # attenuator: generator -> AFE input (default; editable on screen)
CALIBRATION_R_BOTTOM_OHMS = 100.0  # attenuator: AFE input -> generator ground (default; editable)
# (The DC offset is reported against AFE_BIAS_MV, read from hardware_config.h at the top.)
CALIBRATION_FREQUENCY_TOLERANCE = 0.01  # warn if a nearby frequency fits >1% better (wrong frequency typed)
CALIBRATION_RATE_TOLERANCE = 0.02       # warn if the measured sample rate is >2% off the board's 250/s
# (Clipping uses CLIP_LOW_MV / CLIP_HIGH_MV above: any analysed reading at or beyond them.)
CALIBRATION_FOLDER = PROJECT_FOLDER / "data_captures" / "calibration"   # sessions (git-ignored)
CALIBRATION_FILE = Path(__file__).resolve().parent / "calibration.json"  # the saved gains (git-ignored)


def calibrated_amp_gains(path: Path | None = None) -> tuple:
    """The per-channel gains Calibration mode saved ("Save gains"), as
    (CH1, CH2); None for a channel that was never calibrated."""
    try:
        data = json.loads(Path(path or CALIBRATION_FILE).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return (None, None)
    gains = []
    for key in ("ch1_amp_gain", "ch2_amp_gain"):
        value = data.get(key)
        gains.append(float(value) if isinstance(value, (int, float)) and value > 0 else None)
    return tuple(gains)


def resolve_channel_amp_gains(manual=CHANNEL_AMP_GAINS, calibrated=(None, None), board_gain=None) -> tuple:
    """Per channel: (gain, where it came from), using the order described at
    CHANNEL_AMP_GAINS: manual setting, then calibration.json, then the board."""
    out = []
    for manual_gain, calibrated_gain in zip(manual, calibrated):
        if manual_gain:
            out.append((float(manual_gain), "app_settings.CHANNEL_AMP_GAINS"))
        elif calibrated_gain:
            out.append((float(calibrated_gain), "calibration.json"))
        else:
            out.append((float(board_gain) if board_gain else None, "board AMP_GAIN"))
    return tuple(out)
