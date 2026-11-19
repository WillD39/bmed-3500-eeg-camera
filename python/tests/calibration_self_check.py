"""
calibration_self_check.py - checks Calibration mode's math, no hardware needed.

Run it from the project folder (or let python/run_all_checks.py run it):
    python python/tests/calibration_self_check.py

  1. The attenuator and the sine fit on a known signal: a 300 mV-peak sine
     on the amp's resting level (AFE_BIAS_MV, 1650 mV) must give exactly
     600 mVpp, that DC level, and its noise.
  2. The full suggested sweep (0.2 - 80 Hz, both channels) on the SIMULATED
     amp boards, fed straight from the simulator (fast): every gain within
     0.5% of the simulator's true gain, and the -3 dB cutoffs close to the
     true ones.
  3. Clipping is caught (no gain), a mistyped frequency is flagged, "Save
     gains" takes the median at 10 Hz, and the app picks the right gain per
     channel (manual setting > calibration.json > the board).
  4. One real-time measurement through the simulated board (about 5 s).
Prints PASS/FAIL for each and exits with code 1 if anything failed.
"""

from __future__ import annotations

import json
import math
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "stress_task"))  # the app's files
import calibration_math as cm  # noqa: E402
from app_settings import AFE_BIAS_MV, calibrated_amp_gains, resolve_channel_amp_gains  # noqa: E402
from eeg_link import EegLink, FakeEeg  # noqa: E402

results = []
FS = 250
DIVIDER = FakeEeg.CAL_DIVIDER  # the board's divider ratio (hardware_config.h; 1.0 = no divider)
BIAS = AFE_BIAS_MV             # the amp output's resting level (hardware_config.h; 1650 mV)


def check(ok: bool, text: str):
    results.append(bool(ok))
    print(("PASS  " if ok else "FAIL  ") + text)


def simulated_rows(fake: FakeEeg, seconds: float) -> list:
    """Samples straight from the simulator (no real-time wait), like a capture."""
    return [(i, i / FS, *fake.next_sample()) for i in range(int(round(seconds * FS)))]


def true_cutoff(channel_reference_hz: float, low: bool) -> float:
    """Where the simulated response is 3 dB below its value at the reference (bisection)."""
    target = abs(FakeEeg.cal_response(channel_reference_hz)) * 10 ** (-3 / 20)
    a, b = (0.01, channel_reference_hz) if low else (channel_reference_hz, 120.0)
    for _ in range(100):
        mid = math.sqrt(a * b)
        above = abs(FakeEeg.cal_response(mid)) > target
        if low:
            a, b = (a, mid) if above else (mid, b)
        else:
            a, b = (mid, b) if above else (a, mid)
    return math.sqrt(a * b)


