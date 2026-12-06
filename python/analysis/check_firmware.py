"""
check_firmware.py - checks Stage 8's live stress detector WITHOUT a board.

Run it from the python/ folder:
    python -m analysis.check_firmware

Part A (always runs, Python only):
    Simulates what Stage 8 does with its FAKE signal ("fake" + "fake_stress on"):
    a 5 s countdown, a 60 s baseline, then one prediction per second, with
    3 high predictions in a row = trigger. It uses the Python analysis code and
    the exported model (models/stress_model.json), so it shows what to expect
    when you test the board with the fake signal.

Part B (needs a C++ compiler on the laptop):
    Compiles tools/stage8_host_test/stage8_host_test.cpp, which uses the very
    same C++ files as the ESP32 (stress_dsp.h, stress_detector.h, ...), then:
      1. runs the board's "selftest" on the laptop (vs. the test vector)
      2. runs the C++ detector on 3 minutes of the C++ fake signal, and
         recomputes every baseline section and prediction with Python from the
         same raw samples: the features, probabilities, quality flags and
         triggers must match.
    Compiler: g++ or clang++ if installed, otherwise "python -m ziglang c++"
    (one-time install:  pip install ziglang).
"""

from __future__ import annotations

import csv
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from scipy import signal as sp_signal

from . import settings as S
from .signal_processing import _butterworth_qs, _cookbook_biquad, normalize, predict_probability, process_section

HOST_TEST = S.REPO_ROOT / "tools" / "stage8_host_test" / "stage8_host_test.cpp"
STAGE8 = S.REPO_ROOT / "src" / "stage8_live_stress"
HARDWARE_CONFIG = S.REPO_ROOT / "include" / "hardware_config.h"
FS = S.SAMPLE_RATE_HZ


def firmware_constant(path: Path, name: str) -> float:
    """Reads 'const <type> NAME = <number>;' from a firmware file, so this check
    always uses the board's own settings (no copies here to keep in sync)."""
    match = re.search(r"\bconst\s+(?:unsigned\s+)?\w+\s+" + name + r"\s*=\s*([0-9.]+)", path.read_text(encoding="utf-8"))
    if not match:
        raise SystemExit(f"Could not find {name} in {path}")
    return float(match.group(1))


# The same settings as Stage 8: read from eeg_stress.cpp and include/hardware_config.h
COUNTDOWN_S = int(firmware_constant(STAGE8 / "eeg_stress.cpp", "COUNTDOWN_SECONDS"))
BASELINE_SECTIONS = int(firmware_constant(STAGE8 / "eeg_stress.cpp", "BASELINE_SECONDS")) // S.SECTION_SECONDS
TRIGGER_AFTER = int(firmware_constant(STAGE8 / "eeg_stress.cpp", "TRIGGER_AFTER_PREDICTIONS"))
_R_TOP = firmware_constant(HARDWARE_CONFIG, "DIVIDER_R_TOP_OHMS")
_R_BOTTOM = firmware_constant(HARDWARE_CONFIG, "DIVIDER_R_BOTTOM_OHMS")
UV_PER_MV_BOARD = 1000.0 / (firmware_constant(HARDWARE_CONFIG, "AMP_GAIN") * _R_BOTTOM / (_R_TOP + _R_BOTTOM))

results = []


def check(ok: bool, text: str):
    results.append(bool(ok))
    print(("PASS  " if ok else "FAIL  ") + text)


