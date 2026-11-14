"""
signal_processing.py - turns ONE 4-second section of raw EEG into numbers.

This file is the "recipe" that the ESP32 (Stage 8) copies step by step, so
everything here is written plainly, with no hidden library magic in the parts
the board must match. For ONE section (1000 samples per channel):

  1. Convert:   ADC millivolts -> microvolts at the electrodes
                (divide by the total gain = amp gain x voltage-divider ratio).
  2. Check clipping on the RAW millivolts (readings near 0 or 3100 mV).
  3. Remove DC: subtract the section's average, so the signal sits around 0.
  4. Measure the 60 Hz hum (before any filter).
  5. Filter:    band-pass 1 - 40 Hz + 60 Hz notch = a chain of 5 "biquads".
                The filters START SETTLED at the first value: they act as if
                that value had been there forever, so there is no big jump
                ("start-up transient") at the beginning of the section.
  6. Check flat line (RMS) and blinks/movement (peak-to-peak) on the filtered signal.
  7. Welch power spectrum: three 2-s pieces (0-2, 1-3, 2-4 s), each with its
     average removed and a Hann window applied, then averaged.
  8. Band powers: add up the spectrum inside theta, alpha, beta and 1 - 40 Hz.
     Relative power = band / total (a share between 0 and 1).

The exact filter design (printed by `python -m analysis.self_check`):
  * High-pass 1 Hz, Butterworth order 4  -> 2 biquads (Q = 1.3066, then 0.5412)
  * Low-pass 40 Hz, Butterworth order 4  -> 2 biquads (Q = 1.3066, then 0.5412)
  * Notch 60 Hz, Q = 10                  -> 1 biquad
  Each biquad uses the "Audio EQ Cookbook" formulas (bilinear transform, the
  -3 dB point exactly at the cutoff) and runs as "transposed direct form II"
  in double precision - identical to src/stage6_eeg_test/bandpass_filter.h
  and notch_filter.h, and to scipy.signal.sosfilt.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np
from scipy import signal as sp_signal

from . import settings as S

# Quality problems, as bit flags (a section can have several at once).
# The ESP32 uses the same numbers, so a log line "quality=4" means the same thing.
QUALITY_CLIPPING = 1      # raw reading near the ADC limits
QUALITY_FLAT = 2          # filtered RMS too small (dead channel)
QUALITY_TOO_BIG = 4       # filtered peak-to-peak too large (blink / movement)
QUALITY_LINE_NOISE = 8    # strong 60 Hz hum
QUALITY_GAP = 16          # samples missing in the recording (Python only: the board never has gaps)
QUALITY_NAMES = {
    QUALITY_CLIPPING: "clipping",
    QUALITY_FLAT: "flat line",
    QUALITY_TOO_BIG: "too big (blink/movement)",
    QUALITY_LINE_NOISE: "strong 60 Hz",
    QUALITY_GAP: "missing samples",
}


def describe_quality(flags: int) -> str:
    """Turns quality flags into words, e.g. 5 -> 'clipping + too big (blink/movement)'."""
    if flags == 0:
        return "good"
    return " + ".join(name for bit, name in QUALITY_NAMES.items() if flags & bit)


# =============================================================================
#                                  FILTERS
# =============================================================================
def _cookbook_biquad(kind: str, cutoff_hz: float, q: float, fs: float) -> list[float]:
    """One 2nd-order filter step (biquad): [b0, b1, b2, a1, a2], already divided by a0.
    Same formulas as makeBiquad() in bandpass_filter.h and configure() in notch_filter.h."""
    w0 = 2.0 * math.pi * cutoff_hz / fs   # cutoff as an angle per sample
    cos_w0 = math.cos(w0)
    alpha = math.sin(w0) / (2.0 * q)
    a0 = 1.0 + alpha
    if kind == "highpass":
        b = [(1.0 + cos_w0) / 2.0, -(1.0 + cos_w0), (1.0 + cos_w0) / 2.0]
    elif kind == "lowpass":
        b = [(1.0 - cos_w0) / 2.0, (1.0 - cos_w0), (1.0 - cos_w0) / 2.0]
    elif kind == "notch":
        b = [1.0, -2.0 * cos_w0, 1.0]
    else:
        raise ValueError(kind)
    a1 = -2.0 * cos_w0
    a2 = 1.0 - alpha
    return [b[0] / a0, b[1] / a0, b[2] / a0, a1 / a0, a2 / a0]


def _butterworth_qs(order: int) -> list[float]:
    """The Q of each biquad in an even-order Butterworth filter:
    Q_k = 1 / (2 cos((N - 2k + 1) pi / (2N))), k = 1 .. N/2 (as in bandpass_filter.h)."""
    if order % 2:
        raise ValueError("Use an even filter order (each biquad = 2 orders)")
    return [1.0 / (2.0 * math.cos((order - 2 * k + 1) * math.pi / (2.0 * order)))
            for k in range(1, order // 2 + 1)]


def design_filter() -> np.ndarray:
    """The whole filter chain as rows of [b0, b1, b2, a1, a2] (one row per biquad),
    in the order the signal goes through them: high-pass, low-pass, notch."""
    fs = S.SAMPLE_RATE_HZ
    rows = []
    for q in _butterworth_qs(S.BANDPASS_ORDER):
        rows.append(_cookbook_biquad("highpass", S.BANDPASS_LOW_HZ, q, fs))
    for q in _butterworth_qs(S.BANDPASS_ORDER):
        rows.append(_cookbook_biquad("lowpass", S.BANDPASS_HIGH_HZ, q, fs))
    rows.append(_cookbook_biquad("notch", S.NOTCH_HZ, S.NOTCH_Q, fs))
    return np.array(rows, dtype=np.float64)


FILTER_SOS = design_filter()  # [b0, b1, b2, a1, a2] per biquad (5 biquads)


def settled_state(coefficients: np.ndarray, value: float) -> np.ndarray:
    """The filter memory (z1, z2 of every biquad) for an input that has been
    'value' forever. Same math as settleAt() in bandpass_filter.h.
    For the high-pass steps a constant gives 0 out, so the later steps start at 0."""
    state = np.zeros((len(coefficients), 2))
    x = value
    for i, (b0, b1, b2, a1, a2) in enumerate(coefficients):
        steady_gain = (b0 + b1 + b2) / (1.0 + a1 + a2)  # what this step does to a constant
        y = steady_gain * x
        z2 = b2 * x - a2 * y
        z1 = b1 * x - a1 * y + z2
        state[i] = (z1, z2)
        x = y  # the next step sees this step's output
    return state


def apply_filter(x: np.ndarray, coefficients: np.ndarray = FILTER_SOS) -> np.ndarray:
    """Filters one section (1-D array), starting settled at its first value.
    scipy's sosfilt runs the same 'transposed direct form II' steps as the ESP32:
        y = b0*x + z1;   z1 = b1*x - a1*y + z2;   z2 = b2*x - a2*y
    (self_check.py proves it gives the same numbers as a plain Python loop)."""
    sos = np.hstack([coefficients[:, :3], np.ones((len(coefficients), 1)), coefficients[:, 3:]])
    state = settled_state(coefficients, float(x[0]))
    y, _ = sp_signal.sosfilt(sos, x, zi=state)
    return y


def apply_filter_slow(x: np.ndarray, coefficients: np.ndarray = FILTER_SOS) -> np.ndarray:
    """The same filter as a plain loop (exactly what the ESP32 does). Only used to check apply_filter()."""
    state = settled_state(coefficients, float(x[0]))
    out = np.empty(len(x))
    for n, value in enumerate(x):
        for i, (b0, b1, b2, a1, a2) in enumerate(coefficients):
            z1, z2 = state[i]
            y = b0 * value + z1
            state[i, 0] = b1 * value - a1 * y + z2
            state[i, 1] = b2 * value - a2 * y
            value = y
        out[n] = value
    return out


# =============================================================================
#                              SPECTRUM (WELCH)
# =============================================================================
# "Periodic" Hann window: w[n] = 0.5 - 0.5 cos(2 pi n / 500), n = 0 .. 499.
# (This is what scipy.signal.welch uses for window="hann".)
HANN_WINDOW = 0.5 - 0.5 * np.cos(2.0 * np.pi * np.arange(S.WELCH_WINDOW_SAMPLES) / S.WELCH_WINDOW_SAMPLES)
FREQUENCIES_HZ = np.arange(S.WELCH_WINDOW_SAMPLES // 2 + 1) * S.FREQ_RESOLUTION_HZ  # 0, 0.5, ... 125 Hz


def band_bins(low_hz: float, high_hz: float) -> tuple[int, int]:
    """First and last frequency bin with low_hz <= frequency < high_hz.
    Bin k is at k x 0.5 Hz, e.g. alpha 8 - 13 Hz -> bins 16 .. 25 (8.0 .. 12.5 Hz)."""
    first = math.ceil(low_hz / S.FREQ_RESOLUTION_HZ - 1e-9)
    last = math.ceil(high_hz / S.FREQ_RESOLUTION_HZ - 1e-9) - 1
    return first, last


BAND_BINS = {name: band_bins(*edges) for name, edges in S.BANDS.items()}
TOTAL_BINS = band_bins(*S.TOTAL_BAND)


def welch_spectrum(filtered_uv: np.ndarray) -> np.ndarray:
    """Power spectral density (µV² per Hz) of one 4-s section, Welch method:
    three 2-s pieces starting at 0, 1 and 2 s, each with its own average removed
    ('constant detrend') and a Hann window, then the 3 spectra are averaged.
    Gives the same numbers as
        scipy.signal.welch(x, fs=250, window="hann", nperseg=500, noverlap=250)."""
    pieces = []
    for p in range(S.WELCH_PIECES):
        piece = filtered_uv[p * S.WELCH_STEP_SAMPLES: p * S.WELCH_STEP_SAMPLES + S.WELCH_WINDOW_SAMPLES]
        piece = piece - piece.mean()
        spectrum = np.fft.rfft(piece * HANN_WINDOW)
        pieces.append(np.abs(spectrum) ** 2)
    power = np.mean(pieces, axis=0)
    # Scale |X|² to µV²/Hz (one-sided). This scale is the same for every bin, so it
    # cancels out in the RELATIVE powers - the ESP32 doesn't need it.
    psd = power * 2.0 / (S.SAMPLE_RATE_HZ * np.sum(HANN_WINDOW ** 2))
    psd[0] /= 2.0   # DC and the top bin are not doubled
    psd[-1] /= 2.0
    return psd


def band_powers(psd: np.ndarray) -> dict[str, float]:
    """Absolute power (µV²) in each band and in 1 - 40 Hz: the sum of the spectrum bins x 0.5 Hz."""
    out = {name: float(np.sum(psd[a:b + 1]) * S.FREQ_RESOLUTION_HZ) for name, (a, b) in BAND_BINS.items()}
    a, b = TOTAL_BINS
    out["total"] = float(np.sum(psd[a:b + 1]) * S.FREQ_RESOLUTION_HZ)
    return out


# =============================================================================
#                         QUALITY + FEATURES FOR ONE SECTION
# =============================================================================
def line_noise_uv(x_uv: np.ndarray) -> float:
    """Size (amplitude, µV) of the 60 Hz hum in a section: one DFT bin at exactly
    60 Hz. 4 s holds exactly 240 cycles of 60 Hz, so a pure 60 Hz wave of size A gives A."""
    n = np.arange(len(x_uv))
    angle = 2.0 * np.pi * S.NOTCH_HZ * n / S.SAMPLE_RATE_HZ
    real = np.sum(x_uv * np.cos(angle))
    imag = np.sum(x_uv * np.sin(angle))
    return float(2.0 * math.hypot(real, imag) / len(x_uv))


@dataclass
class ChannelResult:
    quality: int                 # 0 = good, otherwise QUALITY_* bit flags
    clipped_samples: int
    rms_uv: float                # of the filtered signal
    peak_to_peak_uv: float       # of the filtered signal
    line_noise_uv: float         # 60 Hz amplitude before filtering
    powers: dict[str, float]     # absolute band powers (µV²)
    relative: dict[str, float]   # band / total
    filtered_uv: np.ndarray = field(repr=False)
    psd: np.ndarray = field(repr=False)


def process_channel(raw_mv: np.ndarray, uv_per_mv: float) -> ChannelResult:
    """Steps 1 - 8 (see the top of this file) for one channel of one section."""
    raw_mv = np.asarray(raw_mv, dtype=np.float64)
    quality = 0
    if np.any(np.isnan(raw_mv)):
        # Missing samples: can't filter across a hole. Fill with the average so the
        # numbers below still exist, but the section is rejected anyway.
        quality |= QUALITY_GAP
        raw_mv = np.where(np.isnan(raw_mv), np.nanmean(raw_mv) if np.any(~np.isnan(raw_mv)) else 0.0, raw_mv)

    clipped = int(np.sum((raw_mv <= S.CLIP_LOW_MV) | (raw_mv >= S.CLIP_HIGH_MV)))
    if clipped > 0:
        quality |= QUALITY_CLIPPING

    uv = raw_mv * uv_per_mv          # 1. millivolts at the ADC -> microvolts at the electrodes
    uv = uv - uv.mean()              # 3. remove DC
    hum = line_noise_uv(uv)          # 4. 60 Hz hum before the notch
    if hum > S.LINE_NOISE_MAX_UV:
        quality |= QUALITY_LINE_NOISE

    filtered = apply_filter(uv)      # 5. band-pass 1 - 40 Hz + 60 Hz notch
    rms = float(np.sqrt(np.mean(filtered ** 2)))
    ptp = float(filtered.max() - filtered.min())
    if rms < S.FLAT_RMS_MIN_UV:
        quality |= QUALITY_FLAT
    if ptp > S.PEAK_TO_PEAK_MAX_UV:
        quality |= QUALITY_TOO_BIG

    psd = welch_spectrum(filtered)   # 7. Welch
    powers = band_powers(psd)        # 8. band powers
    total = powers["total"]
    relative = {name: (powers[name] / total if total > 0 else float("nan")) for name in S.BANDS}
    return ChannelResult(quality, clipped, rms, ptp, hum, powers, relative, filtered, psd)


@dataclass
class SectionResult:
    quality: int                         # flags of both channels combined (0 = good)
    channels: list[ChannelResult]
    relative_features: np.ndarray        # the 6 relative powers, in settings.FEATURE_NAMES order


def process_section(raw_mv: np.ndarray, uv_per_mv: float) -> SectionResult:
    """raw_mv: array of shape (2, 1000) = Fp1 and Fp2 in ADC millivolts.
    Returns the quality flags and the 6 relative band powers."""
    channels = [process_channel(raw_mv[c], uv_per_mv) for c in range(len(S.CHANNEL_NAMES))]
    quality = 0
    for ch in channels:
        quality |= ch.quality
    features = np.array([ch.relative[band] for ch in channels for band in S.BANDS])
    return SectionResult(quality, channels, features)


def normalize(relative_features: np.ndarray, baseline_medians: np.ndarray) -> np.ndarray:
    """Step 7: compare with this person's own baseline: log(feature / baseline median).
    0 = same as baseline, positive = more than baseline, negative = less."""
    return np.log(relative_features / baseline_medians)


def predict_probability(normalized: np.ndarray, scaler_mean, scaler_std, coefficients, intercept) -> float:
    """The logistic regression model written out by hand (what the ESP32 does):
    z = (feature - mean) / std;  score = intercept + sum(coefficient x z);  p = 1 / (1 + e^-score)."""
    z = (np.asarray(normalized) - np.asarray(scaler_mean)) / np.asarray(scaler_std)
    score = float(intercept) + float(np.dot(np.asarray(coefficients), z))
    return 1.0 / (1.0 + math.exp(-score))
