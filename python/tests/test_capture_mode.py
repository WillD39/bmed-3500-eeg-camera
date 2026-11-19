"""
test_capture_mode.py - drives Capture mode in an invisible window with the
simulated board: makes 5 captures ("off-head shorted", 2x "eyes open",
"eyes closed", "jaw clench"), then checks the table, the Compare (dB) view,
a run of 3 captures with one click (countdown first), a run of 5 stopped
during its second capture, the saved files, and that Back returns to the
start screen.

Run it from the project folder (or let python/run_all_checks.py run it):
    python python/tests/test_capture_mode.py
    python python/tests/test_capture_mode.py --screenshots C:\\some\\folder   (Windows: also saves PNGs)
It saves the captures in a temporary folder (never in data_captures/). About 30 s.
"""
import csv, json, struct, sys, tempfile, time, zlib
from pathlib import Path
import tkinter as tk

APP = Path(__file__).resolve().parents[1] / "stress_task"  # the app's files
sys.path.insert(0, str(APP))
import stress_task as st  # noqa: E402

st.CAPTURE_FOLDER = Path(tempfile.mkdtemp(prefix="captures_"))  # never the real data_captures/ folder
st.CAPTURE_COUNTDOWN_S, st.CAPTURE_BEEP = 1, False  # a short countdown and no beeps for the runs below
SHOTS = None
if "--screenshots" in sys.argv:
    SHOTS = Path(sys.argv[sys.argv.index("--screenshots") + 1])
    SHOTS.mkdir(parents=True, exist_ok=True)


