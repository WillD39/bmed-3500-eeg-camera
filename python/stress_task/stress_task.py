"""
stress_task.py - the stress vs. no-stress EEG study (DATA COLLECTION).

Runs the experiment on the laptop and records the EEG from the XIAO (Stage 7,
env:stream) at the same time. Start it from the project folder, with the
virtual environment active (see docs/04_stress_app.md):

    python python/stress_task/stress_task.py

The flow:
  1. Start screen: participant ID, EEG source, safety checklist
  2. Signal check: live plot of both channels + quality flags
  3. Baseline: fixation cross, eyes open, sit still and relax
  4. Practice: arithmetic, to measure the participant's average response time
  5. Easy condition: blocks of arithmetic + rest, generous time limit, neutral feedback
  6. Hard condition: blocks of arithmetic + rest, tight time limit, negative feedback,
     countdown bar, and a performance bar that always shows the participant
     below a fake "average"
  7. After every block: stress rating, 1 - 10
  8. End screen

Everything is saved in data/<participant_id>_<date>_<time>/ :
  eeg.csv     sample_index, host_time, ch1_mV, ch2_mV
  events.csv  sample_index, host_time, event, details
  meta.json   participant ID, sample rate, gains, firmware info, settings, results

Press Esc at any time to stop the session (everything recorded so far is
kept). F11 switches full screen on/off.

CAPTURE MODE (the other button on the start screen) is for testing the
signal, not for the study: short labelled recordings ("eyes closed",
"off-head shorted", ...) with band powers and time-domain features, saved in
data_captures/<date>_<time>/. See capture_mode.py.

CALIBRATION MODE (the third button) measures each channel's amp gain with a
function generator and a resistor attenuator (NO person connected), saved in
data_captures/calibration/<date>_<time>/; "Save gains" writes calibration.json.
See calibration_mode.py.
"""

from __future__ import annotations

import json
import random
import re
import statistics
import threading
import time
import tkinter as tk
from datetime import datetime
from pathlib import Path
from tkinter import messagebox, ttk

from arithmetic import make_question
from eeg_link import QUALITY_SECONDS, SIMULATED_PORT, EegLink, check_quality, list_serial_ports
from live_plot import LivePlot

APP_VERSION = "1.0.0"

# =============================================================================
#                     SETTINGS: all in app_settings.py
# =============================================================================
# Durations, the task, the debrief text, folders, gains and Capture mode are
# set in app_settings.py (one place for every app setting). They are imported
# here by name, so the rest of this file uses them as before.
from app_settings import (  # noqa: E402
    BASELINE_S, PRACTICE_S, BLOCKS_PER_CONDITION, TASK_BLOCK_S, REST_S,
    QUICK_BASELINE_S, QUICK_PRACTICE_S, QUICK_BLOCKS_PER_CONDITION, QUICK_TASK_BLOCK_S, QUICK_REST_S,
    CONDITION_ORDER, EASY_TIME_LIMIT_FACTOR, HARD_TIME_LIMIT_FACTOR, HARD_MIN_TIME_LIMIT_S,
    PRACTICE_TIME_LIMIT_S, DEFAULT_RT_S, FEEDBACK_S, DIFFICULTY, FAKE_AVERAGE_MIN_PCT, FAKE_AVERAGE_MARGIN_PCT,
    PLOT_SECONDS, SHOW_OPERATOR_STATUS, DEBRIEF_TEXT, DATA_FOLDER,
    CHANNEL_AMP_GAINS, CAPTURE_DEFAULT_SECONDS, CAPTURE_LABELS, CAPTURE_FOLDER,
    CAPTURE_REPEAT_MAX, CAPTURE_COUNTDOWN_S, CAPTURE_REPEAT_GAP_S, CAPTURE_BEEP,
    CLIP_LOW_MV, CLIP_HIGH_MV,
    CALIBRATION_SECONDS, CALIBRATION_SETTLE_S, CALIBRATION_MIN_CYCLES, CALIBRATION_DEFAULT_HZ,
    CALIBRATION_REFERENCE_HZ, CALIBRATION_SWEEP_HZ, CALIBRATION_R_TOP_OHMS, CALIBRATION_R_BOTTOM_OHMS,
    CALIBRATION_FREQUENCY_TOLERANCE, CALIBRATION_RATE_TOLERANCE,
    CALIBRATION_FOLDER, CALIBRATION_FILE, calibrated_amp_gains, resolve_channel_amp_gains,
    AFE_BIAS_MV, BOARD_AMP_GAIN, BOARD_DIVIDER_RATIO,
)

# ---- Colors and fonts ----
BG = "#f4f5f7"
TEXT = "#1d2330"
MUTED = "#6b7280"
RED = "#c62828"
ORANGE = "#e8590c"
GREEN = "#2e7d32"
ACCENT = "#1f6feb"
FONT = "Segoe UI"


def get_durations(quick: bool) -> dict:
    """All durations for this session (the quick-test ones if 'quick')."""
    if quick:
        return {"baseline_s": QUICK_BASELINE_S, "practice_s": QUICK_PRACTICE_S,
                "blocks_per_condition": QUICK_BLOCKS_PER_CONDITION,
                "task_block_s": QUICK_TASK_BLOCK_S, "rest_s": QUICK_REST_S}
    return {"baseline_s": BASELINE_S, "practice_s": PRACTICE_S, "blocks_per_condition": BLOCKS_PER_CONDITION,
            "task_block_s": TASK_BLOCK_S, "rest_s": REST_S}


def digit_from_key(event) -> int | None:
    """The digit 0 - 9 of a key press (top row or number pad), or None."""
    if event.char and event.char in "0123456789":
        return int(event.char)
    if event.keysym.startswith("KP_") and event.keysym[3:].isdigit():
        return int(event.keysym[3:])
    return None


