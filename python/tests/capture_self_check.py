"""
capture_self_check.py - checks Capture mode's numbers, no hardware needed.

Run it from the project folder (or let python/run_all_checks.py run it):
    python python/tests/capture_self_check.py

  1. Known signals with known answers: a 10 Hz sine of 20 µV must give
     RMS 14.1 µV, peak 10 Hz, ~all power in alpha, 20 zero crossings/s,
     Hjorth mobility 0.251 and complexity 1.0.
  2. The bands add up to the 1-40 Hz total, and the Welch spectrum equals
     python/analysis's own (same method).
  3. The simulated board, in real time (about 30 s): "shorted inputs",
     "eyes open" and "eyes closed" captures must look like a noise floor,
     normal EEG and EEG with strong alpha, and the dB comparison must show
     a big SNR.
Prints PASS/FAIL for each and exits with code 1 if anything failed.
"""

from __future__ import annotations

import sys
import time
from pathlib import Path

import numpy as np

# The app's files are in python/stress_task/
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "stress_task"))
import capture_features as cf  # noqa: E402
from app_settings import BOARD_AMP_GAIN, BOARD_DIVIDER_RATIO  # noqa: E402  (include/hardware_config.h)
from eeg_link import EegLink  # noqa: E402

results = []
CAPTURE_S = 8  # seconds per simulated capture (+ the warm-up second)


def check(ok: bool, text: str):
    results.append(bool(ok))
    print(("PASS  " if ok else "FAIL  ") + text)


def close(value, target, tolerance) -> bool:
    return abs(value - target) <= tolerance


