"""
self_check.py - proves the analysis math does what it says, and that the
exported files agree with each other. Run it from the python/ folder:

    python -m analysis.self_check

It checks:
  1. the filter (scipy) gives the same numbers as a plain loop (= what the ESP32 runs)
  2. the filter design matches scipy's own Butterworth design, and prints the
     exact coefficients and how much each frequency is kept
  3. starting "settled" really means no start-up jump for a constant input
  4. our Welch spectrum equals scipy.signal.welch
  5. the 60 Hz meter reads the right size for a pure 60 Hz wave
  6. include/stress_model.h, models/stress_model.json and the test vector agree,
     and recomputing the test vector from its own raw numbers gives its
     expected features and probability (also with the raw numbers stored as
     float, the way the ESP32 stores them)
Prints PASS/FAIL for each and exits with code 1 if anything failed.
"""

from __future__ import annotations

import json
import re
import sys

import numpy as np
from scipy import signal as sp_signal

from . import settings as S
from .signal_processing import (BAND_BINS, FILTER_SOS, TOTAL_BINS, _butterworth_qs, apply_filter, apply_filter_slow,
                                line_noise_uv, normalize, predict_probability, process_section, welch_spectrum)

results = []


def check(ok: bool, text: str):
    results.append(bool(ok))
    print(("PASS  " if ok else "FAIL  ") + text)


def response_db(sos_rows: np.ndarray, freqs_hz) -> np.ndarray:
    sos = np.hstack([sos_rows[:, :3], np.ones((len(sos_rows), 1)), sos_rows[:, 3:]])
    _, h = sp_signal.sosfreqz(sos, worN=np.asarray(freqs_hz, dtype=float), fs=S.SAMPLE_RATE_HZ)
    return 20 * np.log10(np.maximum(np.abs(h), 1e-12))


def header_array(text: str, name: str) -> np.ndarray:
    """Reads the numbers of 'NAME[...] = { ... };' from a C++ header."""
    match = re.search(r"\b" + re.escape(name) + r"\b(\[[^\]]*\])*\s*=\s*\{(.*?)\};", text, re.S)
    if not match:
        raise KeyError(name)
    numbers = re.findall(r"[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?", match.group(2))
    return np.array([float(v) for v in numbers])


def header_value(text: str, name: str) -> float:
    match = re.search(r"\b" + re.escape(name) + r"\s*=\s*([-+0-9.eE]+)f?;", text)
    if not match:
        raise KeyError(name)
    return float(match.group(1))