def main():
    # ---- 1. the input, and the fit on a known signal ----
    check(abs(cm.input_uvpp(1.0, 100000, 100) - 999.0010) < 0.001,
          f"attenuator 100k / 100 ohm: 1 Vpp -> {cm.input_uvpp(1.0, 100000, 100):.3f} uVpp")
    check(abs(cm.recording_seconds(10, 2, 0.2, 5) - 27.0) < 1e-9 and cm.recording_seconds(10, 2, 10, 5) == 10,
          "low frequencies record longer: 0.2 Hz -> 27 s, 10 Hz -> 10 s")
    rng = np.random.default_rng(3)
    t = np.arange(2000) / FS
    afe = BIAS + 300 * np.sin(2 * np.pi * 7 * t + 1.1) + rng.normal(0, 2.0, len(t))
    rows = [(i, i / FS, afe[i] * DIVIDER, 1666.0) for i in range(len(t))]
    r = cm.analyze_measurement(rows, 0, 7.0, 600.0, DIVIDER, FS, 0.0, 100, 3000, BIAS)
    check(abs(r["output_mvpp"] - 600.0) < 1.0, f"sine fit: output {r['output_mvpp']:.2f} mVpp (true 600)")
    check(abs(r["dc_mv"] - BIAS) < 0.5 and abs(r["dc_offset_mv"]) < 0.5, f"DC {r['dc_mv']:.2f} mV (true {BIAS:g})")
    check(abs(r["noise_mv_rms"] - 2.0) < 0.2, f"residual noise {r['noise_mv_rms']:.2f} mV RMS (true 2.0)")
    check(abs(r["gain"] - 1000.0) < 2.0 and abs(r["gain_db"] - 60.0) < 0.02,
          f"gain {r['gain']:.1f} = {r['gain_db']:.2f} dB (true 1000 = 60 dB)")

    # ---- 2. the whole sweep on the simulated amp boards ----
    fake = FakeEeg(FS, seed=1)
    sweep = (0.2, 0.5, 1, 2, 5, 10, 20, 30, 40, 50, 60, 80)
    measured, worst = [], 0.0
    for channel in (0, 1):
        for f in sweep:
            vin = cm.input_uvpp(1.0, 100000, 100)
            fake.set_calibration(channel, f, vin)
            rows = simulated_rows(fake, cm.recording_seconds(10, 2, f, 5))
            r = cm.analyze_measurement(rows, channel, f, vin, DIVIDER, FS, 2.0, 100, 3000, BIAS)
            r["freq_hz"] = f
            measured.append(r)
            worst = max(worst, abs(r["gain"] / FakeEeg.cal_expected_gain(channel, f) - 1))
    check(worst < 0.005, f"24 simulated measurements (0.2 - 80 Hz, both channels): every gain within "
                         f"{100 * worst:.2f}% of the true gain")
    response = cm.frequency_response(measured, 10.0)
    for channel in (0, 1):
        e = response[channel]
        low, high = true_cutoff(10.0, True), true_cutoff(10.0, False)
        check(abs(e["low_cutoff_hz"] / low - 1) < 0.1 and abs(e["high_cutoff_hz"] / high - 1) < 0.05,
              f"CH{channel + 1} -3 dB cutoffs: {e['low_cutoff_hz']:.3f} Hz (true {low:.3f}), "
              f"{e['high_cutoff_hz']:.2f} Hz (true {high:.2f})")

    # ---- 3. clipping, a wrong frequency, Save gains, which gain is used ----
    fake.set_calibration(0, 10, cm.input_uvpp(6.0, 100000, 100))
    r = cm.analyze_measurement(simulated_rows(fake, 10), 0, 10, cm.input_uvpp(6.0, 100000, 100), DIVIDER, FS,
                               2.0, 100, 3000, BIAS)
    check(r["clipped"] and r["gain"] is None and "CLIPPED" in r["warnings"][0],
          f"6 Vpp clips the ADC ({r['clipped_samples']} samples): no gain, warning shown")
    fake.set_calibration(0, 10.2, cm.input_uvpp(1.0, 100000, 100))
    r = cm.analyze_measurement(simulated_rows(fake, 10), 0, 10.0, cm.input_uvpp(1.0, 100000, 100), DIVIDER, FS,
                               2.0, 100, 3000, BIAS)
    check(any("10.2 Hz" in w for w in r["warnings"]), f"10.2 Hz signal typed as 10 Hz is flagged: {r['warnings'][0]}")
    rows_for_save = [{"channel": 0, "freq_hz": 10.0, "gain": 1000.0}, {"channel": 0, "freq_hz": 10.0, "gain": 1010.0},
                     {"channel": 0, "freq_hz": 10.0, "gain": 990.0}, {"channel": 0, "freq_hz": 10.0, "gain": None},
                     {"channel": 0, "freq_hz": 20.0, "gain": 900.0}, {"channel": 1, "freq_hz": 40.0, "gain": 800.0}]
    refs = cm.reference_gains(rows_for_save, 10.0)
    check(refs[0] == {"gain": 1000.0, "count": 3} and refs[1] == {"gain": None, "count": 0},
          "Save gains: median of the unclipped 10 Hz rows per channel (other frequencies ignored)")
    folder = Path(tempfile.mkdtemp(prefix="calibration_check_"))
    (folder / "calibration.json").write_text(json.dumps({"ch1_amp_gain": 1012.5, "ch2_amp_gain": None}))
    calibrated = calibrated_amp_gains(folder / "calibration.json")
    check(calibrated == (1012.5, None) and calibrated_amp_gains(folder / "missing.json") == (None, None),
          f"calibration.json read: {calibrated}; missing file -> (None, None)")
    used = resolve_channel_amp_gains((None, None), calibrated, 1990.0)
    check(used == ((1012.5, "calibration.json"), (1990.0, "board AMP_GAIN")),
          f"gain per channel, no manual setting: {used}")
    used = resolve_channel_amp_gains((1500.0, None), calibrated, 1990.0)
    check(used[0] == (1500.0, "app_settings.CHANNEL_AMP_GAINS"), "a manual CHANNEL_AMP_GAINS entry wins")

    # ---- 4. one real-time measurement through the simulated board ----
    print("Simulated board, real time (about 5 s):")
    link = EegLink(port=None, use_fake=True)
    link.connect()
    link.start_stream()
    try:
        vin = cm.input_uvpp(1.0, 100000, 100)
        link.set_sim_calibration(1, 10.0, vin)
        time.sleep(0.3)
        link.begin_capture(5 * FS)
        result, deadline = None, time.perf_counter() + 15
        while result is None and time.perf_counter() < deadline:
            time.sleep(0.1)
            result = link.take_capture()
    finally:
        link.set_sim_mode("normal")
        link.stop()
    check(result is not None and result["lost"] == 0, "captured 5 s from the simulated board, nothing lost")
    if result is not None:
        r = cm.analyze_measurement(result["rows"], 1, 10.0, vin, float(link.info["divider_ratio"]), FS, 1.0,
                                   100, 3000, BIAS)
        expected = FakeEeg.cal_expected_gain(1, 10.0)
        check(abs(r["gain"] / expected - 1) < 0.01 and abs(r["measured_rate_hz"] - FS) < 0.05 * FS,
              f"CH2 at 10 Hz through the link: gain {r['gain']:.1f} (true {expected:.1f}), "
              f"measured rate {r['measured_rate_hz']:.1f}/s")

    print()
    print("ALL PASSED" if all(results) else f"{results.count(False)} CHECK(S) FAILED")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
