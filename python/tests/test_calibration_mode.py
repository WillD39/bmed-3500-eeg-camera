"""
test_calibration_mode.py - drives Calibration mode in an invisible window with
the simulated board (simulated amp gains: CH1 1000, CH2 1200 mid-band):
checks that Measure waits for the "no person connected" tick, makes 5
measurements (CH1 + CH2 at 10 Hz, CH1 at 40 Hz and 1 Hz, and one that clips),
then the results table, the frequency response, "Save gains", the saved
files, and that the app then uses the saved gains.

Run it from the project folder (or let python/run_all_checks.py run it):
    python python/tests/test_calibration_mode.py
It uses temporary folders and a temporary calibration.json (never the real
data_captures/ or python/stress_task/calibration.json). About 40 s.
"""
import csv, json, sys, tempfile, time
from pathlib import Path
import tkinter as tk

APP = Path(__file__).resolve().parents[1] / "stress_task"  # the app's files
sys.path.insert(0, str(APP))
import stress_task as st  # noqa: E402
import calibration_mode  # noqa: E402
from app_settings import BOARD_DIVIDER_RATIO  # noqa: E402  (from include/hardware_config.h)
from eeg_link import FakeEeg  # noqa: E402

TEMP = Path(tempfile.mkdtemp(prefix="calibration_test_"))
st.CALIBRATION_FOLDER = TEMP / "calibration"         # never the real data_captures/
st.CALIBRATION_FILE = TEMP / "calibration.json"      # never the real calibration.json
st.CALIBRATION_SECONDS, st.CALIBRATION_SETTLE_S = 4, 1  # short measurements for the test
calibration_mode.messagebox.askyesno = lambda *a, **k: True  # "Save simulated gains?" -> yes

root = tk.Tk()
root.state = lambda *a: None
root.geometry("1280x900+40+40")
root.attributes("-alpha", 0.0)  # invisible
app = st.StressTaskApp(root)
root.after(50, root.lower)
errors = []
root.report_callback_exception = lambda *a: (__import__("traceback").print_exception(*a), errors.append(a[1]))

# (channel, frequency, generator Vpp): the last one clips (6 mVpp in x ~970 = ~5.8 V out)
PLAN = [(0, 10, 1.0), (1, 10, 1.0), (0, 40, 1.0), (0, 1, 1.0), (0, 10, 6.0)]
state = {"step": "start", "i": 0, "t": time.perf_counter(), "started": time.perf_counter()}
log = {}


def robot():
    """Plays the operator: called every 50 ms."""
    s = state
    waited = time.perf_counter() - s["t"]
    if time.perf_counter() - s["started"] > 150:
        errors.append("timeout"); root.destroy(); return
    if s["step"] == "start":
        app.port_var.set(st.SIMULATED_PORT)
        log["calibration_enabled"] = str(app.calibration_button["state"]) == "normal"  # no battery tick needed
        app.calibration_button.invoke()
        s["step"], s["t"] = "wait_screen", time.perf_counter()
    elif s["step"] == "wait_screen":
        if app.screen_name == "calibration":
            cal = app.calibration_mode
            log["measure_disabled_before_tick"] = str(cal.measure_button["state"]) == "disabled"
            cal.start_measurement()                      # must refuse: not ticked
            log["refused_without_tick"] = cal.measuring is None
            cal.no_person_var.set(True); cal._update_button()
            s["step"], s["t"] = "next", time.perf_counter()
    elif s["step"] == "next":
        cal = app.calibration_mode
        if s["i"] >= len(PLAN):
            s["step"] = "checks"
        elif waited > 0.5:
            channel, freq, vpp = PLAN[s["i"]]
            cal.channel_var.set(channel); cal.freq_var.set(str(freq)); cal.vpp_var.set(str(vpp))
            cal._inputs_changed()
            cal.start_measurement()
            s["step"], s["t"] = "measuring", time.perf_counter()
    elif s["step"] == "measuring":
        if app.calibration_mode.measuring is None:
            s["i"] += 1
            s["step"], s["t"] = "next", time.perf_counter()
    elif s["step"] == "checks":
        cal = app.calibration_mode
        log["results"] = [dict(r) for r in cal.results]
        log["table_rows"] = len(cal.table.get_children())
        log["input_label"] = cal.input_label.cget("text")
        cal.plot_response()
        log["cutoffs"] = cal.cutoff_label.cget("text")
        cal.save_gains()
        log["output"] = cal.output_text.get("1.0", "end")
        log["gains_in_use"] = app.channel_gain_sources()
        log["folder"] = cal.folder
        cal.leave()
        s["step"], s["t"] = "back", time.perf_counter()
    elif s["step"] == "back":
        log["back_on_start"] = app.screen_name == "start" and app.link is None
        root.after(200, root.destroy); return
    root.after(50, robot)


