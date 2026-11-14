"""
make_synthetic_data.py - makes FAKE participants, so the whole analysis can be
tested before any real recordings exist.

Run it from the python/ folder:
    python -m analysis.make_synthetic_data                  (6 participants -> data_synthetic/)
    python -m analysis.make_synthetic_data --participants 10 --seed 3

Every fake session is saved in exactly the same format as the stress-task app
(eeg.csv, events.csv, meta.json), with the same timeline: signal check,
60-s baseline, practice, 5 easy blocks then 5 hard blocks (30 s each), a
rating after every block and 20 s of rest.

The fake EEG (in µV at the electrodes) is a mix of:
    * "pink" background noise (bigger at low frequencies, like real EEG)
    * theta (4-7.5 Hz), alpha (around each person's own alpha frequency) and
      beta (14-28 Hz) rhythms whose size slowly wobbles over time
    * slow electrode drift, a little 60 Hz hum and amplifier noise
    * occasional blinks (big, slow bumps on both forehead channels)
During HARD blocks alpha gets a bit smaller and beta a bit bigger (the
stress effect we hope to find), by a different amount for each person - and
one person barely reacts at all, like real life.

A few deliberate problems test the rejection rules: one person has a burst of
strong 60 Hz hum, one has an electrode "pop" that clips the ADC, one has a
flat channel for a few seconds, and one has lost samples. One person was
"recorded" with an amp gain of 380 instead of 1990, to test the µV conversion.

The output folder data_synthetic/ is gitignored. These are NOT real people.
"""

from __future__ import annotations

import argparse
import json
import shutil
from datetime import datetime, timedelta
from pathlib import Path

import numpy as np
from scipy import signal as sp_signal

from . import settings as S

FS = S.SAMPLE_RATE_HZ
DIVIDER_RATIO = 20000.0 / 30000.0  # the 10k / 20k voltage divider on the board
DEFAULT_GAIN = 1990.0
ADC_MAX_MV = 3100.0

# The session timeline (seconds) - the same as the stress-task app's normal settings
SIGNAL_CHECK_S = 10
INSTRUCTIONS_S = 5
BASELINE_S = 60
PRACTICE_S = 30           # (shortened: the practice EEG isn't analysed)
BLOCKS_PER_CONDITION = 5
TASK_BLOCK_S = 30
RATING_S = 4
REST_S = 20

# How "stressed" the fake brain is in each part (0 = relaxed baseline, 1 = hard block)
STRESS_LEVEL = {"rest": 0.0, "practice": 0.3, "easy": 0.15, "hard": 1.0}


def band_noise(rng, n, low_hz, high_hz):
    """Random noise containing only low_hz - high_hz, scaled to RMS 1."""
    sos = sp_signal.butter(4, [low_hz, high_hz], btype="bandpass", fs=FS, output="sos")
    x = sp_signal.sosfiltfilt(sos, rng.standard_normal(n + 2 * FS))[FS:-FS]
    return x / np.std(x)


def slow_wobble(rng, n, depth, cutoff_hz=0.3):
    """A factor that drifts slowly around 1 (e.g. 0.7 - 1.3 for depth 0.3)."""
    sos = sp_signal.butter(2, cutoff_hz, btype="lowpass", fs=FS, output="sos")
    x = sp_signal.sosfiltfilt(sos, rng.standard_normal(n + 4 * FS))[2 * FS:-2 * FS]
    return np.clip(1.0 + depth * x / np.std(x), 0.2, None)


def pink_noise(rng, n):
    """1/f ("pink") noise above 0.5 Hz, RMS 1."""
    spectrum = np.fft.rfft(rng.standard_normal(n))
    f = np.fft.rfftfreq(n, 1 / FS)
    shape = np.zeros_like(f)
    shape[f >= 0.5] = 1.0 / np.sqrt(f[f >= 0.5])
    x = np.fft.irfft(spectrum * shape, n)
    return x / np.std(x)


def blink_shape(duration_s):
    """One blink: a smooth, slightly lopsided bump (fast up, slower down), peak 1."""
    t = np.arange(int(duration_s * FS)) / FS
    rise = 0.35 * duration_s
    y = np.where(t < rise, np.sin(np.pi / 2 * t / rise) ** 2,
                 np.cos(np.pi / 2 * (t - rise) / (duration_s - rise)) ** 2)
    return y