# =============================================================================
#            Stage 8's detector, written with the Python analysis code
# =============================================================================
def run_detector(raw_mv: np.ndarray, uv_per_mv: float, model: dict, n_samples: int | None = None) -> dict:
    """What stress_detector.h does, sample positions included:
    countdown (5 s), 15 baseline sections back to back, then a prediction on the
    newest 4 s every second. Returns every baseline section and prediction,
    keyed by the sample at which it happens (as in the C++ results file)."""
    n = raw_mv.shape[1] if n_samples is None else n_samples
    base_start = COUNTDOWN_S * FS
    out = {"baseline": [], "predictions": [], "medians": None, "failed": False}
    good = []
    for k in range(BASELINE_SECTIONS):
        end = base_start + (k + 1) * S.SECTION_SAMPLES - 1
        r = process_section(raw_mv[:, end - S.SECTION_SAMPLES + 1:end + 1], uv_per_mv)
        out["baseline"].append({"sample": end, "quality": r.quality, "relative": r.relative_features})
        if r.quality == 0:
            good.append(r.relative_features)
    if len(good) < S.MIN_BASELINE_SECTIONS:
        out["failed"] = True
        return out
    medians = np.median(np.array(good), axis=0)
    out["medians"] = medians
    live_start = base_start + BASELINE_SECTIONS * S.SECTION_SAMPLES
    in_a_row = 0
    end = live_start - 1 + FS
    while end < n:
        r = process_section(raw_mv[:, end - S.SECTION_SAMPLES + 1:end + 1], uv_per_mv)
        p = {"sample": end, "quality": r.quality, "relative": r.relative_features, "features": None,
             "probability": None, "trigger": False}
        if r.quality != 0:
            in_a_row = 0
        else:
            p["features"] = normalize(r.relative_features, medians)
            p["probability"] = predict_probability(p["features"], model["scaler_mean"], model["scaler_std"],
                                                   model["coefficients"], model["intercept"])
            in_a_row = in_a_row + 1 if p["probability"] >= model["decision_threshold"] else 0
            if in_a_row >= TRIGGER_AFTER:
                p["trigger"] = True
                p["in_a_row"] = in_a_row
                in_a_row = 0
        p.setdefault("in_a_row", in_a_row)
        out["predictions"].append(p)
        end += FS
    return out


# =============================================================================
#              Stage 8's fake signal (fake_eeg.h), in Python
# =============================================================================
def _bandpass_sos(low_hz, high_hz, order=2):
    rows = [_cookbook_biquad("highpass", low_hz, q, FS) for q in _butterworth_qs(order)]
    rows += [_cookbook_biquad("lowpass", high_hz, q, FS) for q in _butterworth_qs(order)]
    rows = np.array(rows)
    return np.hstack([rows[:, :3], np.ones((len(rows), 1)), rows[:, 3:]])


def _pink(white):
    """Paul Kellet's economy pink-noise filter (as in fake_eeg.h)."""
    p0 = sp_signal.lfilter([0.0990460], [1, -0.99765], white)
    p1 = sp_signal.lfilter([0.2965164], [1, -0.96300], white)
    p2 = sp_signal.lfilter([1.0526913], [1, -0.57000], white)
    return p0 + p1 + p2 + 0.1848 * white


def fake_eeg(stressed: np.ndarray, rng: np.random.Generator) -> np.ndarray:
    """mV at the ADC pins, like FakeEeg::make() (same sizes and filters)."""
    n = len(stressed)
    total_gain = 1000.0 / UV_PER_MV_BOARD
    alpha_sos, beta_sos = _bandpass_sos(8.5, 11.5), _bandpass_sos(15.0, 25.0)
    # scale each part to RMS 1 (the board measures this at start-up)
    test = rng.standard_normal((3, 6000))
    scale = [1 / np.std(_pink(test[0])[500:]), 1 / np.std(sp_signal.sosfilt(alpha_sos, test[1])[500:]),
             1 / np.std(sp_signal.sosfilt(beta_sos, test[2])[500:])]
    target_alpha = np.where(stressed, 0.5, 1.0)
    target_beta = np.where(stressed, 2.0, 1.0)
    alpha_gain = sp_signal.lfilter([0.02], [1, -0.98], target_alpha, zi=[0.98])[0]
    beta_gain = sp_signal.lfilter([0.02], [1, -0.98], target_beta, zi=[0.98])[0]
    out = np.zeros((2, n))
    for ch, dc in enumerate((1670.0, 1655.0)):
        w = rng.standard_normal((4, n))
        uv = (10.0 * scale[0] * _pink(w[0]) + 8.0 * alpha_gain * scale[1] * sp_signal.sosfilt(alpha_sos, w[1])
              + 3.0 * beta_gain * scale[2] * sp_signal.sosfilt(beta_sos, w[2]))
        out[ch] = np.clip(dc + uv * total_gain / 1000.0 + 1.0 * w[3], 0.0, 3100.0)
    return out