root.after(300, robot)
root.mainloop()

# ---------------- checks ----------------
ok = True
def check(cond, text):
    global ok
    print(("PASS " if cond else "FAIL ") + text); ok &= bool(cond)

check(not errors, f"no errors: {errors}")
check(log.get("calibration_enabled"), "start screen: Calibration needs only the EEG source")
check(log.get("measure_disabled_before_tick") and log.get("refused_without_tick"),
      "Measure is refused until \"No person is connected\" is ticked")
results = log.get("results", [])
check(len(results) == len(PLAN) and log.get("table_rows") == len(PLAN), f"{len(results)} measurements in the table")
for r in results:
    expected = FakeEeg.cal_expected_gain(r["channel"], r["freq_hz"])
    gain = "-" if r["gain"] is None else f"{r['gain']:.1f}"
    print(f"      #{r['number']} CH{r['channel'] + 1} {r['freq_hz']:g} Hz: input {r['input_uvpp']:.1f} uVpp, "
          f"gain {gain} (true {expected:.1f}), clipped {r['clipped']}, {r['warnings'] or 'no warnings'}")
good = [r for r in results if not r["clipped"]]
check(len(good) == 4 and all(abs(r["gain"] / FakeEeg.cal_expected_gain(r["channel"], r["freq_hz"]) - 1) < 0.01
                             for r in good), "the 4 unclipped gains are within 1% of the simulator's true gains")
check(results and results[-1]["clipped"] and results[-1]["gain"] is None, "the 6 Vpp measurement clipped: no gain")
check("5994.0 µVpp" in log.get("input_label", ""), f"input shown for the last measurement (6 Vpp): "
                                                   f"{log.get('input_label')}")
check("high" in log.get("cutoffs", "") and "CH1" in log.get("cutoffs", ""), f"cutoffs: {log.get('cutoffs')!r}")
saved = json.loads(st.CALIBRATION_FILE.read_text()) if st.CALIBRATION_FILE.exists() else {}
true1, true2 = FakeEeg.cal_expected_gain(0, 10), FakeEeg.cal_expected_gain(1, 10)
check(saved and abs(saved["ch1_amp_gain"] / true1 - 1) < 0.01 and abs(saved["ch2_amp_gain"] / true2 - 1) < 0.01,
      f"calibration.json: CH1 {saved.get('ch1_amp_gain')} (true {true1:.1f}), CH2 {saved.get('ch2_amp_gain')} "
      f"(true {true2:.1f})")
output = log.get("output", "")
check(f"gain {saved.get('ch1_amp_gain', 0):.1f} {saved.get('ch2_amp_gain', 0):.1f}" in output
      and "const float AMP_GAIN =" in output, "Save gains shows the firmware command and the hardware_config.h line")
print("      " + output.strip().replace("\n", "\n      "))
used = log.get("gains_in_use")
check(used and used[0][1] == "calibration.json" and abs(used[0][0] - saved["ch1_amp_gain"]) < 1e-6,
      f"the app now uses the saved gains: {used}")
check(log.get("back_on_start"), "Back returns to the start screen and closes the link")
folder = log.get("folder")
if folder is None:
    check(False, "a calibration folder was made"); sys.exit(1)
files = sorted(p.name for p in folder.iterdir())
print("      files:", files)
rows = list(csv.DictReader(open(folder / "results.csv", encoding="utf-8")))
check(len(rows) == len(PLAN) and rows[-1]["gain"] == "" and rows[-1]["clipped"] == "True",
      f"results.csv: {len(rows)} rows, the clipped one without a gain")
raw = list(csv.DictReader(open(folder / rows[0]["raw_file"], encoding="utf-8")))
check(len(raw) == 4 * 250 and sum(r["analyzed"] == "1" for r in raw) == 3 * 250 and raw[-1]["fit_mV"],
      f"raw file {rows[0]['raw_file']}: {len(raw)} samples, the first 1 s not analysed, fit included")
meta = json.loads((folder / "meta.json").read_text(encoding="utf-8"))
check(meta["eeg_source"] == "simulated" and abs(meta["divider_ratio"] - BOARD_DIVIDER_RATIO) < 1e-9
      and "gains_saved.json" in files,
      "meta.json (source, divider) and gains_saved.json are there")
print("\nALL PASSED" if ok else "\nSOME TESTS FAILED")
sys.exit(0 if ok else 1)
