"""
test_link_backend.py - tests the stress app's back end, no window and no board:

  1. arithmetic.py: 20,000 questions per level, every answer correct and 0 - 9
  2. the simulated board's fake EEG: "fake_stress" lowers alpha and raises beta,
     and the signal-check flags (strong 60 Hz, flat line, clipping) fire
  3. eeg_link.py recording with the simulated board: eeg.csv without gaps,
     events stamped with the right sample_index, and correct handling of lost
     samples, a board restart and a stalled stream

Run it from the project folder (or let python/run_all_checks.py run it):
    python python/tests/test_link_backend.py
It writes only to temporary folders. Takes about 1 minute.
"""
import csv, math, random, sys, tempfile, time
from pathlib import Path

APP = Path(__file__).resolve().parents[1] / "stress_task"  # the app's files
sys.path.insert(0, str(APP))
import arithmetic, eeg_link  # noqa: E402

ok = True
def check(cond, text):
    global ok
    print(("PASS " if cond else "FAIL ") + text)
    ok &= bool(cond)

# ---------------- 1. arithmetic ----------------
rng = random.Random(1)
for level in (1, 2, 3):
    answers = [0] * 10
    t = time.perf_counter()
    bad = 0
    for _ in range(20000):
        q = arithmetic.make_question(level, rng)
        expr = q.text.replace("\u00d7", "*").replace("\u00f7", "/").replace("\u2212", "-")
        value = eval(expr)  # plain Python math as an independent check
        if abs(value - q.answer) > 1e-9 or not 0 <= q.answer <= 9:
            bad += 1
        answers[q.answer] += 1
    ms = (time.perf_counter() - t) / 20000 * 1000
    check(bad == 0, f"level {level}: 20000 questions all correct and 0-9 ({ms:.3f} ms each); "
                    f"answers 0-9: {answers}; e.g. {arithmetic.make_question(level, rng).text}")

# ---------------- 2. fake EEG band powers ----------------
def band_power(values, fs, f_lo, f_hi):
    n = len(values); mean = sum(values) / n
    total = 0.0; f = f_lo
    while f <= f_hi + 1e-9:
        w = 2 * math.pi * f / fs
        re = sum((v - mean) * math.cos(w * i) for i, v in enumerate(values))
        im = sum((v - mean) * math.sin(w * i) for i, v in enumerate(values))
        total += (re * re + im * im)
        f += 0.25
    return total

def run(fake, stress, seconds=40):
    fake.stress = stress
    for _ in range(500):  # let the smooth change settle
        fake.next_sample()
    return [fake.next_sample()[0] for _ in range(int(250 * seconds))]
# One 40-s stretch of narrow-band noise varies a lot (beta x1.2 - x3.3 between seeds),
# so add up the band powers of 3 seeds
a_r = a_s = b_r = b_s = 0.0
for seed in (3, 4, 5):
    fake = eeg_link.FakeEeg(250, seed=seed)
    relaxed, stressed = run(fake, False), run(fake, True)
    a_r += band_power(relaxed, 250, 8.5, 11.5); a_s += band_power(stressed, 250, 8.5, 11.5)
    b_r += band_power(relaxed, 250, 15, 25); b_s += band_power(stressed, 250, 15, 25)
rms = lambda v: math.sqrt(sum((x - sum(v) / len(v)) ** 2 for x in v) / len(v))
# (the 1/f background in each band doesn't change with stress, so the band ratios are
#  diluted from the pure x0.25 / x4; beta/alpha should still rise clearly)
check(a_s / a_r < 0.65, f"fake stress: alpha band power x{a_s / a_r:.2f} (down)")
check(b_s / b_r > 1.5, f"fake stress: beta band power x{b_s / b_r:.2f} (up)")
check((b_s / a_s) / (b_r / a_r) > 2.5, f"fake stress: beta/alpha ratio x{(b_s / a_s) / (b_r / a_r):.1f}")
# In µV at the electrodes (the mV at the ADC follow the board's TOTAL_GAIN from hardware_config.h):
# background 10, alpha 8, beta 3, amp noise 0.5 µV RMS + a little hum -> about 13.2 µV RMS
relaxed_uv = rms(relaxed) * 1000.0 / eeg_link.FakeEeg.TOTAL_GAIN
check(10.5 < relaxed_uv < 16.5, f"fake relaxed signal RMS {relaxed_uv:.1f} µV at the electrodes (expect ~13.2) = "
                                f"{rms(relaxed):.1f} mV at the ADC, level {sum(relaxed) / len(relaxed):.0f} mV")