def summarize(predictions, stressed_at, label):
    """Prints probability and trigger counts for the relaxed and stressed parts."""
    rows = []
    for name, want in (("relaxed", False), ("stressed", True)):
        mine = [p for p in predictions if bool(stressed_at[p["sample"]]) == want]
        probs = [p["probability"] for p in mine if p["probability"] is not None]
        rows.append({
            "part": name, "predictions": len(mine), "poor": sum(p["probability"] is None for p in mine),
            "mean_p": float(np.mean(probs)) if probs else float("nan"),
            "high": sum(p >= 0.5 for p in probs), "triggers": sum(p["trigger"] for p in mine),
            "first_trigger_s": next(((p["sample"] - np.argmax(stressed_at)) / FS for p in mine if p["trigger"]), None),
        })
    print(f"      {label}:")
    for r in rows:
        first = (f", first trigger {r['first_trigger_s']:.0f} s after the stress started"
                 if r["part"] == "stressed" and r["first_trigger_s"] is not None else "")
        print(f"        {r['part']:<9} {r['predictions']:>3} predictions ({r['poor']} poor signal), "
              f"mean p = {r['mean_p']:.2f}, {r['high']} at/above 0.5, {r['triggers']} trigger(s){first}")
    return {r["part"]: r for r in rows}


# =============================================================================
#                              Part B helpers
# =============================================================================
def find_compiler() -> list[str] | None:
    for name in ("g++", "clang++"):
        path = shutil.which(name)
        if path:
            return [path]
    try:
        import ziglang  # noqa: F401  (pip install ziglang)
        return [sys.executable, "-m", "ziglang", "c++"]
    except ImportError:
        return None


def read_results(path: Path) -> dict:
    out = {"baseline": [], "predictions": [], "medians": None}
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            rel = np.array([float(row[f"rel_{n}"]) for n in S.FEATURE_NAMES])
            item = {"sample": int(row["sample"]), "quality": int(row["quality"]), "relative": rel}
            if row["type"] == "baseline_section":
                out["baseline"].append(item)
            elif row["type"] == "baseline_medians":
                out["medians"] = rel
            else:
                if row["probability"]:
                    item["features"] = np.array([float(row[f"feat_{n}"]) for n in S.FEATURE_NAMES])
                    item["probability"] = float(row["probability"])
                else:
                    item["features"], item["probability"] = None, None
                item["trigger"] = row["trigger"] == "1"
                out["predictions"].append(item)
    return out


def part_b(model: dict):
    print("\nPart B: Stage 8's C++ code, compiled on this laptop")
    compiler = find_compiler()
    if compiler is None:
        print("SKIP  no C++ compiler found. Install one with:   pip install ziglang")
        print("      then run this again (it uses  python -m ziglang c++).")
        return
    work = Path(tempfile.mkdtemp(prefix="stage8_host_"))
    exe = work / ("stage8_host_test.exe" if sys.platform == "win32" else "stage8_host_test")
    cmd = compiler + ["-std=gnu++17", "-O2", "-Wall", "-I", str(S.REPO_ROOT / "include"), "-I", str(STAGE8),
                      str(HOST_TEST), "-o", str(exe)]
    build = subprocess.run(cmd, capture_output=True, text=True)
    check(build.returncode == 0, f"compiled the Stage 8 stress code with {' '.join(compiler[:3])}")
    if build.returncode != 0:
        print(build.stdout + build.stderr)
        return

    # 1. selftest
    run = subprocess.run([str(exe), "selftest"], capture_output=True, text=True)
    print("      " + run.stdout.strip().replace("\n", "\n      "))
    check(run.returncode == 0, "the board's selftest code PASSES on the laptop (C++ vs. Python test vector)")

    # 2. live run on the C++ fake signal, recomputed with Python
    raw_csv, results_csv = work / "raw.csv", work / "results.csv"
    run = subprocess.run([str(exe), "live", str(raw_csv), str(results_csv)], capture_output=True, text=True)
    check(run.returncode == 0, f"C++ live run: {run.stdout.strip()}")
    if run.returncode != 0:
        return
    uv_per_mv = float(raw_csv.read_text().splitlines()[0].split("=")[1])
    data = np.loadtxt(raw_csv, delimiter=",", skiprows=2)
    raw = data[:, 1:3].T.astype(np.float32).astype(np.float64)  # exactly the C++ float samples
    stressed_at = data[:, 3].astype(bool)
    cpp = read_results(results_csv)
    py = run_detector(raw, uv_per_mv, model)
    check(not py["failed"] and cpp["medians"] is not None, "both found a good baseline")
    if py["failed"] or cpp["medians"] is None:
        return
    same_positions = ([b["sample"] for b in cpp["baseline"]] == [b["sample"] for b in py["baseline"]]
                      and [p["sample"] for p in cpp["predictions"]] == [p["sample"] for p in py["predictions"]])
    check(same_positions, f"same section positions: {len(cpp['baseline'])} baseline sections, "
                          f"{len(cpp['predictions'])} predictions")
    if not same_positions:
        return
    base_diff = max(float(np.max(np.abs(a["relative"] - b["relative"]))) for a, b in zip(cpp["baseline"], py["baseline"]))
    median_diff = float(np.max(np.abs(cpp["medians"] - py["medians"])))
    quality_same = all(a["quality"] == b["quality"] for a, b in zip(cpp["baseline"] + cpp["predictions"],
                                                                     py["baseline"] + py["predictions"]))
    feat_diffs = [float(np.max(np.abs(a["features"] - b["features"])))
                  for a, b in zip(cpp["predictions"], py["predictions"]) if a["features"] is not None and b["features"] is not None]
    prob_diffs = [abs(a["probability"] - b["probability"])
                  for a, b in zip(cpp["predictions"], py["predictions"]) if a["probability"] is not None and b["probability"] is not None]
    triggers_same = [p["trigger"] for p in cpp["predictions"]] == [p["trigger"] for p in py["predictions"]]
    check(base_diff < 1e-4 and median_diff < 1e-4, f"baseline: relative powers differ by at most {base_diff:.1e}, "
                                                   f"medians by {median_diff:.1e}")
    check(quality_same, "every section got the same quality result in C++ and Python")
    check(feat_diffs and max(feat_diffs) < 1e-3, f"features: max difference {max(feat_diffs or [float('nan')]):.1e} "
                                                f"over {len(feat_diffs)} predictions (limit 1e-3)")
    check(prob_diffs and max(prob_diffs) < 1e-3, f"probability: max difference {max(prob_diffs or [float('nan')]):.1e} (limit 1e-3)")
    check(triggers_same, f"triggers at the same moments ({sum(p['trigger'] for p in cpp['predictions'])} in C++)")
    summarize(cpp["predictions"], stressed_at, "C++ detector on the C++ fake signal")