def main():
    rng = np.random.default_rng(0)
    fs = S.SAMPLE_RATE_HZ

    # 1. scipy filter == plain loop -------------------------------------------------
    x = rng.normal(0, 20, S.SECTION_SAMPLES) + 50 * np.sin(2 * np.pi * 0.3 * np.arange(S.SECTION_SAMPLES) / fs)
    diff = np.max(np.abs(apply_filter(x) - apply_filter_slow(x)))
    check(diff < 1e-9, f"filter: scipy sosfilt and a plain loop agree (max difference {diff:.1e} uV)")

    # 2. design == scipy Butterworth --------------------------------------------------
    freqs = [0.25, 0.5, 1.0, 2.0, 4.0, 10.0, 20.0, 30.0, 40.0, 50.0, 55.0, 59.9, 60.0, 80.0]
    hp = sp_signal.butter(S.BANDPASS_ORDER, S.BANDPASS_LOW_HZ, "highpass", fs=fs, output="sos")
    lp = sp_signal.butter(S.BANDPASS_ORDER, S.BANDPASS_HIGH_HZ, "lowpass", fs=fs, output="sos")
    ours_bp = response_db(FILTER_SOS[:-1], freqs)
    scipy_bp = response_db(np.vstack([hp, lp])[:, [0, 1, 2, 4, 5]], freqs)
    diff = np.max(np.abs(ours_bp - scipy_bp))
    check(diff < 1e-6, f"band-pass design equals scipy.signal.butter (max difference {diff:.1e} dB)")
    total = response_db(FILTER_SOS, freqs)
    print("      biquads [b0, b1, b2, a1, a2]:")
    qs = _butterworth_qs(S.BANDPASS_ORDER)
    labels = ([f"high-pass {S.BANDPASS_LOW_HZ:g} Hz, Q {q:.4f}" for q in qs]
              + [f"low-pass {S.BANDPASS_HIGH_HZ:g} Hz, Q {q:.4f}" for q in qs]
              + [f"notch {S.NOTCH_HZ:g} Hz, Q {S.NOTCH_Q:g}"])
    for row, label in zip(FILTER_SOS, labels):
        print(f"        {label:<26} " + ", ".join(f"{v:+.10f}" for v in row))
    print("      whole chain, share of each frequency kept:")
    print("        " + "  ".join(f"{f:g} Hz {10 ** (db / 20):.3f}" for f, db in zip(freqs, total)))

    # 3. settled start -----------------------------------------------------------------
    const = np.full(S.SECTION_SAMPLES, 37.5)
    check(np.max(np.abs(apply_filter(const))) < 1e-9, "settled start: a constant input gives 0 out, no start-up jump")

    # 4. Welch == scipy ----------------------------------------------------------------
    y = apply_filter(x)
    f_ref, p_ref = sp_signal.welch(y, fs=fs, window="hann", nperseg=S.WELCH_WINDOW_SAMPLES,
                                   noverlap=S.WELCH_WINDOW_SAMPLES - S.WELCH_STEP_SAMPLES,
                                   detrend="constant", scaling="density")
    ours = welch_spectrum(y)
    rel = np.max(np.abs(ours - p_ref)) / np.max(p_ref)
    check(rel < 1e-12, f"Welch spectrum equals scipy.signal.welch (largest difference {rel:.1e} of the peak)")
    print(f"      bins: theta {BAND_BINS['theta']}, alpha {BAND_BINS['alpha']}, beta {BAND_BINS['beta']}, "
          f"total {TOTAL_BINS}  (bin k = k x {S.FREQ_RESOLUTION_HZ} Hz)")

    # 5. 60 Hz meter -------------------------------------------------------------------
    hum = 30.0 * np.sin(2 * np.pi * 60 * np.arange(S.SECTION_SAMPLES) / fs + 0.7) + rng.normal(0, 5, S.SECTION_SAMPLES)
    measured = line_noise_uv(hum - hum.mean())
    check(abs(measured - 30.0) < 1.0, f"60 Hz meter: a 30 uV hum reads {measured:.2f} uV")

    # 6. exported files ----------------------------------------------------------------
    if not S.MODEL_HEADER.exists() or not S.TESTVECTOR_HEADER.exists() or not S.MODEL_JSON.exists():
        print("SKIP  exported files not found - run  python -m analysis.run --data data_synthetic  first")
    else:
        model = json.loads(S.MODEL_JSON.read_text(encoding="utf-8"))
        h = S.MODEL_HEADER.read_text(encoding="utf-8")
        tv = S.TESTVECTOR_HEADER.read_text(encoding="utf-8")
        same = (np.allclose(header_array(h, "SCALER_MEAN"), model["scaler_mean"], rtol=0, atol=1e-15)
                and np.allclose(header_array(h, "SCALER_STD"), model["scaler_std"], rtol=0, atol=1e-15)
                and np.allclose(header_array(h, "COEFFICIENTS"), model["coefficients"], rtol=0, atol=1e-15)
                and abs(header_value(h, "INTERCEPT") - model["intercept"]) < 1e-15
                and np.allclose(header_array(h, "FILTER_SOS"), FILTER_SOS.ravel(), rtol=0, atol=1e-15))
        check(same, "stress_model.h and stress_model.json hold the same model and filter numbers")
        version_h = re.search(r'MODEL_VERSION = "([^"]+)"', h).group(1)
        version_tv = re.search(r'MODEL_VERSION = "([^"]+)"', tv).group(1)
        check(version_h == version_tv == model["model_version"], f"test vector made with this model ({version_h})")

        raw = header_array(tv, "RAW_MV").reshape(2, S.SECTION_SAMPLES)
        uv_per_mv = header_value(tv, "UV_PER_MV")
        medians = header_array(tv, "BASELINE_MEDIANS")
        expected_features = header_array(tv, "EXPECTED_FEATURES")
        expected_p = header_value(tv, "EXPECTED_PROBABILITY")
        # double: must match almost exactly. float: the board keeps RAW_MV as float, which
        # rounds the input a little (how much depends on the section), so use the same
        # tolerances as the board's own selftest - "would selftest pass on the ESP32?"
        for name, values, feature_tol, p_tol in (
                ("double", raw, 1e-6, 1e-6),
                ("float (as on the ESP32)", raw.astype(np.float32).astype(np.float64),
                 S.SELFTEST_FEATURE_TOLERANCE, S.SELFTEST_PROBABILITY_TOLERANCE)):
            result = process_section(values, uv_per_mv)
            features = normalize(result.relative_features, medians)
            p = predict_probability(features, model["scaler_mean"], model["scaler_std"],
                                    model["coefficients"], model["intercept"])
            df = np.max(np.abs(features - expected_features))
            check(result.quality == 0 and df < feature_tol and abs(p - expected_p) < p_tol,
                  f"test vector recomputed from RAW_MV as {name}: quality {result.quality}, "
                  f"max feature difference {df:.1e}, probability {p:.6f} vs {expected_p:.6f}")

    print()
    print("ALL PASSED" if all(results) else f"{results.count(False)} CHECK(S) FAILED")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
