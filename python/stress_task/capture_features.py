"""
capture_features.py - the numbers Capture mode computes for each capture.

For each channel of a capture (ADC millivolts, e.g. 10 s = 2500 samples):

  1. ADC mV -> µV at the electrodes (multiply by uv_per_mv = 1000 / (amp gain x divider)),
     then subtract the capture's average (removes the DC level).
  2. 60 Hz hum: its size before any filtering (useful for noise tests).
  3. Filter exactly like python/analysis: band-pass 1-40 Hz (Butterworth, order 4
     per edge) + 60 Hz notch, starting "settled" at the first value. A capture
     starts with FILTER_WARMUP_S extra seconds that are filtered but NOT
     analysed: the 1 Hz high-pass needs about a second to settle after a
     signal starts, and that start-up wobble would inflate peak-to-peak.
  4. FREQUENCY DOMAIN, the same method as python/analysis: Welch spectrum with
     2-s Hann windows that start every 1 s (so they overlap by 1 s), each minus
     its own mean, averaged. For each band in BANDS: absolute power (µV²) and
     relative power (share of 1-40 Hz), plus the peak frequency (the biggest
     bin between 1 and 40 Hz).
  5. TIME DOMAIN, on the filtered signal: the features in TIME_DOMAIN_FEATURES.

To change the bands or the warm-up, edit CAPTURE_BANDS / CAPTURE_FILTER_WARMUP_S
in app_settings.py. To add, remove or change a time-domain feature, edit
TIME_DOMAIN_FEATURES below. Everything else (the table, captures.csv, the
chart) follows those lists.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

import numpy as np
from scipy import signal as sp_signal

# The analysis code lives in python/analysis: make it importable from here
_PYTHON_FOLDER = Path(__file__).resolve().parents[1]
if str(_PYTHON_FOLDER) not in sys.path:
    sys.path.insert(0, str(_PYTHON_FOLDER))

from analysis import settings as AS  # noqa: E402
from analysis.signal_processing import FILTER_SOS, apply_filter, band_bins, line_noise_uv  # noqa: E402

# ...and app_settings.py, which is in this folder
_THIS_FOLDER = Path(__file__).resolve().parent
if str(_THIS_FOLDER) not in sys.path:
    sys.path.insert(0, str(_THIS_FOLDER))
from app_settings import CAPTURE_BANDS, CAPTURE_FILTER_WARMUP_S  # noqa: E402

SAMPLE_RATE_HZ = AS.SAMPLE_RATE_HZ  # 250: the filter coefficients are made for this rate
FILTER_WARMUP_S = CAPTURE_FILTER_WARMUP_S  # recorded before each capture, filtered, then left out of the numbers

# =============================================================================
#            FREQUENCY BANDS (set in app_settings.py: CAPTURE_BANDS)
# =============================================================================
# Low edge included, high edge excluded (8.0 Hz counts as alpha), like python/analysis.
BANDS = CAPTURE_BANDS       # delta 1-4, theta 4-8, alpha 8-13, beta 13-30, gamma 30-40 Hz
TOTAL_BAND = AS.TOTAL_BAND  # (1, 40) Hz: "total power", and where the peak frequency is looked for


# =============================================================================
#                       TIME-DOMAIN FEATURES (change here)
# =============================================================================
# Each one is a function of x (the filtered signal in µV, one channel) and the sample rate.

def rms(x: np.ndarray, fs: float) -> float:
    """Root mean square: the typical size of the signal."""
    return float(np.sqrt(np.mean(x ** 2)))


def peak_to_peak(x: np.ndarray, fs: float) -> float:
    """Highest minus lowest value."""
    return float(np.max(x) - np.min(x))


def variance(x: np.ndarray, fs: float) -> float:
    """Average squared distance from the mean (RMS² once the mean is removed)."""
    return float(np.var(x))


def zero_crossing_rate(x: np.ndarray, fs: float) -> float:
    """How many times per second the signal crosses its mean (a 10 Hz sine: 20/s)."""
    above = (x - np.mean(x)) >= 0
    crossings = np.count_nonzero(above[1:] != above[:-1])
    return float(crossings * fs / len(x))


def hjorth_mobility(x: np.ndarray, fs: float) -> float:
    """Hjorth mobility = sqrt(var(dx) / var(x)), dx = sample-to-sample difference.
    Higher = faster signal. (mobility x sample rate / 2 pi is roughly its mean
    frequency in Hz: a 10 Hz sine at 250 samples/s gives 0.251.)"""
    var_x = np.var(x)
    return float(np.sqrt(np.var(np.diff(x)) / var_x)) if var_x > 0 else float("nan")


def hjorth_complexity(x: np.ndarray, fs: float) -> float:
    """Hjorth complexity = mobility(dx) / mobility(x). 1.0 for a pure sine;
    higher = less like a single sine (more mixed frequencies)."""
    mobility = hjorth_mobility(x, fs)
    return float(hjorth_mobility(np.diff(x), fs) / mobility) if mobility > 0 else float("nan")


TIME_DOMAIN_FEATURES = [
    # (column in captures.csv, name in the table, unit, function)
    ("rms_uv", "RMS", "µV", rms),
    ("ptp_uv", "Peak-to-peak", "µV", peak_to_peak),
    ("variance_uv2", "Variance", "µV²", variance),
    ("zero_crossings_per_s", "Zero crossings", "/s", zero_crossing_rate),
    ("hjorth_mobility", "Hjorth mobility", "", hjorth_mobility),
    ("hjorth_complexity", "Hjorth complexity", "", hjorth_complexity),
]


# =============================================================================
#                                THE COLUMNS
# =============================================================================
def feature_columns() -> list[str]:
    """Every feature column of captures.csv, in order."""
    return (["dc_mv", "hum_60hz_uv"]
            + [f"abs_{b}_uv2" for b in BANDS] + ["abs_total_uv2"]
            + [f"rel_{b}" for b in BANDS] + ["peak_hz"]
            + [column for column, _, _, _ in TIME_DOMAIN_FEATURES])


# =============================================================================
#                                THE MATH
# =============================================================================
def welch(filtered_uv: np.ndarray, fs: float = SAMPLE_RATE_HZ) -> tuple[np.ndarray, np.ndarray]:
    """Welch spectrum (µV²/Hz) with python/analysis's settings: 2-s Hann windows
    every 1 s, each minus its mean. (self_check.py shows this equals the
    analysis' own welch_spectrum.)"""
    return sp_signal.welch(filtered_uv, fs=fs, window="hann", nperseg=AS.WELCH_WINDOW_SAMPLES,
                           noverlap=AS.WELCH_WINDOW_SAMPLES - AS.WELCH_STEP_SAMPLES,
                           detrend="constant", scaling="density")


def analyze_channel(raw_mv: np.ndarray, uv_per_mv: float, fs: float = SAMPLE_RATE_HZ,
                    warmup_samples: int = 0) -> dict:
    """All features of one channel of one capture (see the top of this file).
    The first warmup_samples are filtered but left out of every number."""
    if fs != SAMPLE_RATE_HZ:
        raise ValueError(f"Capture mode expects {SAMPLE_RATE_HZ} samples/s (the board sends {fs}).")
    raw_mv = np.asarray(raw_mv, dtype=np.float64)
    if len(raw_mv) - warmup_samples < AS.WELCH_WINDOW_SAMPLES:
        raise ValueError(f"A capture needs at least {AS.WELCH_WINDOW_SAMPLES / fs:.0f} s of data.")
    uv = raw_mv * uv_per_mv
    uv = uv - np.mean(uv)
    filtered = apply_filter(uv, FILTER_SOS)[warmup_samples:]  # filter everything, keep the part after the warm-up
    out = {"dc_mv": float(np.mean(raw_mv[warmup_samples:]))}
    analyzed_uv = uv[warmup_samples:]
    out["hum_60hz_uv"] = line_noise_uv(analyzed_uv - np.mean(analyzed_uv))

    freqs, psd = welch(filtered, fs)
    df = freqs[1] - freqs[0]
    for name, (low, high) in BANDS.items():
        a, b = band_bins(low, high)
        out[f"abs_{name}_uv2"] = float(np.sum(psd[a:b + 1]) * df)
    a, b = band_bins(*TOTAL_BAND)
    total = float(np.sum(psd[a:b + 1]) * df)
    out["abs_total_uv2"] = total
    for name in BANDS:
        out[f"rel_{name}"] = out[f"abs_{name}_uv2"] / total if total > 0 else float("nan")
    out["peak_hz"] = float(freqs[a + int(np.argmax(psd[a:b + 1]))])

    for column, _, _, function in TIME_DOMAIN_FEATURES:
        out[column] = function(filtered, fs)
    out["_freqs"], out["_psd"] = freqs, psd  # (for plots; not saved in captures.csv)
    return out


def analyze_capture(raw_mv: np.ndarray, uv_per_mv, fs: float = SAMPLE_RATE_HZ,
                    warmup_samples: int = 0) -> list[dict]:
    """raw_mv: shape (2, n) = both channels in ADC mV. uv_per_mv: one number per channel."""
    return [analyze_channel(raw_mv[ch], uv_per_mv[ch], fs, warmup_samples) for ch in range(raw_mv.shape[0])]


def to_db(power: float, reference: float) -> float:
    """How much bigger 'power' is than 'reference', in decibels: 10 x log10(ratio).
    +10 dB = 10x the power (about 3.2x the amplitude), +3 dB = about 2x the power."""
    if power <= 0 or reference <= 0:
        return float("nan")
    return 10.0 * math.log10(power / reference)


def compare_to_reference(captures: list[dict], reference_label: str, channel: int) -> list[dict]:
    """Band power of every label relative to the reference label, in dB (= SNR per band).
    Repeated captures with the same label are averaged first (their absolute power).
    Returns one row per label: {"label", "captures", "<band>_db" ..., "total_db"}."""
    by_label: dict[str, list[dict]] = {}
    for cap in captures:
        by_label.setdefault(cap["label"], []).append(cap["channels"][channel])
    if reference_label not in by_label:
        return []

    def mean_power(items, key):
        return float(np.mean([item[key] for item in items]))

    ref = by_label[reference_label]
    rows = []
    for label, items in by_label.items():
        row = {"label": label, "captures": len(items), "is_reference": label == reference_label}
        for band in list(BANDS) + ["total"]:
            key = f"abs_{band}_uv2"
            row[f"{band}_db"] = to_db(mean_power(items, key), mean_power(ref, key))
        rows.append(row)
    rows.sort(key=lambda r: (not r["is_reference"], r["label"].lower()))
    return rows