q = eeg_link.check_quality(relaxed[-500:], 250)
check(q["flags"] == ["OK"], f"quality check on fake EEG: {q['flags']}, rms {q['rms']:.1f}, hum {q['hum']:.2f} mV")
hum = [1650 + 40 * math.sin(2 * math.pi * 60 * i / 250) + random.gauss(0, 2) for i in range(500)]
check("STRONG 60 Hz" in eeg_link.check_quality(hum, 250)["flags"], "quality check flags strong 60 Hz")
check("FLAT LINE" in eeg_link.check_quality([1650.0 + random.gauss(0, 0.2) for _ in range(500)], 250)["flags"],
      "quality check flags a flat line")
check("CLIPPING" in eeg_link.check_quality([3080.0 + random.gauss(0, 30) for _ in range(500)], 250)["flags"],
      "quality check flags clipping")

# ---------------- 3. recording with the simulated board ----------------
def record(board_class, seconds, label):
    original = eeg_link.SimulatedBoard
    eeg_link.SimulatedBoard = board_class
    try:
        link = eeg_link.EegLink(port=None, use_fake=True)
        link.connect()
        folder = Path(tempfile.mkdtemp(prefix=label + "_"))
        t0 = time.perf_counter()
        link.start_recording(folder, t0)
        time.sleep(seconds / 2)
        link.mark_event("test_event", "middle")
        link.set_fake_stress(True)
        time.sleep(seconds / 2)
        link.stop()
    finally:
        eeg_link.SimulatedBoard = original
    rows = list(csv.DictReader(open(folder / "eeg.csv", newline="")))
    events = list(csv.DictReader(open(folder / "events.csv", newline="")))
    return link, rows, events, time.perf_counter() - t0

link, rows, events, elapsed = record(eeg_link.SimulatedBoard, 3.0, "normal")
idx = [int(r["sample_index"]) for r in rows]
check(link.info.get("firmware") == "simulator", f"info received: {link.info.get('firmware')}, "
                                                 f"{link.info.get('sample_rate_hz')} Hz")
check(idx[0] == 0 and idx == list(range(len(idx))), f"normal: {len(idx)} samples, sample_index 0..{idx[-1]} "
                                                     f"with no gaps ({len(idx) / elapsed:.0f}/s)")
check(link.dropped_total == 0, f"normal: dropped_total = {link.dropped_total}")
ev = {e["event"]: e for e in events}
mid = int(ev["test_event"]["sample_index"])
check(abs(mid - len(idx) / 2) < 60, f"test_event stamped at sample_index {mid} (about half of {len(idx)})")
check("fake_stress_on" in ev, "fake_stress_on event logged")
check(all(r["host_time"] for r in rows) and float(rows[-1]["host_time"]) > float(rows[0]["host_time"]),
      "host_time increases")

class DroppingBoard(eeg_link.SimulatedBoard):
    """Skips sample numbers 100-104 (as if lost), restarts its numbering at 400."""
    def readline(self):
        line = super().readline()
        with self.lock:
            if self.index == 100 and not getattr(self, "skipped", False):
                self.skipped = True
                self.index = 105
            elif self.index == 400 and not getattr(self, "restarted", False):
                self.restarted = True
                self.index = 0
        return line

link, rows, events, _ = record(DroppingBoard, 3.0, "drops")
idx = [int(r["sample_index"]) for r in rows]
drops = [e for e in events if e["event"] == "dropped_samples"]
restarts = [e for e in events if e["event"] == "stream_restarted"]
check(len(drops) == 1 and "missing=5" in drops[0]["details"], f"dropped_samples event: {drops[0]['details'] if drops else None}")
check(len(restarts) == 1, f"stream_restarted event: {restarts[0]['details'] if restarts else None}")
check(all(b > a for a, b in zip(idx, idx[1:])), f"sample_index keeps going up through the drop and the restart "
                                                f"(last {idx[-1]}, rows {len(idx)})")

class StallingBoard(eeg_link.SimulatedBoard):
    """Goes silent at sample 200 (like a board that restarted and waits for 'start')."""
    def readline(self):
        with self.lock:
            if self.streaming and self.index == 200 and not getattr(self, "stalled", False):
                self.stalled = True
                self.streaming = False
        return super().readline()

link, rows, events, _ = record(StallingBoard, 5.0, "stall")
names = [e["event"] for e in events]
idx = [int(r["sample_index"]) for r in rows]
check("stream_stalled" in names and "stream_restarted" in names,
      f"stall: events {[n for n in names if n.startswith('stream')]}")
check(all(b > a for a, b in zip(idx, idx[1:])), f"stall: sample_index still increasing (last {idx[-1]}), "
                                                f"estimated lost {link.dropped_total}")

print("\nALL PASSED" if ok else "\nSOME TESTS FAILED")
sys.exit(0 if ok else 1)
