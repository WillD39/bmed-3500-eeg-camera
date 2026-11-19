"""
calibration_math.py - the math of Calibration mode (no screens here, so it can
be tested on its own: python/tests/calibration_self_check.py).

The setup: function generator -> resistor attenuator -> one channel's amp
board (the analog front end, AFE) -> 10k/20k divider -> the XIAO's ADC pin.
Stage 7 streams the ADC pin voltage in mV, so for each measurement:

  1. input at the AFE (µV peak-to-peak) =
         generator Vpp x R_bottom / (R_top + R_bottom) x 1,000,000
  2. drop the first seconds (the AFE's ~0.45 Hz high-pass needs ~2 s to settle)
  3. AFE output (mV) = ADC mV / divider ratio            (undo the divider; our
                                                          boards have none: ratio 1.0)
  4. least-squares sine fit AT THE KNOWN test frequency f:
         AFE output ≈ a·sin(2π f t) + b·cos(2π f t) + c
     amplitude = √(a² + b²), output Vpp = 2 x amplitude, DC level = c,
     noise = RMS of what the fit doesn't explain (the residual)
     (t comes from the board's sample numbers, not the laptop clock)
  5. gain = output Vpp / input Vpp         gain in dB = 20 x log10(gain)
If any analysed ADC reading is near the rails (clipping), the sine is cut off,
so NO gain is computed.

The gain here is "electrodes -> AFE output, before the divider": the same
meaning as AMP_GAIN in include/hardware_config.h and CHANNEL_AMP_GAINS in
app_settings.py.
"""

from __future__ import annotations

import math

import numpy as np


# =============================================================================
#                                THE INPUT
# =============================================================================
def attenuator_ratio(r_top_ohms: float, r_bottom_ohms: float) -> float:
    """How much the resistor attenuator shrinks the generator's signal (100k/100: ~1/1001)."""
    return r_bottom_ohms / (r_top_ohms + r_bottom_ohms)


def input_uvpp(generator_vpp: float, r_top_ohms: float, r_bottom_ohms: float) -> float:
    """Peak-to-peak amplitude at the AFE input, in µV."""
    return generator_vpp * attenuator_ratio(r_top_ohms, r_bottom_ohms) * 1e6


def recording_seconds(duration_s: float, settle_s: float, freq_hz: float, min_cycles: float) -> float:
    """How long to record: the set duration, but at low frequencies at least
    min_cycles full cycles after the settle time (0.2 Hz: 2 + 5 / 0.2 = 27 s)."""
    return max(duration_s, settle_s + min_cycles / freq_hz)


# =============================================================================
#                              THE SINE FIT
# =============================================================================
def sine_fit(t: np.ndarray, y: np.ndarray, freq_hz: float) -> dict:
    """Least-squares fit of y ≈ a·sin(2πft) + b·cos(2πft) + c at a KNOWN frequency.
    Fitting sine AND cosine finds the amplitude whatever the phase; c is the DC level."""
    w = 2.0 * math.pi * freq_hz
    design = np.column_stack([np.sin(w * t), np.cos(w * t), np.ones_like(t)])
    (a, b, c), *_ = np.linalg.lstsq(design, y, rcond=None)
    fitted = design @ np.array([a, b, c])
    residual = y - fitted
    return {"a": float(a), "b": float(b), "offset": float(c), "amplitude": float(math.hypot(a, b)),
            "phase_rad": float(math.atan2(b, a)), "fitted": fitted,
            "residual_rms": float(np.sqrt(np.mean(residual ** 2)))}


def strongest_frequency(t: np.ndarray, y: np.ndarray, freq_hz: float, span: float = 0.03,
                        steps: int = 241) -> tuple[float, float]:
    """Checks the typed frequency: tries frequencies within ±3% of it (or ±3
    cycles over the recording, whichever is wider) and returns the one with
    the biggest fitted sine, and that amplitude."""
    duration = float(t[-1] - t[0]) if len(t) > 1 else 1.0
    half_width = max(span * freq_hz, 3.0 / max(duration, 1e-9))
    best_f, best_amplitude = freq_hz, -1.0
    for f in np.linspace(max(freq_hz - half_width, 1e-6), freq_hz + half_width, steps):
        amplitude = sine_fit(t, y, float(f))["amplitude"]
        if amplitude > best_amplitude:
            best_f, best_amplitude = float(f), amplitude
    return best_f, best_amplitude


