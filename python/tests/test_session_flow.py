"""
test_session_flow.py - runs a whole stress-study session in a HIDDEN window,
with the simulated board, a "robot participant" and tiny durations, then
checks the saved files (eeg.csv, events.csv, meta.json).

Run it from the project folder (or let python/run_all_checks.py run it):
    python python/tests/test_session_flow.py            a complete session
    python python/tests/test_session_flow.py --abort    stops the session with Esc halfway
It saves the session in a temporary folder (never in data/). About 30 s.
"""
import csv, json, random, sys, tempfile, time
from collections import Counter
from pathlib import Path
import tkinter as tk

APP = Path(__file__).resolve().parents[1] / "stress_task"  # the app's files
sys.path.insert(0, str(APP))
import stress_task as st  # noqa: E402

ABORT = "--abort" in sys.argv
# Tiny durations: the whole flow in about 30 s
st.QUICK_BASELINE_S, st.QUICK_PRACTICE_S, st.QUICK_BLOCKS_PER_CONDITION = 1, 4, 2
st.QUICK_TASK_BLOCK_S, st.QUICK_REST_S = 3, 1
st.DATA_FOLDER = Path(tempfile.mkdtemp(prefix="stress_test_data_"))  # never the real data/ folder

root = tk.Tk()
root.state = lambda *a: None   # don't maximize (keep the test window hidden)
root.withdraw()
app = st.StressTaskApp(root)
rng = random.Random(7)
log = {"screens": [], "answered": 0, "skipped": 0, "started": time.perf_counter(), "error": None}
pending = {"question": None}


def robot():
    """Plays the participant (and the operator): called every 50 ms."""
    try:
        name = app.screen_name
        if not log["screens"] or log["screens"][-1] != name:
            log["screens"].append(name)
            log["entered"] = time.perf_counter()
        waited = time.perf_counter() - log["entered"]
        if name == "start" and not app.link:
            app.pid_var.set("T01"); app.port_var.set(st.SIMULATED_PORT); app.quick_var.set(True)
            app.battery_var.set(True); app.consent_var.set(True)
            if str(app.start_button["state"]) == "normal":
                app.start_button.invoke()
        elif name == "signal_check" and waited > 1.5:
            log["quality"] = [l.cget("text") for l in app._quality_labels]
            app.primary_button.invoke()
        elif name == "instructions" and waited > 0.2:
            app.primary_button.invoke()
        elif name.startswith("task_") and app.task and app.task.waiting and pending["question"] is not app.task.question:
            q = app.task.question
            pending["question"] = q
            log["hard_seen"] = log.get("hard_seen", 0) + (app.task.condition == "hard")
            if app.task.condition == "hard" and log["hard_seen"] % 3 == 1:
                log["skipped"] += 1   # let it time out
            else:
                delay = rng.uniform(0.15, 0.5)
                digit = q.answer if rng.random() < 0.8 else (q.answer + 1) % 10
                def press(q=q, digit=digit):
                    if app.task and app.task.question is q and app.task.waiting:
                        app.answer(digit); log["answered"] += 1
                root.after(int(delay * 1000), press)
        elif name.startswith("task_hard") and ABORT and len([s for s in log["screens"] if s == "task_hard"]) >= 1 and waited > 1.0:
            app.finish_session(aborted=True)
        elif name == "rating" and waited > 0.2:
            app.set_rating(rng.randint(1, 10)); app.primary_button.invoke()
        elif name == "end":
            root.after(300, root.destroy); return
        if time.perf_counter() - log["started"] > 120:
            log["error"] = "timeout"; root.destroy(); return
    except Exception as exc:
        import traceback; traceback.print_exc(); log["error"] = repr(exc); root.destroy(); return
    root.after(50, robot)


root.report_callback_exception = lambda *args: (__import__("traceback").print_exception(*args),
                                                log.update(error="callback exception"))
root.after(200, robot)
root.mainloop()

# ---------------- checks ----------------
ok = True
def check(cond, text):
    global ok
    print(("PASS " if cond else "FAIL ") + text); ok &= bool(cond)

check(log["error"] is None, f"flow ran without errors ({time.perf_counter() - log['started']:.0f} s): {log['error']}")
seq = []
for s in log["screens"]:
    if not seq or seq[-1] != s:
        seq.append(s)
print("screens:", " > ".join(seq))
sessions = list(st.DATA_FOLDER.iterdir())
check(len(sessions) == 1, f"one session folder: {[p.name for p in sessions]}")
folder = sessions[0]
rows = list(csv.DictReader(open(folder / "eeg.csv", newline="")))
events = list(csv.DictReader(open(folder / "events.csv", newline="")))
meta = json.loads((folder / "meta.json").read_text())
idx = [int(r["sample_index"]) for r in rows]
check(idx == list(range(len(idx))), f"eeg.csv: {len(idx)} samples, continuous 0..{idx[-1]}")
ev_idx = [int(e["sample_index"]) for e in events if e["sample_index"]]
check(all(b >= a for a, b in zip(ev_idx, ev_idx[1:])) and ev_idx[-1] <= idx[-1] + 5,
      f"events.csv: {len(events)} events, sample_index never goes backwards, all within the EEG")
names = [e["event"] for e in events]
c = Counter(names)
print("event counts:", dict(c))
if ABORT:
    check(c["session_aborted"] == 1 and meta["completed"] is False, "aborted session: session_aborted + completed=false")
else:
    check(c["block_start"] == 4 and c["block_end"] == 4 and c["rating"] == 4 and c["rest_start"] == 4,
          "4 blocks (2 easy + 2 hard), each with block_end, rating and rest")
    check(c["fake_stress_on"] == 2, "fake_stress switched on for each hard block")
    check(c["session_end"] == 1 and meta["completed"] is True, "session_end logged, meta completed=true")
    check(meta["average_practice_rt_s"] and meta["time_limits_s"]["hard"] <= meta["time_limits_s"]["easy"],
          f"practice RT {meta['average_practice_rt_s']} s -> limits {meta['time_limits_s']}")
    check(len(meta["ratings"]) == 4, f"meta ratings: {meta['ratings']}")
    check(meta["results"]["hard"]["timeouts"] > 0 and c["question_timeout"] == meta["results"]["hard"]["timeouts"],
          f"hard results: {meta['results']['hard']}")
    check(all(ord(ch) < 128 for e in events for ch in e["details"]), "events.csv details are plain ASCII")
check(c["question_answered"] > 0, f"{c['question_answered']} answers logged; example: "
      f"{next(e['details'] for e in events if e['event'] == 'question_answered')}")
check(meta["sample_rate_hz"] == 250 and meta["eeg_source"] == "simulated", "meta: 250 Hz, simulated")
check(meta["recording"]["dropped_samples"] == 0, f"meta recording: {meta['recording']}")
check("channel_amp_gains" in meta, f"meta: channel_amp_gains = {meta.get('channel_amp_gains')}")
print("signal check quality labels:", log.get("quality"))
print("\nALL PASSED" if ok else "\nSOME TESTS FAILED")
print("files in", folder)
sys.exit(0 if ok else 1)