def make_participant(pid: str, number: int, rng: np.random.Generator, out: Path, start_time: datetime):
    # ------------------------------------------------------------ timeline
    events = []          # (sample, event, details)
    parts = []           # (start_sample, end_sample, name) - for the stress level
    t = 0

    def mark(event, details=""):
        events.append((t, event, details))

    def span(seconds, name):
        nonlocal t
        parts.append((t, t + int(seconds * FS), name))
        t += int(seconds * FS)

    span(1, "rest")
    mark("session_start", f"participant={pid}; eeg_source=synthetic; quick_test=False")
    mark("signal_check_start")
    span(SIGNAL_CHECK_S, "rest")
    mark("signal_check_end", "ch1=OK; ch2=OK")
    span(INSTRUCTIONS_S, "rest")
    mark("baseline_start", f"duration_s={BASELINE_S}")
    span(BASELINE_S, "rest")
    mark("baseline_end")
    span(2, "rest")
    mark("practice_start", f"duration_s={PRACTICE_S}")
    span(PRACTICE_S, "practice")
    mark("practice_end", "average_rt_ms=2400; easy_limit_ms=7200; hard_limit_ms=2160")
    ratings = []
    weak = number == 5  # this person barely reacts to the hard task
    for condition in ("easy", "hard"):
        mark("condition_start", f"condition={condition}; time_limit_ms={7200 if condition == 'easy' else 2160}")
        span(INSTRUCTIONS_S, "rest")
        for block in range(1, BLOCKS_PER_CONDITION + 1):
            mark("block_start", f"condition={condition}; block={block}")
            block_start = t
            span(TASK_BLOCK_S, condition)
            # a few question events, like the real app writes
            q_t = block_start + int(0.5 * FS)
            while q_t < t - 2 * FS:
                events.append((q_t, "question_shown", f"condition={condition}; block={block}; question=3 + 4"))
                q_t += int(rng.uniform(1.5, 4.0) * FS)
                events.append((q_t, "question_answered",
                               f"condition={condition}; block={block}; answer=7; correct=yes"))
                q_t += int(0.7 * FS)
            mark("block_end", f"condition={condition}; block={block}")
            span(RATING_S, "rest")
            mean = (3.0 if condition == "easy" else (5.5 if weak else 7.0)) + rng.normal(0, 0.5)
            value = int(np.clip(round(rng.normal(mean, 1.2)), 1, 10))
            ratings.append({"condition": condition, "block": block, "value": value})
            mark("rating", f"condition={condition}; block={block}; value={value}; response_time_ms=2500")
            mark("rest_start", f"condition={condition}; block={block}; duration_s={REST_S}")
            span(REST_S, "rest")
            mark("rest_end", f"condition={condition}; block={block}")
        mark("condition_end", f"condition={condition}")
    mark("session_end")
    span(1, "rest")
    n = t

    # ------------------------------------------------- how stressed, when
    level = np.zeros(n)
    for a, b, name in parts:
        level[a:b] = STRESS_LEVEL[name]
    level = np.convolve(level, np.ones(FS) / FS, mode="same")  # change smoothly over ~1 s

    # ------------------------------------------------------ this person
    alpha_hz = rng.uniform(9.0, 11.0)
    sizes = {"pink": rng.uniform(5, 8), "theta": rng.uniform(3, 6), "alpha": rng.uniform(5, 10),
             "beta": rng.uniform(2.5, 4.5)}
    alpha_drop = rng.uniform(0.20, 0.40) * (0.2 if weak else 1.0)
    beta_rise = rng.uniform(0.25, 0.50) * (0.2 if weak else 1.0)
    gain = 380.0 if number == 4 else DEFAULT_GAIN
    total_gain = gain * DIVIDER_RATIO

    def shared_and_own(make):
        """Fp1 and Fp2 sit close together, so 70% of each rhythm is shared."""
        shared = make()
        return [np.sqrt(0.7) * shared + np.sqrt(0.3) * make() for _ in range(2)]

    pinks = shared_and_own(lambda: pink_noise(rng, n))
    thetas = shared_and_own(lambda: band_noise(rng, n, 4.0, 7.5))
    alphas = shared_and_own(lambda: band_noise(rng, n, alpha_hz - 1.5, alpha_hz + 1.5))
    betas = shared_and_own(lambda: band_noise(rng, n, 14.0, 28.0))
    alpha_wobble = slow_wobble(rng, n, 0.30)
    beta_wobble = slow_wobble(rng, n, 0.20)
    drift = slow_wobble(rng, n, 1.0, cutoff_hz=0.05) - 1.0  # slow electrode drift

    uv = np.zeros((2, n))
    for ch in range(2):
        ch_gain = rng.uniform(0.9, 1.1)
        uv[ch] = ch_gain * (
            sizes["pink"] * pinks[ch]
            + sizes["theta"] * thetas[ch] * (1 + 0.05 * level)
            + sizes["alpha"] * alphas[ch] * alpha_wobble * (1 - alpha_drop * level)
            + sizes["beta"] * betas[ch] * beta_wobble * (1 + beta_rise * level)
        )
        uv[ch] += 20.0 * drift + rng.normal(0, 1.0, n)
        hum_phase = rng.uniform(0, 2 * np.pi)
        uv[ch] += rng.uniform(1.0, 5.0) * np.sin(2 * np.pi * 60.0 * np.arange(n) / FS + hum_phase)

    # Blinks: about 4 per minute, on both channels
    shape_cache = {}
    for start in np.cumsum(rng.exponential(60 / 4, size=int(n / FS / 60 * 4 * 2) + 5) * FS).astype(int):
        if start >= n - FS:
            break
        dur = round(rng.uniform(0.25, 0.4), 2)
        shape = shape_cache.setdefault(dur, blink_shape(dur))
        size = rng.uniform(120, 320)
        for ch in range(2):
            end = min(n, start + len(shape))
            uv[ch, start:end] += size * rng.uniform(0.9, 1.1) * shape[:end - start]

    # --------------------------------------- deliberate problems (some people)
    block_starts = {(d.split("condition=")[1].split(";")[0], int(d.split("block=")[1])): s
                    for s, e, d in events if e == "block_start"}
    lost = None
    if number == 2:   # 20 s of strong 60 Hz hum during easy block 2 (bad electrode contact)
        a = block_starts[("easy", 2)] + 4 * FS
        uv[:, a:a + 20 * FS] += 45.0 * np.sin(2 * np.pi * 60.0 * np.arange(20 * FS) / FS)
    if number == 3:   # electrode pop: Fp1 slams into the top of the ADC range for 1.5 s
        a = block_starts[("hard", 3)] + 10 * FS
        uv[0, a:a + int(1.5 * FS)] += 3000.0 * 1000.0 / total_gain
    if number == 6:   # Fp2 lead off: perfectly flat for 6 s
        a = block_starts[("hard", 1)] + 8 * FS
        uv[1, a:a + 6 * FS] = uv[1, a]
    if number == 1:   # 25 samples lost over USB during easy block 4
        a = block_starts[("easy", 4)] + 13 * FS
        lost = (a, a + 25)

    # -------------------------------------------- to ADC millivolts (+ ADC noise)
    dc = rng.uniform(1600, 1700, size=2)
    mv = dc[:, None] + uv * total_gain / 1000.0 + rng.normal(0, 0.3, (2, n))
    if number == 6:  # a flat lead means a flat ADC reading too (no amplifier noise)
        a = block_starts[("hard", 1)] + 8 * FS
        mv[1, a:a + 6 * FS] = mv[1, a]
    mv = np.round(np.clip(mv, 0.0, ADC_MAX_MV), 2)

    # ----------------------------------------------------------------- save
    folder = out / f"{pid}_{start_time:%Y-%m-%d_%H-%M-%S}"
    folder.mkdir(parents=True, exist_ok=True)
    index = np.arange(n)
    host_time = index / FS + 0.25  # the laptop's clock (seconds since the session started)
    keep = np.ones(n, dtype=bool)
    if lost:
        keep[lost[0]:lost[1]] = False
        events.append((lost[1], "dropped_samples", f"missing={lost[1] - lost[0]}; first_missing_index={lost[0]}"))
    table = np.column_stack([index[keep], host_time[keep], mv[0, keep], mv[1, keep]])
    np.savetxt(folder / "eeg.csv", table, fmt=["%d", "%.4f", "%.2f", "%.2f"], delimiter=",",
               header="sample_index,host_time,ch1_mV,ch2_mV", comments="")
    events.sort(key=lambda e: e[0])
    with open(folder / "events.csv", "w", newline="", encoding="utf-8") as f:
        f.write("sample_index,host_time,event,details\n")
        for sample, event, details in events:
            f.write(f"{sample},{sample / FS + 0.25:.4f},{event},{details}\n")
    info = {"firmware": "synthetic", "version": "1.0.0", "sample_rate_hz": FS, "units": "mV at the ADC pin, DC not removed",
            "divider_ratio": DIVIDER_RATIO, "amp_gain": gain, "total_gain": total_gain, "adc_max_mv": ADC_MAX_MV,
            "ch1_electrode": "Fp1", "ch2_electrode": "Fp2"}
    meta = {
        "participant_id": pid, "session_folder": folder.name, "app_version": "synthetic",
        "started_at": start_time.isoformat(timespec="seconds"),
        "updated_at": (start_time + timedelta(seconds=n / FS)).isoformat(timespec="seconds"),
        "completed": True, "quick_test": False, "eeg_source": "synthetic", "fake_eeg": False, "port": None,
        "sample_rate_hz": FS, "amp_gain": gain, "divider_ratio": DIVIDER_RATIO, "total_gain": total_gain,
        "units": info["units"], "channels": {"ch1": "Fp1", "ch2": "Fp2"}, "firmware": info,
        "ratings": ratings,
        "recording": {"samples_written": int(keep.sum()), "dropped_samples": int((~keep).sum()),
                      "stream_restarts": 0, "connection_error": ""},
        "synthetic": {"alpha_hz": round(alpha_hz, 2), "alpha_drop": round(alpha_drop, 3),
                      "beta_rise": round(beta_rise, 3), "weak_responder": weak,
                      "note": "FAKE data from python/analysis/make_synthetic_data.py"},
    }
    (folder / "meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    return folder, meta


def main(argv=None):
    parser = argparse.ArgumentParser(prog="python -m analysis.make_synthetic_data",
                                     description="Make fake stress-study sessions for testing the analysis.")
    parser.add_argument("--out", default=str(S.SYNTHETIC_DATA_FOLDER))
    parser.add_argument("--participants", type=int, default=6)
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args(argv)

    out = Path(args.out)
    if not out.is_absolute() and not out.parent.exists():
        out = S.REPO_ROOT / out
    out = out.resolve()
    if out == S.DEFAULT_DATA_FOLDER.resolve():
        raise SystemExit("Refusing to write fake sessions into data/ (that folder is for real recordings).")
    out.mkdir(parents=True, exist_ok=True)
    # Remove fake sessions from an earlier run (only folders whose meta.json says "synthetic")
    for folder in out.iterdir():
        meta_file = folder / "meta.json"
        if folder.is_dir() and meta_file.exists():
            try:
                if json.loads(meta_file.read_text(encoding="utf-8")).get("eeg_source") == "synthetic":
                    shutil.rmtree(folder)
            except (OSError, json.JSONDecodeError):
                pass

    rng = np.random.default_rng(args.seed)
    start = datetime(2026, 11, 2, 10, 0, 0)
    print(f"Making {args.participants} fake participants in {out}")
    for k in range(1, args.participants + 1):
        pid = f"S{k:02d}"
        folder, meta = make_participant(pid, k, rng, out, start + timedelta(days=k))
        syn = meta["synthetic"]
        extra = {1: "25 lost samples", 2: "strong 60 Hz burst", 3: "electrode pop (clipping)",
                 4: "amp gain 380", 5: "weak responder", 6: "flat Fp2 for 6 s"}.get(k, "")
        print(f"  {folder.name}: alpha {syn['alpha_hz']} Hz, hard blocks: alpha -{syn['alpha_drop']:.0%}, "
              f"beta +{syn['beta_rise']:.0%}; ratings {[r['value'] for r in meta['ratings']]}"
              + (f"  [{extra}]" if extra else ""))
    print("Done. Next:  python -m analysis.run --data data_synthetic")


if __name__ == "__main__":
    main()