def shot(root, name):
    """Saves a PNG of the window (Windows only; does nothing otherwise)."""
    if SHOTS is None or sys.platform != "win32":
        return
    import ctypes
    from ctypes import wintypes
    user32, gdi32 = ctypes.windll.user32, ctypes.windll.gdi32

    class BIH(ctypes.Structure):
        _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG), ("biHeight", wintypes.LONG),
                    ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                    ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG),
                    ("biYPelsPerMeter", wintypes.LONG), ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD)]
    root.update()
    hwnd = user32.GetParent(root.winfo_id())
    r = wintypes.RECT(); user32.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    hdc = user32.GetWindowDC(hwnd); mdc = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h); gdi32.SelectObject(mdc, bmp)
    user32.PrintWindow(hwnd, mdc, 2)
    bi = BIH(); bi.biSize = 40; bi.biWidth = w; bi.biHeight = -h; bi.biPlanes = 1; bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mdc, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.DeleteObject(bmp); gdi32.DeleteDC(mdc); user32.ReleaseDC(hwnd, hdc)
    raw = bytearray(); data = buf.raw
    for y in range(h):
        row = data[y * w * 4:(y + 1) * w * 4]
        rgb = bytearray(w * 3); rgb[0::3] = row[2::4]; rgb[1::3] = row[1::4]; rgb[2::3] = row[0::4]
        raw += b"\x00" + rgb
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    (SHOTS / f"{name}.png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                                       + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b""))


root = tk.Tk()
root.state = lambda *a: None
root.geometry("1280x900+40+40")
root.attributes("-alpha", 0.0)  # invisible, but Windows still draws it (for the screenshots)
app = st.StressTaskApp(root)
root.after(50, root.lower)
errors = []
root.report_callback_exception = lambda *a: (__import__("traceback").print_exception(*a), errors.append(a[1]))

PLAN = [("off-head shorted", 3), ("eyes open", 3), ("eyes open", 3), ("eyes closed", 3), ("jaw clench", 2)]
state = {"step": "start", "i": 0, "t": time.perf_counter(), "started": time.perf_counter()}
log = {}


def robot():
    """Plays the operator: called every 50 ms."""
    s = state
    waited = time.perf_counter() - s["t"]
    if time.perf_counter() - s["started"] > 120:
        errors.append("timeout"); root.destroy(); return
    if s["step"] == "start":
        app.port_var.set(st.SIMULATED_PORT)
        log["capture_disabled_without_battery"] = str(app.capture_button["state"]) == "disabled"
        app.battery_var.set(True)
        log["start_session_still_disabled"] = str(app.start_button["state"]) == "disabled"  # no ID/consent
        log["capture_enabled"] = str(app.capture_button["state"]) == "normal"
        shot(root, "1_start_screen")
        app.capture_button.invoke()
        s["step"], s["t"] = "wait_capture_screen", time.perf_counter()
    elif s["step"] == "wait_capture_screen":
        if app.screen_name == "capture":
            s["step"], s["t"] = "next", time.perf_counter()
    elif s["step"] == "next":
        cm = app.capture_mode
        if s["i"] >= len(PLAN):
            s["step"] = "checks"
        elif waited > 1.2:  # let the simulated signal settle into the new mode
            label, seconds = PLAN[s["i"]]
            cm.label_var.set(label); cm._label_chosen(); cm.duration_var.set(str(seconds))
            s["step"], s["t"] = "settle", time.perf_counter()
    elif s["step"] == "settle":
        if waited > 1.5:
            app.capture_mode.start_capture()
            s["step"], s["t"] = "capturing", time.perf_counter()
            if s["i"] == 1:
                root.after(1800, lambda: shot(root, "2_capturing"))
    elif s["step"] == "capturing":
        if app.capture_mode.capturing is None:
            s["i"] += 1
            s["step"], s["t"] = "next", time.perf_counter()
    elif s["step"] == "checks":
        cm = app.capture_mode
        log["captures"] = len(cm.captures)
        log["table_rows"] = len(cm.table.get_children())
        log["reference"] = cm.reference_var.get()
        log["compare_rows"] = [cm.compare_table.item(i)["values"] for i in cm.compare_table.get_children()]
        log["status"] = cm.status.cget("text")
        notebook = cm.table.master.master
        shot(root, "3_tab_captures")
        notebook.select(1); shot(root, "4_tab_chart_absolute")
        cm.scale_var.set("relative"); cm._refresh_chart(); shot(root, "5_tab_chart_relative")
        notebook.select(2); shot(root, "6_tab_compare")
        cm.channel_var.set(1); cm._refresh_views(); log["compare_ch2_rows"] = len(cm.compare_table.get_children())
        cm.reference_var.set("eyes open"); cm._refresh_compare(); shot(root, "7_compare_vs_eyes_open")
        log["compare_vs_eyes_open"] = [cm.compare_table.item(i)["values"] for i in cm.compare_table.get_children()]
        log["folder"] = cm.folder
        # ---- a run: Captures = 3, one click ----
        cm.label_var.set("eyes open"); cm._label_chosen(); cm.duration_var.set("2"); cm.count_var.set("3")
        log["before_run"] = len(cm.captures)
        cm.start_capture()
        log["countdown_shown"] = cm.run is not None and cm.capturing is None and "3 captures" in cm.status.cget("text")
        log["stop_enabled_in_run"] = str(cm.stop_button["state"]) == "normal"
        s["step"], s["t"] = "run", time.perf_counter()
    elif s["step"] == "run":
        cm = app.capture_mode
        if cm.run is None and cm.capturing is None:
            log["run_added"] = len(cm.captures) - log["before_run"]
            log["run_status"] = cm.status.cget("text")
            log["run_numbers"] = [c["number"] for c in cm.captures[-3:]]
            # ---- a run of 5 that is stopped during its second capture ----
            cm.count_var.set("5")
            log["before_stop_run"] = len(cm.captures)
            cm.start_capture()
            s["step"], s["t"] = "stop_run", time.perf_counter()
    elif s["step"] == "stop_run":
        cm = app.capture_mode
        if len(cm.captures) == log["before_stop_run"] + 1 and cm.capturing is not None:
            cm.stop_run()
            log["stop_status"] = cm.status.cget("text")
            s["step"], s["t"] = "after_stop", time.perf_counter()
    elif s["step"] == "after_stop":
        cm = app.capture_mode
        if waited > 3.0:  # long enough that a run still going would have saved another capture
            log["stop_added"] = len(cm.captures) - log["before_stop_run"]
            log["stopped_clean"] = (cm.run is None and cm.capturing is None
                                    and str(cm.capture_button["state"]) == "normal"
                                    and str(cm.stop_button["state"]) == "disabled")
            cm.leave()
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
check(log.get("capture_disabled_without_battery") and log.get("capture_enabled") and log.get("start_session_still_disabled"),
      "start screen: Capture mode needs only the source + battery tick (session still needs ID + consent)")
check(log.get("captures") == len(PLAN) and log.get("table_rows") == 2 * len(PLAN),
      f"{log.get('captures')} captures, {log.get('table_rows')} table rows (2 channels each)")
check(log.get("reference") == "off-head shorted", f"Compare picked the noise reference: {log.get('reference')}")
check(any(str(r[0]).endswith("(ref.)") and r[2] == "+0.0" for r in log.get("compare_rows", [])),
      "the reference row reads +0.0 dB")
for row in log.get("compare_rows", []):
    print("      ", row)
eyes_closed = next((r for r in log.get("compare_rows", []) if str(r[0]).startswith("eyes closed")), None)
check(eyes_closed and float(eyes_closed[4]) > 20, f"eyes closed alpha vs shorted: {eyes_closed and eyes_closed[4]} dB")
eo = next((r for r in log.get("compare_rows", []) if str(r[0]).startswith("eyes open")), None)
check(eo and eo[1] == 2, "the two 'eyes open' captures are averaged (Captures = 2)")
vs_eo = next((r for r in log.get("compare_vs_eyes_open", []) if str(r[0]).startswith("eyes closed")), None)
check(vs_eo and float(vs_eo[4]) > 3, f"eyes closed vs eyes open alpha: {vs_eo and vs_eo[4]} dB")
check(log.get("compare_ch2_rows") == 4, "Compare works for channel 2 too (4 labels)")
check(log.get("countdown_shown") and log.get("stop_enabled_in_run"),
      "Captures = 3: a countdown first (nothing recorded yet), Stop enabled")
check(log.get("run_added") == 3 and "Done: 3 captures" in log.get("run_status", "")
      and log.get("run_numbers") == list(range(log.get("before_run", 0) + 1, log.get("before_run", 0) + 4)),
      f"the run made 3 captures #{log.get('run_numbers')}: {log.get('run_status')}")
check(log.get("stop_added") == 1 and log.get("stopped_clean") and "Stopped after 1 of 5" in log.get("stop_status", ""),
      f"Stop during capture 2 of 5: only 1 saved, buttons back to normal ({log.get('stop_status')})")
RUN_CAPTURES = 3 + 1  # the run + the stopped run's one capture
check(log.get("back_on_start"), "Back returns to the start screen and closes the link")
folder = log.get("folder")
if folder is None:
    check(False, "a capture folder was made")
    sys.exit(1)
files = sorted(p.name for p in folder.iterdir())
print("      files:", files)
rows = list(csv.DictReader(open(folder / "captures.csv", encoding="utf-8")))
check(len(rows) == 2 * (len(PLAN) + RUN_CAPTURES), f"captures.csv: {len(rows)} rows, {len(rows[0])} columns")
check(all(c in rows[0] for c in ("label", "channel", "abs_alpha_uv2", "rel_gamma", "peak_hz", "hjorth_complexity",
                                 "zero_crossings_per_s", "hum_60hz_uv", "uv_per_mv", "raw_file")), "captures.csv has the feature columns")
raw = list(csv.DictReader(open(folder / rows[0]["raw_file"], encoding="utf-8")))
check(len(raw) == 4 * 250 and sum(r["analyzed"] == "1" for r in raw) == 750,
      f"raw file: {len(raw)} samples (1 s warm-up + 3 s analysed)")
meta = json.loads((folder / "meta.json").read_text(encoding="utf-8"))
check(meta["eeg_source"] == "simulated" and len(meta["uv_per_mv"]) == 2, "meta.json: source + per-channel µV/mV")
if SHOTS:
    print("screenshots in", SHOTS)
print("\nALL PASSED" if ok else "\nSOME TESTS FAILED")
sys.exit(0 if ok else 1)
