"""
settings.py - every number the stress analysis uses, in one place.

The ESP32 (Stage 8) must do EXACTLY the same steps with EXACTLY the same
numbers, so most of these are copied into include/stress_model.h when you
run the analysis. If you change one here, run the analysis again and
re-upload Stage 8, so the board and this code stay matched.
"""

from pathlib import Path

# -----------------------------------------------------------------------------
# Where things are
# -----------------------------------------------------------------------------
REPO_ROOT = Path(__file__).resolve().parents[2]       # the BMED3500_Project folder
DEFAULT_DATA_FOLDER = REPO_ROOT / "data"              # where the stress-task app saves sessions
SYNTHETIC_DATA_FOLDER = REPO_ROOT / "data_synthetic"  # where make_synthetic_data.py saves fake ones
RESULTS_FOLDER = REPO_ROOT / "analysis_results"       # reports and plots (gitignored)
MODEL_HEADER = REPO_ROOT / "include" / "stress_model.h"
TESTVECTOR_HEADER = REPO_ROOT / "include" / "stress_model_testvector.h"
MODEL_JSON = REPO_ROOT / "models" / "stress_model.json"

# -----------------------------------------------------------------------------
# The recording (must match Stage 7 / Stage 8 firmware)
# -----------------------------------------------------------------------------
SAMPLE_RATE_HZ = 250
CHANNEL_NAMES = ("Fp1", "Fp2")  # ch1 = A0 = Fp1 (left forehead), ch2 = A1 = Fp2 (right forehead)

# Sessions recorded with these EEG sources are practice runs, not real EEG,
# and are skipped unless you add --include-fake ("synthetic" and "real" are always used).
FAKE_EEG_SOURCES = ("simulated", "fake_on_board")

# -----------------------------------------------------------------------------
# Step 3: cutting the recording into sections
# -----------------------------------------------------------------------------
SECTION_SECONDS = 4
SECTION_SAMPLES = SECTION_SECONDS * SAMPLE_RATE_HZ  # 1000 samples

# A session needs at least this many good baseline sections, otherwise there is
# no reliable "normal" to compare against and the whole session is skipped.
MIN_BASELINE_SECTIONS = 5

# -----------------------------------------------------------------------------
# Step 2: filters (designed in signal_processing.py)
# -----------------------------------------------------------------------------
# Band-pass: Butterworth, order 4 on each edge = a 4th-order high-pass at 1 Hz
# followed by a 4th-order low-pass at 40 Hz (the same design as
# include/bandpass_filter.h with configure(250, 1, 40, 4)).
BANDPASS_LOW_HZ = 1.0
BANDPASS_HIGH_HZ = 40.0
BANDPASS_ORDER = 4
# Notch: removes mains hum (same design as include/notch_filter.h)
NOTCH_HZ = 60.0
NOTCH_Q = 10.0

# -----------------------------------------------------------------------------
# Step 5: Welch power spectrum
# -----------------------------------------------------------------------------
WELCH_WINDOW_SECONDS = 2  # each piece is 2 s long ...
WELCH_STEP_SECONDS = 1    # ... and starts 1 s after the previous one: 0-2, 1-3, 2-4 s
WELCH_WINDOW_SAMPLES = WELCH_WINDOW_SECONDS * SAMPLE_RATE_HZ  # 500
WELCH_STEP_SAMPLES = WELCH_STEP_SECONDS * SAMPLE_RATE_HZ      # 250
WELCH_PIECES = (SECTION_SAMPLES - WELCH_WINDOW_SAMPLES) // WELCH_STEP_SAMPLES + 1  # 3
FREQ_RESOLUTION_HZ = SAMPLE_RATE_HZ / WELCH_WINDOW_SAMPLES  # 0.5 Hz between frequency bins

# -----------------------------------------------------------------------------
# Step 6: frequency bands. Each band includes its low edge and EXCLUDES its
# high edge, so no frequency is counted in two bands (e.g. 8.0 Hz is alpha).
# -----------------------------------------------------------------------------
BANDS = {
    "theta": (4.0, 8.0),
    "alpha": (8.0, 13.0),
    "beta": (13.0, 30.0),
}
TOTAL_BAND = (1.0, 40.0)  # "total power" = everything from 1 Hz up to (not including) 40 Hz

# The 6 features, in this order everywhere (Python, the model file and the ESP32)
FEATURE_NAMES = [f"{ch}_{band}" for ch in CHANNEL_NAMES for band in BANDS]

# -----------------------------------------------------------------------------
# Step 4: throwing away bad sections. A section is rejected if EITHER channel
# fails ANY of these checks (so Fp1 and Fp2 always stay paired).
# -----------------------------------------------------------------------------
# Clipping: the ADC reads 0 - 3100 mV. Readings this close to the ends mean the
# amp output hit its limit (electrode came loose, big movement).
CLIP_LOW_MV = 100.0
CLIP_HIGH_MV = 3000.0
# Flat line: after filtering, real EEG always wiggles by several µV. Less than
# this (RMS = typical size) means a dead channel or a disconnected lead.
FLAT_RMS_MIN_UV = 1.0
# Too big: blinks and movement make huge swings at the forehead. Peak-to-peak
# (highest minus lowest value) of the filtered signal above this = rejected.
# 200 µV peak-to-peak is the same as the common "±100 µV" EEG rule.
PEAK_TO_PEAK_MAX_UV = 200.0
# Strong 60 Hz: the size (amplitude) of the 60 Hz hum BEFORE the notch filter.
# Lots of hum means poor electrode contact, even though the notch removes it.
LINE_NOISE_MAX_UV = 20.0

# -----------------------------------------------------------------------------
# Steps 8 - 10: labels and the model
# -----------------------------------------------------------------------------
LABEL_RULES = ("condition", "rating")  # default: condition (easy = 0, hard = 1)
DECISION_THRESHOLD = 0.5  # probability at or above this = "higher stress"
LOGISTIC_C = 1.0          # regularization strength (scikit-learn default; smaller = simpler model)
CLASS_WEIGHT = "balanced"  # count both classes equally even if one has more sections

# -----------------------------------------------------------------------------
# Step 11: the test vector for Stage 8's "selftest" command
# -----------------------------------------------------------------------------
# How close the ESP32 must get to Python's numbers for "selftest" to PASS.
# (The board does the spectrum in float, Python in double: differences are ~1e-6.)
# They are written into include/stress_model_testvector.h when the model is exported.
SELFTEST_FEATURE_TOLERANCE = 1e-3
SELFTEST_PROBABILITY_TOLERANCE = 1e-3
SELFTEST_FILTERED_TOLERANCE_UV = 1e-3