# =============================================================================
#                            ONE MEASUREMENT
# =============================================================================
def analyze_measurement(rows: list, channel: int, freq_hz: float, input_uvpp_value: float,
                        divider_ratio: float, sample_rate_hz: float, settle_s: float,
                        clip_low_mv: float, clip_high_mv: float, bias_mv: float,
                        frequency_tolerance: float = 0.01, rate_tolerance: float = 0.02) -> dict:
    """rows: the capture, [(sample_index, host_seconds, ch1_mV, ch2_mV), ...] in ADC mV.
    channel: 0 = CH1, 1 = CH2. Returns every number Calibration mode shows."""
    index = np.array([r[0] for r in rows], dtype=np.float64)
    host = np.array([r[1] for r in rows], dtype=np.float64)
    adc = np.array([r[2 + channel] for r in rows], dtype=np.float64)
    t = (index - index[0]) / sample_rate_hz          # the board's own time (exact, from its timer)
    keep = t >= settle_s                              # 2. drop the settle time
    out = {"channel": channel, "freq_hz": freq_hz, "input_uvpp": input_uvpp_value, "samples": len(rows),
           "analysed_samples": int(np.sum(keep)), "lost_samples": int(index[-1] - index[0] + 1 - len(rows)),
           "warnings": []}

    # Sample rate measured with the laptop clock: samples / time (should be ~250)
    span_s = host[-1] - host[0]
    out["measured_rate_hz"] = float((len(rows) - 1) / span_s) if span_s > 0 else float("nan")
    if abs(out["measured_rate_hz"] / sample_rate_hz - 1.0) > rate_tolerance:
        out["warnings"].append(f"sample rate {out['measured_rate_hz']:.1f}/s, not {sample_rate_hz:g}/s")
    if out["lost_samples"]:
        out["warnings"].append(f"{out['lost_samples']} samples lost")

    if out["analysed_samples"] < 10:
        raise ValueError("Too few samples after the settle time: record longer.")
    t_keep, adc_keep = t[keep], adc[keep]

    # Clipping: any analysed reading near the ADC's rails
    clipped_count = int(np.sum((adc_keep <= clip_low_mv) | (adc_keep >= clip_high_mv)))
    out["clipped_samples"] = clipped_count
    out["clipped"] = clipped_count > 0

    afe_mv = adc_keep / divider_ratio                 # 3. undo the divider (1.0 = no divider)
    fit = sine_fit(t_keep, afe_mv, freq_hz)           # 4. sine fit at the known frequency
    out.update({
        "t": t_keep, "afe_mv": afe_mv, "fitted_mv": fit["fitted"],
        "output_mvpp": 2.0 * fit["amplitude"],
        "dc_mv": fit["offset"],
        "dc_offset_mv": fit["offset"] - bias_mv,
        "noise_mv_rms": fit["residual_rms"],
        "phase_deg": math.degrees(fit["phase_rad"]),
    })

    # Is the typed frequency right? (a 1% error loses a lot of amplitude over 8 s)
    best_f, best_amplitude = strongest_frequency(t_keep, afe_mv, freq_hz)
    out["strongest_freq_hz"] = best_f
    if best_amplitude > fit["amplitude"] * (1.0 + frequency_tolerance):
        out["warnings"].append(f"the signal looks like {best_f:.3g} Hz, not {freq_hz:g} Hz: check the generator")

    if out["clipped"]:
        out["gain"] = out["gain_db"] = out["noise_input_uv_rms"] = None
        out["warnings"].insert(0, "CLIPPED: lower the generator amplitude")
    else:
        out["gain"] = out["output_mvpp"] * 1000.0 / input_uvpp_value   # 5. (mV / µV) x 1000 = V/V
        out["gain_db"] = 20.0 * math.log10(out["gain"]) if out["gain"] > 0 else None
        out["noise_input_uv_rms"] = out["noise_mv_rms"] * 1000.0 / out["gain"] if out["gain"] > 0 else None
        if fit["amplitude"] < 3.0 * fit["residual_rms"]:
            out["warnings"].append("signal hardly above the noise: raise the generator amplitude")
    return out


# =============================================================================
#                 MANY MEASUREMENTS: GAINS + FREQUENCY RESPONSE
# =============================================================================
def same_frequency(a: float, b: float) -> bool:
    return abs(a - b) <= 1e-6 * max(abs(a), abs(b), 1.0)


def reference_gains(results: list, reference_hz: float) -> list:
    """Per channel [CH1, CH2]: the median gain of the unclipped measurements at
    the reference frequency (None if there are none), and how many were used."""
    out = []
    for channel in (0, 1):
        gains = [r["gain"] for r in results if r["channel"] == channel and r["gain"] is not None
                 and same_frequency(r["freq_hz"], reference_hz)]
        out.append({"gain": float(np.median(gains)) if gains else None, "count": len(gains)})
    return out


def _crossing(f1: float, d1: float, f2: float, d2: float, level: float) -> float:
    """Where the line from (log f1, d1) to (log f2, d2) crosses 'level' dB."""
    fraction = (level - d1) / (d2 - d1)
    return float(10 ** (math.log10(f1) + fraction * (math.log10(f2) - math.log10(f1))))


def frequency_response(results: list, reference_hz: float) -> dict:
    """Per channel: the median gain at each frequency, in dB relative to the gain
    at reference_hz, and the -3 dB cutoffs found by interpolating (straight
    lines in dB against log frequency) between the two points around -3 dB."""
    out = {}
    for channel in (0, 1):
        by_freq: dict[float, list] = {}
        for r in results:
            if r["channel"] == channel and r["gain"] is not None:
                key = next((f for f in by_freq if same_frequency(f, r["freq_hz"])), r["freq_hz"])
                by_freq.setdefault(key, []).append(r["gain"])
        if not by_freq:
            continue
        freqs = sorted(by_freq)
        gains = [float(np.median(by_freq[f])) for f in freqs]
        reference = next((g for f, g in zip(freqs, gains) if same_frequency(f, reference_hz)), None)
        entry = {"freqs": freqs, "gains": gains, "reference_gain": reference, "rel_db": None,
                 "low_cutoff_hz": None, "high_cutoff_hz": None}
        if reference:
            rel = [20.0 * math.log10(g / reference) for g in gains]
            entry["rel_db"] = rel
            ref_i = next(i for i, f in enumerate(freqs) if same_frequency(f, reference_hz))
            for i in range(ref_i, len(freqs) - 1):              # going up from the reference
                if rel[i] > -3.0 >= rel[i + 1]:
                    entry["high_cutoff_hz"] = _crossing(freqs[i], rel[i], freqs[i + 1], rel[i + 1], -3.0)
                    break
            for i in range(ref_i, 0, -1):                        # going down from the reference
                if rel[i] > -3.0 >= rel[i - 1]:
                    entry["low_cutoff_hz"] = _crossing(freqs[i], rel[i], freqs[i - 1], rel[i - 1], -3.0)
                    break
        out[channel] = entry
    return out