class TaskState:
    """Everything about the arithmetic task that is running right now."""

    def __init__(self, condition: str, block: int | None, end_time: float, limit_s: float | None,
                 style: str, on_done):
        self.condition = condition  # "practice", "easy" or "hard"
        self.block = block          # 1, 2, ... (None for practice)
        self.end_time = end_time    # time.perf_counter() when the block ends
        self.limit_s = limit_s      # time limit per question (None = no limit shown)
        self.style = style          # "neutral" or "stress"
        self.on_done = on_done
        self.question = None
        self.shown_at = 0.0
        self.waiting = False        # True while a question waits for an answer
        self.finished = False


class StressTaskApp:
    def __init__(self, root: tk.Tk):
        self.root = root
        root.title("EEG stress study")
        root.configure(bg=BG)
        root.geometry("1200x820")
        try:
            root.state("zoomed")  # maximized (Windows)
        except tk.TclError:
            pass
        root.protocol("WM_DELETE_WINDOW", self.on_close)
        root.bind("<Key>", self._on_key)
        root.bind("<Escape>", lambda event: self.ask_abort())
        root.bind("<F11>", lambda event: root.attributes("-fullscreen", not root.attributes("-fullscreen")))

        self.container = tk.Frame(root, bg=BG)
        self.container.pack(fill="both", expand=True)
        self.status_label = tk.Label(root, text="", bg=BG, fg=MUTED, font=(FONT, 9), anchor="e")
        if SHOW_OPERATOR_STATUS:
            self.status_label.pack(side="bottom", fill="x", padx=8, pady=2)

        self.rng = random.Random()
        self._timers: list[str] = []   # after() callbacks of the current screen
        self._key_handler = None       # what key presses do on the current screen
        self.screen_name = ""
        self.primary_button = None     # the main button of the current screen

        self.link: EegLink | None = None
        self.session_started = False
        self.session_finished = False
        self.session_dir: Path | None = None
        self.participant_id = ""
        self.quick_test = False
        self.durations = get_durations(False)
        self.started_at = ""
        self.average_rt_s: float | None = None
        self.time_limits_s: dict = {}
        self.results = {c: {"answered": 0, "correct": 0, "timeouts": 0, "unanswered": 0, "rts": [],
                            "correct_rts": []} for c in ("practice", "easy", "hard")}
        self.ratings: list[dict] = []
        self.task: TaskState | None = None
        self._last_received = 0
        self._connect_result: str | None = None
        self._when_connected = None
        self.capture_mode = None       # the CaptureMode screen, while it is open
        self.calibration_mode = None   # the CalibrationMode screen, while it is open

        self._update_status_line()
        self.show_start_screen()

    # =========================================================================
    #                              HELPERS
    # =========================================================================
    def after(self, ms: float, callback):
        """Like root.after, but cancelled automatically when the screen changes."""
        timer = self.root.after(int(ms), callback)
        self._timers.append(timer)
        return timer

    def clear_screen(self, name: str) -> tk.Frame:
        for timer in self._timers:
            try:
                self.root.after_cancel(timer)
            except tk.TclError:
                pass
        self._timers.clear()
        for widget in self.container.winfo_children():
            widget.destroy()
        self._key_handler = None
        self.primary_button = None
        self.screen_name = name
        frame = tk.Frame(self.container, bg=BG)
        frame.place(relx=0.5, rely=0.5, anchor="center")
        return frame

    def label(self, parent, text, size=16, color=TEXT, bold=False, wrap=900, **pack):
        widget = tk.Label(parent, text=text, bg=BG, fg=color, font=(FONT, size, "bold" if bold else "normal"),
                          wraplength=wrap, justify="center")
        widget.pack(**({"pady": 6} | pack))
        return widget

    def mark(self, event: str, details: str = ""):
        if self.link is not None:
            self.link.mark_event(event, details)

    def _on_key(self, event):
        if self._key_handler is not None:
            self._key_handler(event)

    def _update_status_line(self):
        """The small grey line at the bottom: is the EEG coming in?"""
        link = self.link
        if link is not None and self.session_started and not self.session_finished:
            rate = link.samples_received - self._last_received
            self._last_received = link.samples_received
            text = (f"EEG ({link.eeg_source}): {link.samples_written} samples saved  ·  {rate}/s  ·  "
                    f"{link.dropped_total} lost  ·  {self.session_dir.name}")
            color = MUTED
            problem = link.problem()
            if problem:
                text = "EEG PROBLEM: " + problem + "   ·   " + text
                color = RED
            elif link.dropped_total:
                color = ORANGE
            self.status_label.config(text=text, fg=color)
        self.root.after(1000, self._update_status_line)

    # =========================================================================
    #                          1. START SCREEN
    # =========================================================================
    def show_start_screen(self):
        frame = self.clear_screen("start")
        self.label(frame, "EEG stress study", 26, bold=True)
        self.label(frame, "Operator setup", 14, MUTED, pady=(0, 16))

        form = tk.Frame(frame, bg=BG)
        form.pack(pady=4)
        self.pid_var = tk.StringVar()
        tk.Label(form, text="Participant ID:", bg=BG, font=(FONT, 12)).grid(row=0, column=0, sticky="e", padx=6, pady=6)
        pid_entry = tk.Entry(form, textvariable=self.pid_var, font=(FONT, 12), width=16)
        pid_entry.grid(row=0, column=1, sticky="w", pady=6)
        tk.Label(form, text="A code like P01. Never a name.", bg=BG, fg=MUTED, font=(FONT, 10)).grid(
            row=0, column=2, sticky="w", padx=6)

        tk.Label(form, text="EEG source:", bg=BG, font=(FONT, 12)).grid(row=1, column=0, sticky="e", padx=6, pady=6)
        self.port_var = tk.StringVar()
        self.port_box = ttk.Combobox(form, textvariable=self.port_var, state="readonly", width=48, font=(FONT, 11))
        self.port_box.grid(row=1, column=1, columnspan=2, sticky="w", pady=6)
        tk.Button(form, text="Refresh", command=self._refresh_ports, font=(FONT, 10)).grid(row=1, column=3, padx=6)

        self.fake_var = tk.BooleanVar(value=False)
        self.fake_check = tk.Checkbutton(form, text="Fake EEG (no hardware)", variable=self.fake_var, bg=BG,
                                         font=(FONT, 12), activebackground=BG)
        self.fake_check.grid(row=2, column=1, columnspan=3, sticky="w")
        tk.Label(form, text="The board sends a made-up EEG signal (no amp boards needed). Choose "
                            f"\"{SIMULATED_PORT}\" above to test without the XIAO too.",
                 bg=BG, fg=MUTED, font=(FONT, 10), wraplength=600, justify="left").grid(
            row=3, column=1, columnspan=3, sticky="w", padx=(22, 0))

        self.quick_var = tk.BooleanVar(value=False)
        tk.Checkbutton(form, text="Quick test (short durations, whole flow in ~3 minutes)", variable=self.quick_var,
                       bg=BG, font=(FONT, 12), activebackground=BG).grid(row=4, column=1, columnspan=3, sticky="w",
                                                                          pady=(10, 0))

        safety = tk.LabelFrame(frame, text=" Safety checklist (both required) ", bg=BG, font=(FONT, 12, "bold"),
                               padx=16, pady=10)
        safety.pack(pady=18, fill="x")
        self.battery_var = tk.BooleanVar(value=False)
        self.consent_var = tk.BooleanVar(value=False)
        tk.Checkbutton(safety, text="Laptop is unplugged from the wall charger (running on battery)",
                       variable=self.battery_var, bg=BG, font=(FONT, 12), activebackground=BG).pack(anchor="w")
        tk.Checkbutton(safety, text="Participant has given consent", variable=self.consent_var, bg=BG,
                       font=(FONT, 12), activebackground=BG).pack(anchor="w")

        buttons = tk.Frame(frame, bg=BG)
        buttons.pack(pady=8)
        self.start_button = tk.Button(buttons, text="Start session", font=(FONT, 14, "bold"), width=18,
                                      command=self._on_start_clicked)
        self.start_button.pack(side="left", padx=8)
        self.capture_button = tk.Button(buttons, text="Capture mode (signal tests)", font=(FONT, 12), width=24,
                                        command=self._on_capture_clicked)
        self.capture_button.pack(side="left", padx=8)
        self.calibration_button = tk.Button(buttons, text="Calibration (amp gain)", font=(FONT, 12), width=20,
                                            command=self._on_calibration_clicked)
        self.calibration_button.pack(side="left", padx=8)
        self.primary_button = self.start_button
        self.start_message = self.label(frame, "", 11, MUTED)
        self.label(frame, "Capture mode records short labelled tests (noise floor, eyes open/closed, ...) "
                          "instead of a study session. It needs only the EEG source and the battery item. "
                          "Calibration measures each channel's amp gain with a function generator: NO person "
                          "connected (it needs only the EEG source).",
                   10, MUTED, wrap=760, pady=(0, 4))

        for var in (self.pid_var, self.port_var, self.fake_var, self.battery_var, self.consent_var):
            var.trace_add("write", lambda *args: self._update_start_button())
        self._refresh_ports()
        pid_entry.focus_set()

    def _refresh_ports(self):
        self._ports = {description: device for device, description in list_serial_ports()}
        self.port_box["values"] = list(self._ports) + [SIMULATED_PORT]
        if self.port_var.get() not in self.port_box["values"]:
            self.port_var.set(next(iter(self._ports), SIMULATED_PORT))

    def _start_problem(self) -> str:
        """Why Start can't be pressed yet ('' = it can)."""
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,20}", self.pid_var.get().strip()):
            return "Enter a participant ID: 1 - 20 letters, digits, - or _ (no spaces, never a name)."
        if not self.port_var.get():
            return "Choose the EEG source."
        if not (self.battery_var.get() and self.consent_var.get()):
            return "Tick both safety items to continue."
        return ""

    def _capture_problem(self) -> str:
        """Why Capture mode can't start yet ('' = it can). No ID or consent needed:
        it's a signal test, not the study. Electrical safety still applies."""
        if not self.port_var.get():
            return "Choose the EEG source."
        if not self.battery_var.get():
            return "Tick \"Laptop is unplugged\" to use Capture mode."
        return ""

    def _update_start_button(self):
        simulated = self.port_var.get() == SIMULATED_PORT
        if simulated and not self.fake_var.get():
            self.fake_var.set(True)  # no board = always fake (only set it once: setting it calls this again)
        self.fake_check.config(state="disabled" if simulated else "normal")
        problem = self._start_problem()
        self.start_button.config(state="disabled" if problem else "normal")
        self.capture_button.config(state="disabled" if self._capture_problem() else "normal")
        # Calibration: only the source. Nobody may be connected (the generator is
        # mains-powered), which the calibration screen makes the operator confirm.
        self.calibration_button.config(state="normal" if self.port_var.get() else "disabled")
        self.start_message.config(text=problem, fg=MUTED)

    def _on_start_clicked(self):
        if self._start_problem():
            return
        self._connect(self._begin_session)

    def _on_capture_clicked(self):
        if self._capture_problem():
            return
        self._connect(self._begin_capture_mode)

    def _on_calibration_clicked(self):
        if not self.port_var.get():
            return
        self._connect(self._begin_calibration_mode)

    def _connect(self, when_connected):
        """Connects to the board in the background, then calls when_connected()."""
        self.start_button.config(state="disabled")
        self.capture_button.config(state="disabled")
        self.calibration_button.config(state="disabled")
        self.start_message.config(text="Connecting to the EEG board...", fg=MUTED)
        choice = self.port_var.get()
        port = None if choice == SIMULATED_PORT else self._ports.get(choice)
        self.link = EegLink(port=port, use_fake=self.fake_var.get())
        self._connect_result = None
        self._when_connected = when_connected

        def connect_in_background():
            try:
                self.link.connect()
                self._connect_result = "ok"
            except Exception as exc:
                self._connect_result = str(exc)

        threading.Thread(target=connect_in_background, daemon=True).start()
        self._wait_for_connection()

    def _wait_for_connection(self):
        if self._connect_result is None:
            self.after(100, self._wait_for_connection)
            return
        if self._connect_result != "ok":
            self.start_message.config(text=self._connect_result, fg=RED)
            self.link = None
            self._update_start_button()
            return
        self._when_connected()

    # =========================================================================
    #                 CAPTURE MODE (signal tests, see capture_mode.py)
    # =========================================================================
    def channel_gains(self) -> tuple[list[float], float]:
        """([amp gain CH1, amp gain CH2], divider ratio). Per channel, first match:
        CHANNEL_AMP_GAINS (app_settings.py), the gain Calibration mode saved
        (calibration.json), the gain the board reports (AMP_GAIN)."""
        gains = [gain for gain, _ in self.channel_gain_sources()]
        info = self.link.info if self.link else {}
        divider = float(info.get("divider_ratio") or BOARD_DIVIDER_RATIO)
        return gains, divider

    def channel_gain_sources(self) -> tuple:
        """((gain CH1, where it came from), (gain CH2, where it came from))"""
        info = self.link.info if self.link else {}
        board_gain = float(info.get("amp_gain") or BOARD_AMP_GAIN)
        return resolve_channel_amp_gains(CHANNEL_AMP_GAINS, calibrated_amp_gains(CALIBRATION_FILE), board_gain)

    def _begin_capture_mode(self):
        try:
            from capture_mode import CaptureMode  # needs numpy, scipy and matplotlib
        except ImportError as exc:
            self.start_message.config(text=f"Capture mode needs more Python packages ({exc}). Run:  "
                                           "pip install -r python\\requirements.txt", fg=RED)
            self.link.close()
            self.link = None
            self._update_start_button()
            return
        gains, divider = self.channel_gains()
        self.link.start_stream()  # data for the plot and captures, but no session recording
        self.capture_mode = CaptureMode(self, self.link, gains, divider, folder=CAPTURE_FOLDER,
                                        labels=CAPTURE_LABELS, default_seconds=CAPTURE_DEFAULT_SECONDS,
                                        repeat_max=CAPTURE_REPEAT_MAX, countdown_s=CAPTURE_COUNTDOWN_S,
                                        gap_s=CAPTURE_REPEAT_GAP_S, beep=CAPTURE_BEEP)

    def leave_capture_mode(self):
        """Back to the start screen (called by Capture mode's Back button)."""
        if self.link is not None:
            self.link.stop()
            self.link = None
        self.capture_mode = None
        self.show_start_screen()

    # =========================================================================
    #           CALIBRATION MODE (amp gain, see calibration_mode.py)
    # =========================================================================
    def _begin_calibration_mode(self):
        try:
            from calibration_mode import CalibrationMode  # needs numpy and matplotlib
        except ImportError as exc:
            self.start_message.config(text=f"Calibration mode needs more Python packages ({exc}). Run:  "
                                           "pip install -r python\\requirements.txt", fg=RED)
            self.link.close()
            self.link = None
            self._update_start_button()
            return
        info = self.link.info
        settings = {
            "seconds": CALIBRATION_SECONDS, "settle_s": CALIBRATION_SETTLE_S, "min_cycles": CALIBRATION_MIN_CYCLES,
            "default_hz": CALIBRATION_DEFAULT_HZ, "reference_hz": CALIBRATION_REFERENCE_HZ,
            "sweep_hz": CALIBRATION_SWEEP_HZ, "r_top_ohms": CALIBRATION_R_TOP_OHMS,
            "r_bottom_ohms": CALIBRATION_R_BOTTOM_OHMS, "bias_mv": AFE_BIAS_MV,
            "frequency_tolerance": CALIBRATION_FREQUENCY_TOLERANCE, "rate_tolerance": CALIBRATION_RATE_TOLERANCE,
            "clip_low_mv": CLIP_LOW_MV, "clip_high_mv": CLIP_HIGH_MV,
            "folder": CALIBRATION_FOLDER, "calibration_file": CALIBRATION_FILE,
        }
        self.link.start_stream()  # data for the plot and the measurements, but no session recording
        self.calibration_mode = CalibrationMode(self, self.link, float(info.get("divider_ratio") or BOARD_DIVIDER_RATIO),
                                                float(info.get("amp_gain") or BOARD_AMP_GAIN), settings)

    def leave_calibration_mode(self):
        """Back to the start screen (called by Calibration mode's Back button)."""
        if self.link is not None:
            self.link.stop()
            self.link = None
        self.calibration_mode = None
        self.show_start_screen()

    def _begin_session(self):
        self.participant_id = self.pid_var.get().strip()
        self.quick_test = self.quick_var.get()
        self.durations = get_durations(self.quick_test)
        stamp = datetime.now().strftime("%Y-%m-%d_%H-%M-%S")
        self.session_dir = DATA_FOLDER / f"{self.participant_id}_{stamp}"
        self.session_dir.mkdir(parents=True, exist_ok=False)
        self.started_at = datetime.now().isoformat(timespec="seconds")
        self.link.start_recording(self.session_dir, time.perf_counter())
        self.session_started = True
        self.mark("session_start", f"participant={self.participant_id}; eeg_source={self.link.eeg_source}; "
                                   f"quick_test={self.quick_test}")
        self.write_meta(completed=False)
        self.show_signal_check()

    # =========================================================================
    #                          2. SIGNAL CHECK
    # =========================================================================
    def show_signal_check(self):
        frame = self.clear_screen("signal_check")
        self.mark("signal_check_start")
        self.label(frame, "Signal check (operator)", 22, bold=True)
        self.label(frame, "Both channels should move a little all the time, without CLIPPING or FLAT LINE. "
                          "Ask the participant to blink and clench the jaw: Fp1/Fp2 sit on the forehead, so "
                          "you should see big changes. Continue when the signal is calm and both say OK.",
                   12, MUTED, wrap=1000)
        if self.link.use_fake:
            self.label(frame, "FAKE EEG - not a real signal", 14, ORANGE, bold=True)
        # The live plot (live_plot.py): each channel with its own scale, redrawn 10x per second
        self.plot = LivePlot(frame, self.link, self._channel_names(), self.after, width=1100, height=420,
                             seconds=PLOT_SECONDS)
        self.plot.canvas.pack(pady=8)
        self._quality_labels = [self.label(frame, "", 13, MUTED, wrap=1100, pady=2) for _ in range(2)]
        self.primary_button = tk.Button(frame, text="Signal looks good - continue to baseline",
                                        font=(FONT, 13, "bold"), command=self._end_signal_check)
        self.primary_button.pack(pady=10)
        self._show_quality()

    def _channel_names(self) -> tuple[str, str]:
        info = self.link.info if self.link else {}
        return (f"CH1 ({info.get('ch1_electrode', 'Fp1')}, A0)", f"CH2 ({info.get('ch2_electrode', 'Fp2')}, A1)")

    def _show_quality(self):
        samples = self.link.recent_samples(QUALITY_SECONDS)
        for ch in range(2):
            q = check_quality([s[ch] for s in samples], self.link.sample_rate_hz)
            ok = q["flags"] == ["OK"]
            self._quality_labels[ch].config(
                text=f"{self._channel_names()[ch]}:  {', '.join(q['flags'])}     "
                     f"level {q['dc']:.0f} mV  ·  signal {q['rms']:.1f} mV RMS  ·  60 Hz {q['hum']:.1f} mV",
                fg=GREEN if ok else RED)
        self.after(500, self._show_quality)

    def _end_signal_check(self):
        samples = self.link.recent_samples(QUALITY_SECONDS)
        flags = [",".join(check_quality([s[ch] for s in samples], self.link.sample_rate_hz)["flags"])
                 for ch in range(2)]
        self.mark("signal_check_end", f"ch1={flags[0]}; ch2={flags[1]}")
        d = self.durations["baseline_s"]
        self.show_instructions(
            "Rest with your eyes open",
            f"For the next {self._duration_text(d)}, look at the cross in the middle of the screen. "
            "Keep your eyes open, sit still and relax.",
            self.show_baseline)

    # =========================================================================
    #                    INSTRUCTIONS (before each part)
    # =========================================================================
    def show_instructions(self, title: str, text: str, on_continue):
        frame = self.clear_screen("instructions")
        self.label(frame, title, 26, bold=True)
        self.label(frame, text, 18, wrap=900, pady=20)
        self.label(frame, "Press the SPACE bar (or click Start) when you are ready.", 13, MUTED)
        self.primary_button = tk.Button(frame, text="Start", font=(FONT, 16, "bold"), width=10, command=on_continue)
        self.primary_button.pack(pady=12)

        def on_key(event):
            if event.keysym in ("space", "Return", "KP_Enter"):
                on_continue()

        self._key_handler = on_key

    @staticmethod
    def _duration_text(seconds: float) -> str:
        if seconds >= 60 and seconds % 60 == 0:
            minutes = int(seconds // 60)
            return f"{minutes} minute{'s' if minutes != 1 else ''}"
        return f"{seconds:.0f} seconds"

    # =========================================================================
    #                        3. BASELINE (and rest)
    # =========================================================================
    def show_fixation(self, name: str, text: str):
        frame = self.clear_screen(name)
        tk.Label(frame, text="+", bg=BG, fg=TEXT, font=(FONT, 110, "bold")).pack()
        self.label(frame, text, 20, MUTED)

    def show_baseline(self):
        self.show_fixation("baseline", "Sit still and relax.")
        d = self.durations["baseline_s"]
        self.mark("baseline_start", f"duration_s={d}")

        def done():
            self.mark("baseline_end")
            self.show_instructions(
                "Practice",
                "Solve each problem in your head and give the answer (0 - 9) with the number keys, or click "
                f"it. Answer as quickly and accurately as you can. This takes "
                f"{self._duration_text(self.durations['practice_s'])}.",
                self.start_practice)

        self.after(d * 1000, done)

    # =========================================================================
    #                             4. PRACTICE
    # =========================================================================
    def start_practice(self):
        d = self.durations["practice_s"]
        self.mark("practice_start", f"duration_s={d}")
        self.run_task("practice", None, d, PRACTICE_TIME_LIMIT_S, "neutral", self.end_practice)

    def end_practice(self):
        r = self.results["practice"]
        if len(r["correct_rts"]) >= 3:
            self.average_rt_s = statistics.mean(r["correct_rts"])
        elif r["rts"]:
            self.average_rt_s = statistics.mean(r["rts"])
        else:
            self.average_rt_s = DEFAULT_RT_S
        hard_limit = max(HARD_MIN_TIME_LIMIT_S, HARD_TIME_LIMIT_FACTOR * self.average_rt_s)
        easy_limit = max(EASY_TIME_LIMIT_FACTOR * self.average_rt_s, hard_limit)  # easy is never the shorter one
        self.time_limits_s = {"easy": easy_limit, "hard": hard_limit}
        self.mark("practice_end", f"average_rt_ms={self.average_rt_s * 1000:.0f}; "
                                  f"easy_limit_ms={self.time_limits_s['easy'] * 1000:.0f}; "
                                  f"hard_limit_ms={self.time_limits_s['hard'] * 1000:.0f}; "
                                  f"answered={r['answered']}; correct={r['correct']}; timeouts={r['timeouts']}")
        self.write_meta(completed=False)
        self.start_condition(0)

    # =========================================================================
    #                      5./6. EASY AND HARD CONDITIONS
    # =========================================================================
    def start_condition(self, position: int):
        if position >= len(CONDITION_ORDER):
            self.finish_session()
            return
        condition = CONDITION_ORDER[position]
        n = self.durations["blocks_per_condition"]
        if condition == "easy":
            text = (f"Next: {n} short blocks of problems. Take your time. After each block you will rate how "
                    "stressed you felt, and then rest for a moment.")
        else:
            text = (f"Next: {n} short blocks of problems. This time each problem has a time limit, shown by "
                    "the bar under it. Try to answer correctly before it runs out, and try to keep up with "
                    "the average participant. After each block you will rate how stressed you felt.")
        self.show_instructions("Next part", text, lambda: self.start_block(position, 1))

    def start_block(self, position: int, block: int):
        condition = CONDITION_ORDER[position]
        if block == 1:
            self.mark("condition_start", f"condition={condition}; "
                                         f"time_limit_ms={self.time_limits_s[condition] * 1000:.0f}")
        self.mark("block_start", f"condition={condition}; block={block}")
        if condition == "hard":
            self.link.set_fake_stress(True)  # (fake EEG only: switch the fake signal to "stressed")
        self.run_task(condition, block, self.durations["task_block_s"], self.time_limits_s[condition],
                      "stress" if condition == "hard" else "neutral",
                      lambda: self.end_block(position, block))

    def end_block(self, position: int, block: int):
        condition = CONDITION_ORDER[position]
        self.mark("block_end", f"condition={condition}; block={block}")
        if condition == "hard":
            self.link.set_fake_stress(False)
        self.show_rating(condition, block, lambda: self.show_rest(position, block))

    def show_rest(self, position: int, block: int):
        condition = CONDITION_ORDER[position]
        self.show_fixation("rest", "Rest. Look at the cross and relax.")
        self.mark("rest_start", f"condition={condition}; block={block}; duration_s={self.durations['rest_s']}")

        def done():
            self.mark("rest_end", f"condition={condition}; block={block}")
            if block < self.durations["blocks_per_condition"]:
                self.start_block(position, block + 1)
            else:
                self.mark("condition_end", f"condition={condition}")
                self.start_condition(position + 1)

        self.after(self.durations["rest_s"] * 1000, done)

    # =========================================================================
    #                      THE ARITHMETIC TASK SCREEN
    # =========================================================================
    def run_task(self, condition: str, block: int | None, duration_s: float, limit_s: float | None,
                 style: str, on_done):
        frame = self.clear_screen(f"task_{condition}")
        self.task = TaskState(condition, block, time.perf_counter() + duration_s, limit_s, style, on_done)
        heading = "Practice" if block is None else f"Block {block} of {self.durations['blocks_per_condition']}"
        self.label(frame, heading, 13, MUTED)

        self.performance_canvas = None
        if style == "stress":
            self.performance_canvas = tk.Canvas(frame, width=700, height=80, bg=BG, highlightthickness=0)
            self.performance_canvas.pack(pady=(0, 16))
            self._draw_performance()

        self.question_label = tk.Label(frame, text="", bg=BG, fg=TEXT, font=(FONT, 64, "bold"))
        self.question_label.pack(pady=(10, 4))

        self.countdown_canvas = None
        if style == "stress":
            self.countdown_canvas = tk.Canvas(frame, width=600, height=18, bg="#e1e4ea", highlightthickness=0)
            self.countdown_canvas.pack(pady=6)
            self._countdown_bar = self.countdown_canvas.create_rectangle(0, 0, 600, 18, fill=GREEN, width=0)

        self.feedback_label = tk.Label(frame, text="", bg=BG, fg=MUTED, font=(FONT, 28, "bold"))
        self.feedback_label.pack(pady=8)

        pad = tk.Frame(frame, bg=BG)
        pad.pack(pady=10)
        self.digit_buttons = []
        for i, digit in enumerate((1, 2, 3, 4, 5, 6, 7, 8, 9, 0)):
            button = tk.Button(pad, text=str(digit), font=(FONT, 26, "bold"), width=3,
                               command=lambda d=digit: self.answer(d))
            button.grid(row=i // 5, column=i % 5, padx=6, pady=6)
            self.digit_buttons.append(button)
        self.label(frame, "Type the answer with the number keys, or click it.", 12, MUTED)

        def on_key(event):
            digit = digit_from_key(event)
            if digit is not None:
                self.answer(digit)

        self._key_handler = on_key
        self.next_question()
        self._task_tick()

    def _details(self, extra: str = "") -> str:
        t = self.task
        block = "" if t.block is None else f"; block={t.block}"
        return f"condition={t.condition}{block}; question={t.question.ascii}; correct_answer={t.question.answer}" + extra

    def next_question(self):
        t = self.task
        if t is None or t.finished:
            return
        if time.perf_counter() >= t.end_time:
            self.finish_task()
            return
        t.question = make_question(DIFFICULTY[t.condition], self.rng)
        self.question_label.config(text=f"{t.question.text} = ?")
        self.feedback_label.config(text="")
        for button in self.digit_buttons:
            button.config(state="normal")
        self.root.update_idletasks()  # draw the question first, then start its clock
        t.shown_at = time.perf_counter()
        t.waiting = True
        self.mark("question_shown", self._details())

    def answer(self, digit: int):
        t = self.task
        if t is None or not t.waiting or t.finished:
            return
        rt = time.perf_counter() - t.shown_at
        t.waiting = False
        correct = digit == t.question.answer
        r = self.results[t.condition]
        r["answered"] += 1
        r["rts"].append(rt)
        if correct:
            r["correct"] += 1
            r["correct_rts"].append(rt)
        self.mark("question_answered", self._details(f"; answer={digit}; correct={'yes' if correct else 'no'}; "
                                                     f"rt_ms={rt * 1000:.0f}"))
        self._show_feedback("correct" if correct else "wrong")

    def _timeout(self):
        t = self.task
        t.waiting = False
        self.results[t.condition]["timeouts"] += 1
        self.mark("question_timeout", self._details(f"; time_limit_ms={t.limit_s * 1000:.0f}"))
        self._show_feedback("timeout")

    def _show_feedback(self, kind: str):
        stress = self.task.style == "stress"
        if kind == "correct":
            text, color = "Correct", MUTED
        elif stress:
            text, color = ("Wrong", RED) if kind == "wrong" else ("Too slow", RED)
        else:
            text, color = ("Incorrect", MUTED) if kind == "wrong" else ("Time is up", MUTED)
        self.feedback_label.config(text=text, fg=color, font=(FONT, 40 if color == RED else 28, "bold"))
        for button in self.digit_buttons:
            button.config(state="disabled")
        if self.performance_canvas is not None:
            self._draw_performance()
        self.after(FEEDBACK_S * 1000, self.next_question)

    def _task_tick(self):
        """Runs every 30 ms: ends the block on time, times out slow answers,
        and shrinks the countdown bar."""
        t = self.task
        if t is None or t.finished:
            return
        now = time.perf_counter()
        if now >= t.end_time:
            self.finish_task()
            return
        if t.waiting and t.limit_s is not None and now - t.shown_at >= t.limit_s:
            self._timeout()
        if self.countdown_canvas is not None:
            left = max(0.0, 1.0 - (now - t.shown_at) / t.limit_s) if t.waiting else 0.0
            color = GREEN if left > 0.5 else (ORANGE if left > 0.25 else RED)
            self.countdown_canvas.coords(self._countdown_bar, 0, 0, 600 * left, 18)
            self.countdown_canvas.itemconfigure(self._countdown_bar, fill=color)
        self.after(30, self._task_tick)

    def finish_task(self):
        t = self.task
        if t is None or t.finished:
            return
        t.finished = True
        if t.waiting:  # a question was still on screen when the time ran out
            t.waiting = False
            self.results[t.condition]["unanswered"] += 1
            self.mark("question_unanswered", self._details("; reason=end_of_block"))
        self.task = None
        t.on_done()

    def _draw_performance(self):
        """Hard condition: the participant's score, always below a fake 'average'."""
        r = self.results["hard"]
        total = r["answered"] + r["timeouts"]
        you = 100.0 * r["correct"] / total if total else 0.0
        average = min(98.0, max(FAKE_AVERAGE_MIN_PCT, you + FAKE_AVERAGE_MARGIN_PCT))
        c = self.performance_canvas
        c.delete("all")
        x0, x1, y0, y1 = 20, 680, 26, 50
        to_x = lambda pct: x0 + (x1 - x0) * pct / 100.0
        c.create_rectangle(x0, y0, x1, y1, fill="#e1e4ea", width=0)
        c.create_rectangle(x0, y0, to_x(you), y1, fill=ORANGE if you < 50 else "#f0a33a", width=0)
        c.create_line(to_x(average), y0 - 8, to_x(average), y1 + 8, fill=GREEN, width=4)
        c.create_text(to_x(average), y0 - 12, text="Average", fill=GREEN, font=(FONT, 11, "bold"), anchor="s")
        c.create_text(x0, y1 + 16, text=f"You: {you:.0f}% correct", fill=TEXT, font=(FONT, 12, "bold"), anchor="w")
        c.create_text(x1, y1 + 16, text=f"Average participant: {average:.0f}%", fill=GREEN, font=(FONT, 12),
                      anchor="e")

    # =========================================================================
    #                          7. STRESS RATING
    # =========================================================================
    def show_rating(self, condition: str, block: int, on_done):
        frame = self.clear_screen("rating")
        self.label(frame, "How stressed did you feel during that block?", 24, bold=True, pady=(0, 24))
        self.rating_scale = tk.Scale(frame, from_=1, to=10, orient="horizontal", length=700, resolution=1,
                                     tickinterval=1, showvalue=True, font=(FONT, 14), bg=BG,
                                     highlightthickness=0, troughcolor="#d8dde5", sliderlength=36, width=26)
        self.rating_scale.set(5)
        self.rating_scale.pack()
        ends = tk.Frame(frame, bg=BG, width=700)
        ends.pack(fill="x", padx=10)
        tk.Label(ends, text="1 = not stressed at all", bg=BG, fg=MUTED, font=(FONT, 12)).pack(side="left")
        tk.Label(ends, text="10 = extremely stressed", bg=BG, fg=MUTED, font=(FONT, 12)).pack(side="right")
        self.label(frame, "Move the slider (or press a number key: 1 - 9, 0 = 10), then click Continue.", 12,
                   MUTED, pady=(20, 4))
        self._rating_touched = False
        self._rating_shown_at = time.perf_counter()

        def submit():
            if not self._rating_touched:
                return
            value = int(self.rating_scale.get())
            rt_ms = (time.perf_counter() - self._rating_shown_at) * 1000
            self.ratings.append({"condition": condition, "block": block, "value": value})
            self.mark("rating", f"condition={condition}; block={block}; value={value}; response_time_ms={rt_ms:.0f}")
            on_done()

        self.primary_button = tk.Button(frame, text="Continue", font=(FONT, 16, "bold"), width=10,
                                        state="disabled", command=submit)
        self.primary_button.pack(pady=12)
        # Any click or drag on the slider counts as an answer
        self.rating_scale.bind("<ButtonPress-1>", lambda event: self._touch_rating())
        self.rating_scale.bind("<B1-Motion>", lambda event: self._touch_rating())

        def on_key(event):
            digit = digit_from_key(event)
            if digit is not None:
                self.set_rating(10 if digit == 0 else digit)
            elif event.keysym in ("Return", "KP_Enter"):
                submit()

        self._key_handler = on_key

    def _touch_rating(self):
        self._rating_touched = True
        self.primary_button.config(state="normal")

    def set_rating(self, value: int):
        self.rating_scale.set(value)
        self._touch_rating()

    # =========================================================================
    #                    8. END (and stopping early)
    # =========================================================================
    def finish_session(self, aborted: bool = False):
        if self.session_finished:
            return
        self.session_finished = True
        if self.task is not None:
            self.task.finished = True
        if self.link is not None:
            self.link.set_fake_stress(False)
            self.mark("session_aborted" if aborted else "session_end")
            self.link.stop()
        self.write_meta(completed=not aborted)
        frame = self.clear_screen("end")
        self.label(frame, "Session stopped." if aborted else "Done, thank you.", 32, bold=True)
        if not aborted:
            self.label(frame, DEBRIEF_TEXT, 15, MUTED, wrap=850, pady=20)
        self.label(frame, f"(Operator: data saved in data/{self.session_dir.name})", 11, MUTED, pady=(30, 4))
        self.primary_button = tk.Button(frame, text="Close", font=(FONT, 13), width=10, command=self.root.destroy)
        self.primary_button.pack(pady=8)
        self.status_label.config(text="")

    def ask_abort(self):
        if not self.session_started or self.session_finished:
            return
        if messagebox.askyesno("Stop the session?",
                               "Stop the session now?\n\nEverything recorded so far is saved."):
            self.finish_session(aborted=True)

    def on_close(self):
        if self.session_started and not self.session_finished:
            if not messagebox.askyesno("Stop the session?",
                                       "The session is still running. Stop it and close?\n\n"
                                       "Everything recorded so far is saved."):
                return
            self.finish_session(aborted=True)
        elif self.link is not None and not self.session_started:
            self.link.stop()  # (Capture mode, or still on the start screen)
        self.root.destroy()

    # =========================================================================
    #                             meta.json
    # =========================================================================
    def write_meta(self, completed: bool):
        """Saves (or updates) meta.json: who, what, how, and a summary of the results."""
        if self.session_dir is None:
            return
        link = self.link
        info = link.info if link else {}
        results = {}
        for condition, r in self.results.items():
            results[condition] = {
                "answered": r["answered"], "correct": r["correct"], "timeouts": r["timeouts"],
                "unanswered_at_block_end": r["unanswered"],
                "accuracy": round(r["correct"] / (r["answered"] + r["timeouts"]), 3)
                if r["answered"] + r["timeouts"] else None,
                "mean_rt_ms": round(statistics.mean(r["rts"]) * 1000) if r["rts"] else None,
                "mean_correct_rt_ms": round(statistics.mean(r["correct_rts"]) * 1000) if r["correct_rts"] else None,
            }
        meta = {
            "participant_id": self.participant_id,
            "session_folder": self.session_dir.name,
            "app_version": APP_VERSION,
            "started_at": self.started_at,
            "updated_at": datetime.now().isoformat(timespec="seconds"),
            "completed": completed,
            "quick_test": self.quick_test,
            "eeg_source": link.eeg_source if link else None,  # real, fake_on_board or simulated
            "fake_eeg": link.use_fake if link else None,
            "port": link.port if link else None,
            "sample_rate_hz": info.get("sample_rate_hz"),
            "amp_gain": info.get("amp_gain"),
            "divider_ratio": info.get("divider_ratio"),
            "total_gain": info.get("total_gain"),
            # The per-channel gains the app uses (CHANNEL_AMP_GAINS, else calibration.json, else
            # the board's amp_gain) and where each came from. (The analysis uses amp_gain for now.)
            "channel_amp_gains": [gain for gain, _ in self.channel_gain_sources()],
            "channel_amp_gains_source": [source for _, source in self.channel_gain_sources()],
            "units": info.get("units"),
            "channels": {"ch1": info.get("ch1_electrode", "Fp1"), "ch2": info.get("ch2_electrode", "Fp2")},
            "firmware": info,
            "average_practice_rt_s": round(self.average_rt_s, 3) if self.average_rt_s else None,
            "time_limits_s": {k: round(v, 3) for k, v in self.time_limits_s.items()},
            "durations_s": self.durations,
            "settings": {
                "condition_order": list(CONDITION_ORDER), "easy_time_limit_factor": EASY_TIME_LIMIT_FACTOR,
                "hard_time_limit_factor": HARD_TIME_LIMIT_FACTOR, "hard_min_time_limit_s": HARD_MIN_TIME_LIMIT_S,
                "practice_time_limit_s": PRACTICE_TIME_LIMIT_S, "default_rt_s": DEFAULT_RT_S,
                "feedback_s": FEEDBACK_S, "difficulty": DIFFICULTY,
                "fake_average_min_pct": FAKE_AVERAGE_MIN_PCT, "fake_average_margin_pct": FAKE_AVERAGE_MARGIN_PCT,
            },
            "results": results,
            "ratings": self.ratings,
            "recording": {
                "samples_written": link.samples_written if link else 0,
                "dropped_samples": link.dropped_total if link else 0,
                "stream_restarts": link.restarts if link else 0,
                "reconnects": link.reconnects if link else 0,
                "connection_error": link.error if link else "",
            },
            "files": {"eeg": "eeg.csv (sample_index, host_time, ch1_mV, ch2_mV)",
                      "events": "events.csv (sample_index, host_time, event, details)"},
        }
        (self.session_dir / "meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")


def main():
    try:  # sharp text on high-resolution Windows screens
        import ctypes
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except Exception:
        pass
    root = tk.Tk()
    StressTaskApp(root)
    root.mainloop()


if __name__ == "__main__":
    main()