def main():
    if not S.MODEL_JSON.exists():
        raise SystemExit("models/stress_model.json not found - run  python -m analysis.run --data data_synthetic  first")
    model = json.loads(S.MODEL_JSON.read_text(encoding="utf-8"))
    print(f"Model: {model['model_version']}, trained on {model['trained_on']}, labels {model['label_rule']}")

    print("\nPart A: Stage 8's fake-signal test, simulated in Python")
    rng = np.random.default_rng(8)
    countdown_baseline = COUNTDOWN_S * FS + BASELINE_SECTIONS * S.SECTION_SAMPLES
    stressed = np.zeros(countdown_baseline + 150 * FS, dtype=bool)  # then 40 s relaxed, 40 s stressed, ...
    stressed[countdown_baseline + 40 * FS: countdown_baseline + 80 * FS] = True
    stressed[countdown_baseline + 110 * FS: countdown_baseline + 150 * FS] = True
    raw = fake_eeg(stressed, rng)
    sim = run_detector(raw, UV_PER_MV_BOARD, model)
    good = sum(b["quality"] == 0 for b in sim["baseline"])
    check(not sim["failed"], f"baseline on the fake signal: {good} of {BASELINE_SECTIONS} sections good")
    if not sim["failed"]:
        parts = summarize(sim["predictions"], stressed, "what the board should show (fake signal)")
        # The fake signal's "stressed" pattern (alpha down, beta up on both channels) is the
        # same one the fake participants in data_synthetic have. So only a model trained on
        # them must react to it. A model trained on real people learned whatever real people
        # showed: then these numbers are just shown (see docs/06, "Testing with the fake signal").
        if model["trained_on"] == S.SYNTHETIC_DATA_FOLDER.name:
            check(parts["stressed"]["triggers"] >= 1, "fake_stress on leads to at least one trigger")
            check(parts["stressed"]["mean_p"] > parts["relaxed"]["mean_p"] + 0.2,
                  "the probability is clearly higher when the fake signal is 'stressed'")
        else:
            print(f"INFO  model trained on real data ({model['trained_on']}): the fake signal is not "
                  f"expected to look 'stressed' to it, so the two fake-stress checks are skipped "
                  f"(mean p relaxed {parts['relaxed']['mean_p']:.2f}, stressed {parts['stressed']['mean_p']:.2f})")

    part_b(model)
    print()
    print("ALL PASSED" if all(results) else f"{results.count(False)} CHECK(S) FAILED")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