def main():
    fs = cf.SAMPLE_RATE_HZ
    uv_per_mv = 1000.0 / (BOARD_AMP_GAIN * BOARD_DIVIDER_RATIO)  # the board's (the results are in µV either way)

    warmup = int(cf.FILTER_WARMUP_S * fs)  # like Capture mode: 1 s warm-up, then 10 s analysed

    # ---- 1. a known signal: 10 Hz sine, 20 µV amplitude, on a 1650 mV DC level ----
    t = np.arange(10 * fs + warmup) / fs
    raw_mv = 1650.0 + (20.0 * np.sin(2 * np.pi * 10.0 * t)) / uv_per_mv
    f = cf.analyze_channel(raw_mv, uv_per_mv, fs, warmup)
    print("10 Hz sine, 20 µV amplitude:")
    check(close(f["rms_uv"], 20 / np.sqrt(2), 0.3), f"RMS {f['rms_uv']:.2f} µV (expected 14.14)")
    check(close(f["ptp_uv"], 40.0, 1.5), f"peak-to-peak {f['ptp_uv']:.2f} µV (expected 40)")
    check(close(f["variance_uv2"], 200.0, 8.0), f"variance {f['variance_uv2']:.1f} µV² (expected 200)")
    check(close(f["peak_hz"], 10.0, 0.01), f"peak frequency {f['peak_hz']:.1f} Hz")
    check(f["rel_alpha"] > 0.95, f"relative alpha {100 * f['rel_alpha']:.1f} % (expected nearly 100)")
    check(close(f["zero_crossings_per_s"], 20.0, 0.3), f"zero crossings {f['zero_crossings_per_s']:.2f}/s (expected 20)")
    expected_mobility = 2 * np.sin(np.pi * 10.0 / fs)
    check(close(f["hjorth_mobility"], expected_mobility, 0.005),
          f"Hjorth mobility {f['hjorth_mobility']:.4f} (expected {expected_mobility:.4f})")
    check(close(f["hjorth_complexity"], 1.0, 0.05), f"Hjorth complexity {f['hjorth_complexity']:.3f} (expected 1.0)")
    check(close(f["dc_mv"], 1650.0, 0.01), f"DC level {f['dc_mv']:.2f} mV")

    # ---- 2. the method ----
    rng = np.random.default_rng(1)
    noise_mv = 1650.0 + rng.normal(0, 10.0, 10 * fs + warmup) / uv_per_mv
    g = cf.analyze_channel(noise_mv, uv_per_mv, fs, warmup)
    band_sum = sum(g[f"abs_{b}_uv2"] for b in cf.BANDS)
    check(close(band_sum / g["abs_total_uv2"], 1.0, 1e-12), "the 5 bands add up to the 1-40 Hz total")
    check(close(sum(g[f"rel_{b}"] for b in cf.BANDS), 1.0, 1e-12), "the relative powers add up to 100 %")
    from analysis.signal_processing import apply_filter, welch_spectrum
    section = apply_filter((noise_mv[:1000] - noise_mv[:1000].mean()) * uv_per_mv)
    _, psd = cf.welch(section)
    diff = np.max(np.abs(psd - welch_spectrum(section))) / np.max(psd)
    check(diff < 1e-12, f"Welch spectrum equals python/analysis's (difference {diff:.0e} of the peak)")

    # ---- 3. the simulated board, in real time ----
    print("Simulated board (real time, about 30 s):")
    link = EegLink(port=None, use_fake=True)
    link.connect()
    link.start_stream()
    captured = {}
    try:
        for mode in ("shorted", "normal", "eyes_closed"):
            link.set_sim_mode(mode)
            time.sleep(1.5)  # let the simulated signal settle into the new mode
            link.begin_capture(int(CAPTURE_S * fs) + warmup)
            deadline = time.perf_counter() + 15
            result = None
            while result is None and time.perf_counter() < deadline:
                time.sleep(0.1)
                result = link.take_capture()
            check(result is not None and result["lost"] == 0, f"captured {CAPTURE_S} s of '{mode}' with no lost samples")
            if result is None:
                return 1
            mv = np.array([[r[2] for r in result["rows"]], [r[3] for r in result["rows"]]])
            channels = cf.analyze_capture(mv, [uv_per_mv, uv_per_mv], fs, warmup)
            captured[mode] = {"label": mode, "channels": channels}
            print(f"      {mode:<12} Fp1: RMS {channels[0]['rms_uv']:6.2f} µV, alpha {100 * channels[0]['rel_alpha']:5.1f} %, "
                  f"peak {channels[0]['peak_hz']:4.1f} Hz, 60 Hz {channels[0]['hum_60hz_uv']:.2f} µV")
    finally:
        link.stop()
    s, o, c = (captured[m]["channels"][0] for m in ("shorted", "normal", "eyes_closed"))
    check(s["rms_uv"] < 1.5, f"shorted inputs: noise floor {s['rms_uv']:.2f} µV RMS (1-40 Hz)")
    check(o["rms_uv"] > 5.0, f"eyes open: {o['rms_uv']:.1f} µV RMS, well above the noise floor")
    # (The simulated alpha is random noise, so one capture's share of alpha varies a
    #  lot: compare with a small margin here; the dB check below is the precise test.)
    check(c["rel_alpha"] > o["rel_alpha"] + 0.05,
          f"eyes closed has more alpha: {100 * c['rel_alpha']:.0f} % vs {100 * o['rel_alpha']:.0f} % with eyes open")
    check(8.0 <= c["peak_hz"] < 13.0, f"eyes closed peak frequency {c['peak_hz']:.1f} Hz is in alpha")
    rows = {r["label"]: r for r in cf.compare_to_reference(list(captured.values()), "shorted", 0)}
    check(rows["eyes_closed"]["alpha_db"] > 20.0 and rows["shorted"]["alpha_db"] == 0.0,
          f"Compare: eyes closed alpha is {rows['eyes_closed']['alpha_db']:+.1f} dB above 'shorted' "
          f"(eyes open {rows['normal']['alpha_db']:+.1f} dB)")
    rows = {r["label"]: r for r in cf.compare_to_reference(list(captured.values()), "normal", 0)}
    check(rows["eyes_closed"]["alpha_db"] > 3.0,
          f"Compare: eyes closed vs eyes open alpha {rows['eyes_closed']['alpha_db']:+.1f} dB")

    print()
    print("ALL PASSED" if all(results) else f"{results.count(False)} CHECK(S) FAILED")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
