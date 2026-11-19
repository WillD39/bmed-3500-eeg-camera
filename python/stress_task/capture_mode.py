"""
capture_mode.py - CAPTURE MODE: short, labelled recordings for checking the
EEG signal (not part of the stress study).

Start it with the "Capture mode (signal tests)" button on the start screen.
Typical uses:
    noise floor      amp inputs shorted together, or all electrodes on a
                     saline-soaked sponge: how much noise the amp + ADC add
    eyes open/closed on a person: alpha (8-13 Hz) should grow with eyes closed
    blink, jaw clench  what the artifacts look like
"Captures" = how many back-to-back captures one click makes (e.g. 20 x 10 s of
eyes closed): a run starts after a 3-2-1 countdown (with beeps) and the Stop
button ends it early. Each capture of a run is saved like a single one.
For each capture (default 10 s, both channels) it computes, per channel, the
numbers in capture_features.py: absolute + relative band power (delta, theta,
alpha, beta, gamma), the peak frequency, and the time-domain features (RMS,
peak-to-peak, variance, zero crossings, Hjorth mobility + complexity), all
in µV at the electrodes (using each channel's amp gain).

The screen:
    live plot | label, duration, number of captures, Capture + Stop buttons
    tab "Captures"          every capture, both channels, all numbers
    tab "Band power chart"  bar chart of band power per capture
    tab "Compare"           every label's band power relative to a reference
                            label, in dB (e.g. eyes closed vs. off-head shorted
                            = signal-to-noise ratio per band)

Saved in data_captures/<date>_<time>/ (git-ignored):
    captures.csv            one row per capture and channel, every feature
    capture_01_<label>.csv  the raw samples of each capture
    meta.json               source, gains, and how the numbers were computed
"""

from __future__ import annotations

import csv
import json
import re
import time
import tkinter as tk
import warnings
from datetime import datetime
from pathlib import Path
from tkinter import ttk

import numpy as np
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
from matplotlib.figure import Figure

import capture_features as cf
from eeg_link import SIM_MODES
from live_plot import LivePlot

# ---- Colors (the app's, plus a chart palette) ----
BG = "#f4f5f7"
TEXT = "#1d2330"
MUTED = "#6b7280"
RED = "#c62828"
ORANGE = "#e8590c"
GREEN = "#2e7d32"
FONT = "Segoe UI"
# Chart colors: one per band, always in this order (a colorblind-checked palette)
BAND_COLORS = ["#2a78d6", "#eb6834", "#1baf7a", "#eda100", "#e87ba4", "#008300", "#6250d6", "#e34948"]
SURFACE = "#fcfcfb"
INK = "#0b0b0b"
INK_SECONDARY = "#52514e"
GRID = "#e4e3df"


def slug(text: str) -> str:
    """'Eyes closed #2' -> 'eyes_closed_2' (safe in a file name)"""
    return re.sub(r"[^a-z0-9]+", "_", text.lower()).strip("_")[:30] or "capture"


def sim_mode_for_label(label: str) -> str | None:
    """Simulated board: a sensible signal for the label ('eyes closed' -> eyes_closed ...)."""
    text = label.lower()
    if "short" in text or "sponge" in text:
        return "shorted"
    if "closed" in text:
        return "eyes_closed"
    if text:
        return "normal"
    return None


class CaptureMode:
    def __init__(self, app, link, gains: list[float], divider: float, folder: Path,
                 labels: tuple[str, ...], default_seconds: float, repeat_max: int = 100,
                 countdown_s: float = 3.0, gap_s: float = 0.0, beep: bool = True):
        self.app = app
        self.link = link
        # Several captures with one click (CAPTURE_REPEAT_MAX, CAPTURE_COUNTDOWN_S,
        # CAPTURE_REPEAT_GAP_S, CAPTURE_BEEP in app_settings.py)
        self.repeat_max = max(1, int(repeat_max))
        self.countdown_s = max(0, int(round(countdown_s)))
        self.gap_s = max(0.0, float(gap_s))
        self.beep = beep
        self.run: dict | None = None   # the run of several captures going on, if any
        self._run_number = 0           # tells an old run's scheduled steps apart from a new run's
        self.gains = gains
        self.divider = divider
        # µV at the electrodes for 1 mV at the ADC pin, per channel
        self.uv_per_mv = [1000.0 / (gain * divider) for gain in gains]
        self.fs = link.sample_rate_hz
        self.folder_root = Path(folder)
        self.folder: Path | None = None   # made at the first capture
        self.captures: list[dict] = []
        self.capturing: dict | None = None
        self._last_received = link.samples_received
        self._build(labels, default_seconds)

    # =========================================================================
    #                               THE SCREEN
    # =========================================================================
    def _build(self, labels, default_seconds):
        app, link = self.app, self.link
        frame = app.clear_screen("capture")
        frame.place_configure(relx=0, rely=0, relwidth=1, relheight=1, anchor="nw")  # use the whole window
        self.names = app._channel_names()  # e.g. "CH1 (Fp1, A0)"
        info = link.info
        self.short_names = [f"CH1 {info.get('ch1_electrode', 'Fp1')}", f"CH2 {info.get('ch2_electrode', 'Fp2')}"]

        top = tk.Frame(frame, bg=BG)
        top.pack(fill="x", padx=16, pady=(10, 0))
        tk.Label(top, text="Capture mode: signal tests", bg=BG, fg=TEXT, font=(FONT, 18, "bold")).pack(side="left")
        tk.Button(top, text="Back to start screen", font=(FONT, 10), command=self.leave).pack(side="right")
        source = {"simulated": "Simulated board (no XIAO)", "fake_on_board": f"{link.port}, FAKE EEG from the board",
                  "real": f"{link.port}, real EEG"}.get(link.eeg_source, link.eeg_source)
        gains_text = (f"Source: {source}.   Gains: CH1 {self.gains[0]:g} x {self.divider:.3f}, CH2 {self.gains[1]:g} x "
                      f"{self.divider:.3f}  ->  1 mV at the ADC = {self.uv_per_mv[0]:.3f} / {self.uv_per_mv[1]:.3f} µV "
                      "at the electrodes")
        # Where each channel's gain came from: CHANNEL_AMP_GAINS in app_settings.py, else the gain
        # Calibration mode saved (calibration.json), else the board's AMP_GAIN.
        gains_text += " (gains from: " + " / ".join(source for _, source in app.channel_gain_sources()) + ")"
        tk.Label(frame, text=gains_text, bg=BG, fg=MUTED, font=(FONT, 10), anchor="w", justify="left",
                 wraplength=1200).pack(fill="x", padx=16)
        if link.use_fake:
            tk.Label(frame, text="FAKE EEG - not a real signal", bg=BG, fg=ORANGE, font=(FONT, 11, "bold"),
                     anchor="w").pack(fill="x", padx=16)

        self.plot = LivePlot(frame, link, self.names, app.after, width=1150, height=220, seconds=5,
                             uv_per_mv=self.uv_per_mv)
        self.plot.canvas.pack(padx=16, pady=4, anchor="w")

        # ---- Label, duration, (simulated signal), Capture ----
        row = tk.Frame(frame, bg=BG)
        row.pack(fill="x", padx=16, pady=(4, 2))
        tk.Label(row, text="Label:", bg=BG, font=(FONT, 11)).pack(side="left")
        self.label_var = tk.StringVar(value=labels[0] if labels else "")
        label_box = ttk.Combobox(row, textvariable=self.label_var, values=list(labels), width=20, font=(FONT, 11))
        label_box.pack(side="left", padx=(4, 12))
        label_box.bind("<<ComboboxSelected>>", lambda event: self._label_chosen())
        tk.Label(row, text="Duration (s):", bg=BG, font=(FONT, 11)).pack(side="left")
        self.duration_var = tk.StringVar(value=f"{default_seconds:g}")
        tk.Spinbox(row, from_=2, to=600, increment=1, textvariable=self.duration_var, width=5,
                   font=(FONT, 11)).pack(side="left", padx=(4, 12))
        # How many captures one click makes (2 or more: a 3-2-1 countdown, then back to back)
        tk.Label(row, text="Captures:", bg=BG, font=(FONT, 11)).pack(side="left")
        self.count_var = tk.StringVar(value="1")
        tk.Spinbox(row, from_=1, to=self.repeat_max, increment=1, textvariable=self.count_var, width=4,
                   font=(FONT, 11)).pack(side="left", padx=(4, 12))
        self.sim_var = None
        if link.simulated:
            tk.Label(row, text="Simulated signal:", bg=BG, font=(FONT, 11)).pack(side="left")
            self.sim_var = tk.StringVar(value=next(iter(SIM_MODES)))
            sim_box = ttk.Combobox(row, textvariable=self.sim_var, values=list(SIM_MODES), state="readonly",
                                   width=26, font=(FONT, 10))
            sim_box.pack(side="left", padx=(4, 14))
            sim_box.bind("<<ComboboxSelected>>", lambda event: self._apply_sim_mode())
        self.capture_button = tk.Button(row, text="Capture", font=(FONT, 12, "bold"), width=11,
                                        command=self.start_capture)
        self.capture_button.pack(side="left", padx=(0, 6))
        app.primary_button = self.capture_button
        # Stop: ends a run of several captures (the capture in progress is not saved)
        self.stop_button = tk.Button(row, text="Stop", font=(FONT, 11), width=6, state="disabled",
                                     command=self.stop_run)
        self.stop_button.pack(side="left", padx=(0, 10))
        self.progress = ttk.Progressbar(row, length=150, maximum=100)
        self.progress.pack(side="left", padx=(0, 10))
        self.status = tk.Label(frame, text="Choose a label and press Capture (or Enter). Captures = how many in a row.",
                               bg=BG, fg=MUTED, font=(FONT, 10), anchor="w")
        self.status.pack(fill="x", padx=16)

        # ---- Which channel the chart and Compare show ----
        row2 = tk.Frame(frame, bg=BG)
        row2.pack(fill="x", padx=16, pady=(2, 0))
        tk.Label(row2, text="Chart and Compare show:", bg=BG, font=(FONT, 10)).pack(side="left")
        self.channel_var = tk.IntVar(value=0)
        for ch in range(2):
            tk.Radiobutton(row2, text=self.names[ch], variable=self.channel_var, value=ch, bg=BG, font=(FONT, 10),
                           activebackground=BG, command=self._refresh_views).pack(side="left", padx=6)
        self.folder_label = tk.Label(row2, text="Nothing saved yet (the folder is made at the first capture).",
                                     bg=BG, fg=MUTED, font=(FONT, 9), anchor="e")
        self.folder_label.pack(side="right")

        # ---- The three tabs ----
        notebook = ttk.Notebook(frame)
        notebook.pack(fill="both", expand=True, padx=16, pady=(2, 4))
        self._build_table_tab(notebook)
        self._build_chart_tab(notebook)
        self._build_compare_tab(notebook)
        self.stream_label = tk.Label(frame, text="", bg=BG, fg=MUTED, font=(FONT, 9), anchor="e")
        self.stream_label.pack(fill="x", padx=16, pady=(0, 4))

        app._key_handler = self._on_key
        self._apply_sim_mode()
        self._refresh_views()
        self._update_stream_status()

    # ---- tab 1: the table of every capture ----
    def _table_columns(self) -> list[tuple[str, str, int]]:
        """(key, heading, width) of every column in the Captures table."""
        columns = [("number", "#", 34), ("label", "Label", 130), ("channel", "Channel", 95),
                   ("seconds", "s", 40), ("lost", "Lost", 42)]
        columns += [(f"abs_{b}_uv2", f"{b} µV²", 74) for b in cf.BANDS]
        columns += [(f"rel_{b}", f"{b} %", 64) for b in cf.BANDS]
        columns += [("peak_hz", "Peak Hz", 62)]
        columns += [(key, f"{name} {unit}".strip(), 92) for key, name, unit, _ in cf.TIME_DOMAIN_FEATURES]
        columns += [("hum_60hz_uv", "60 Hz µV", 70)]
        return columns

    def _build_table_tab(self, notebook):
        tab = tk.Frame(notebook, bg=BG)
        notebook.add(tab, text="  Captures  ")
        columns = self._table_columns()
        self.table = ttk.Treeview(tab, columns=[c[0] for c in columns], show="headings", height=8)
        for key, heading, width in columns:
            self.table.heading(key, text=heading)
            self.table.column(key, width=width, anchor="w" if key in ("label", "channel") else "e", stretch=False)
        self.table.tag_configure("shade", background="#eef1f5")
        y_scroll = ttk.Scrollbar(tab, orient="vertical", command=self.table.yview)
        x_scroll = ttk.Scrollbar(tab, orient="horizontal", command=self.table.xview)
        self.table.configure(yscrollcommand=y_scroll.set, xscrollcommand=x_scroll.set)
        self.table.grid(row=0, column=0, sticky="nsew")
        y_scroll.grid(row=0, column=1, sticky="ns")
        x_scroll.grid(row=1, column=0, sticky="ew")
        tab.rowconfigure(0, weight=1)
        tab.columnconfigure(0, weight=1)
        tk.Label(tab, text="Band power and time-domain values are computed on the filtered signal (1-40 Hz "
                           "band-pass + 60 Hz notch, like python/analysis), in µV at the electrodes. "
                           "\"60 Hz\" is the hum BEFORE filtering. Lost = samples lost during the capture.",
                 bg=BG, fg=MUTED, font=(FONT, 9), anchor="w", justify="left", wraplength=1100).grid(
            row=2, column=0, columnspan=2, sticky="w", pady=(2, 0))

    # ---- tab 2: bar chart of band power per capture ----
    def _build_chart_tab(self, notebook):
        tab = tk.Frame(notebook, bg=BG)
        notebook.add(tab, text="  Band power chart  ")
        controls = tk.Frame(tab, bg=BG)
        controls.pack(fill="x", pady=(4, 0))
        self.scale_var = tk.StringVar(value="absolute")
        for value, text in (("absolute", "Absolute power (µV², log scale)"), ("relative", "Relative power (%)")):
            tk.Radiobutton(controls, text=text, variable=self.scale_var, value=value, bg=BG, font=(FONT, 10),
                           activebackground=BG, command=self._refresh_chart).pack(side="left", padx=6)
        self.chart_figure = Figure(figsize=(11.2, 3.2), dpi=100, facecolor=SURFACE)
        self.chart_axes = self.chart_figure.add_subplot(111)
        self.chart_canvas = FigureCanvasTkAgg(self.chart_figure, master=tab)
        self.chart_canvas.get_tk_widget().pack(fill="both", expand=True)

    # ---- tab 3: compare every label with a reference label, in dB ----
    def _build_compare_tab(self, notebook):
        tab = tk.Frame(notebook, bg=BG)
        notebook.add(tab, text="  Compare (dB vs. reference)  ")
        controls = tk.Frame(tab, bg=BG)
        controls.pack(fill="x", pady=(4, 2))
        tk.Label(controls, text="Reference label:", bg=BG, font=(FONT, 10)).pack(side="left")
        self.reference_var = tk.StringVar()
        self.reference_box = ttk.Combobox(controls, textvariable=self.reference_var, state="readonly", width=24,
                                          font=(FONT, 10))
        self.reference_box.pack(side="left", padx=6)
        self.reference_box.bind("<<ComboboxSelected>>", lambda event: self._refresh_compare())
        tk.Label(controls, text="dB = 10 x log10(band power / the reference's band power); repeated captures are "
                                "averaged. With a noise reference (shorted / sponge) this is the SNR per band. "
                                "+10 dB = 10x the power, +3 dB = 2x.",
                 bg=BG, fg=MUTED, font=(FONT, 9), wraplength=760, justify="left").pack(side="left", padx=10)
        body = tk.Frame(tab, bg=BG)
        body.pack(fill="both", expand=True)
        columns = [("label", "Label", 150), ("captures", "Captures", 58)]
        columns += [(f"{b}_db", f"{b} dB", 64) for b in cf.BANDS] + [("total_db", "1-40 Hz dB", 72)]
        self.compare_table = ttk.Treeview(body, columns=[c[0] for c in columns], show="headings", height=8)
        for key, heading, width in columns:
            self.compare_table.heading(key, text=heading)
            self.compare_table.column(key, width=width, anchor="w" if key == "label" else "e", stretch=False)
        self.compare_table.tag_configure("reference", foreground=MUTED)
        self.compare_table.pack(side="left", fill="y", padx=(0, 8))
        self.compare_figure = Figure(figsize=(6.2, 3.2), dpi=100, facecolor=SURFACE)
        self.compare_axes = self.compare_figure.add_subplot(111)
        self.compare_canvas = FigureCanvasTkAgg(self.compare_figure, master=body)
        self.compare_canvas.get_tk_widget().pack(side="left", fill="both", expand=True)

    # =========================================================================
    #                              CAPTURING
    # =========================================================================
    def _on_key(self, event):
        if event.keysym in ("Return", "KP_Enter"):
            self.start_capture()

    def _label_chosen(self):
        """Picking a label also picks a matching simulated signal (simulated board only)."""
        if self.sim_var is not None:
            mode = sim_mode_for_label(self.label_var.get())
            for name, value in SIM_MODES.items():
                if value == mode:
                    self.sim_var.set(name)
            self._apply_sim_mode()

    def _apply_sim_mode(self):
        if self.sim_var is not None:
            self.link.set_sim_mode(SIM_MODES[self.sim_var.get()])

    def _set_status(self, text: str, color: str = MUTED, big: bool = False):
        # big = the countdown, readable from a step away
        self.status.config(text=text, fg=color, font=(FONT, 16, "bold") if big else (FONT, 10))

    def _beep(self):
        if self.beep:
            self.status.bell()  # the computer's standard "ding"

    def start_capture(self):
        """The Capture button (or Enter): one capture at once, or - with Captures 2 or
        more - a run: a 3-2-1 countdown, then that many captures back to back."""
        if self.capturing is not None or self.run is not None:
            return
        label = self.label_var.get().strip()
        if not label:
            self._set_status("Type or choose a label first (e.g. eyes closed).", RED)
            return
        try:
            seconds = float(self.duration_var.get())
        except ValueError:
            seconds = -1
        if not 2 <= seconds <= 600:
            self._set_status("Duration: 2 to 600 seconds.", RED)
            return
        try:
            count = int(self.count_var.get())
        except ValueError:
            count = 0
        if not 1 <= count <= self.repeat_max:
            self._set_status(f"Captures: 1 to {self.repeat_max}.", RED)
            return
        if count == 1:
            self._begin_capture(label, seconds)  # a single capture starts at once, as always
            return
        self._run_number += 1
        self.run = {"number": self._run_number, "label": label, "seconds": seconds, "total": count, "done": 0,
                    "warned": 0, "first": len(self.captures) + 1}
        self.capture_button.config(state="disabled", text="Capturing...")
        self.stop_button.config(state="normal")
        self._countdown(self._run_number, self.countdown_s)

    # ---- a run of several captures ----
    def _countdown(self, run_number: int, left: int):
        """3, 2, 1 (one per second, with a beep), then the first capture of the run."""
        run = self.run
        if run is None or run["number"] != run_number:
            return  # the run was stopped
        if left > 0:
            self._set_status(f"{left}   ...   {run['total']} captures of \"{run['label']}\" ({run['seconds']:g} s "
                             "each) start now - get ready, then keep still", TEXT, big=True)
            self.progress["value"] = 0
            self._beep()
            self.app.after(1000, lambda: self._countdown(run_number, left - 1))
            return
        self._begin_capture(run["label"], run["seconds"])

    def _next_in_run(self, warned: bool):
        """Called after each capture of a run is saved: start the next one, or finish."""
        run = self.run
        run["done"] += 1
        run["warned"] += int(warned)
        if run["done"] < run["total"]:
            number = run["number"]
            self.app.after(int(self.gap_s * 1000), lambda: self._continue_run(number))
            return
        last = run["first"] + run["total"] - 1
        text = f"Done: {run['total']} captures of \"{run['label']}\" saved (#{run['first']} to #{last})."
        if run["warned"]:
            text += f"  {run['warned']} of them lost samples (see the table): capture those again."
        self._end_run(text, ORANGE if run["warned"] else GREEN)

    def _continue_run(self, run_number: int):
        run = self.run
        if run is not None and run["number"] == run_number and self.capturing is None:
            self._begin_capture(run["label"], run["seconds"])

    def stop_run(self):
        """The Stop button: ends the run now. A capture in progress is not saved."""
        run = self.run
        if run is None:
            return
        cut_short = self.capturing is not None
        if cut_short:
            self.link.cancel_capture()
            self.capturing = None
        self._end_run(f"Stopped after {run['done']} of {run['total']} captures"
                      + (" (the capture in progress was not saved)." if cut_short else "."), ORANGE)

    def _end_run(self, text: str, color: str):
        self.run = None
        self.stop_button.config(state="disabled")
        self.capture_button.config(state="normal", text="Capture")
        self._set_status(text, color)
        self._beep()

    def _fail(self, text: str):
        """A capture went wrong: stop it, and the run it belongs to."""
        self.capturing = None
        if self.run is not None:
            text += f"  (The run stopped after {self.run['done']} of {self.run['total']} captures.)"
            self.run = None
            self.stop_button.config(state="disabled")
        self.capture_button.config(state="normal", text="Capture")
        self._set_status(text, RED)

    # ---- one capture ----
    def _begin_capture(self, label: str, seconds: float):
        warmup = int(round(cf.FILTER_WARMUP_S * self.fs))  # 1 extra second first, for the filter to settle
        n = int(round(seconds * self.fs)) + warmup
        now = time.perf_counter()
        self.capturing = {"label": label, "seconds": seconds, "n": n, "warmup": warmup, "time": datetime.now(),
                          "sim": SIM_MODES[self.sim_var.get()] if self.sim_var is not None else "",
                          "last_got": 0, "last_change": now}
        self.link.begin_capture(n)
        self.capture_button.config(state="disabled", text="Capturing...")
        self.progress["value"] = 0
        self._poll_capture()

    def _poll_capture(self):
        cap = self.capturing
        if cap is None:
            return
        got, _ = self.link.capture_progress()
        now = time.perf_counter()
        if got != cap["last_got"]:
            cap["last_got"], cap["last_change"] = got, now
        self.progress["value"] = 100.0 * got / max(1, cap["n"])
        which = (f"Capture {self.run['done'] + 1} of {self.run['total']}" if self.run is not None else "Capturing")
        if got < cap["warmup"]:
            self._set_status(f"{which} \"{cap['label']}\": starting (1 s filter warm-up) ... keep still", MUTED)
        else:
            self._set_status(f"{which} \"{cap['label']}\": {(got - cap['warmup']) / self.fs:.1f} of "
                             f"{cap['seconds']:g} s ... keep still", MUTED)
        result = self.link.take_capture()
        if result is not None:
            self._finish_capture(result)
            return
        if now - cap["last_change"] > 3.0 or self.link.error:
            self.link.cancel_capture()
            self._fail("Capture stopped: no EEG data is arriving. " + (self.link.error or
                       "Check the USB cable (the app asks the board to start again)."))
            return
        self.app.after(100, self._poll_capture)

    def _end_capture(self):
        self.capturing = None
        if self.run is None:  # during a run the buttons stay as they are until it ends
            self.capture_button.config(state="normal", text="Capture")

    def _finish_capture(self, result: dict):
        cap = self.capturing
        rows = result["rows"]
        mv = np.array([[r[2] for r in rows], [r[3] for r in rows]], dtype=np.float64)
        try:
            channels = cf.analyze_capture(mv, self.uv_per_mv, self.fs, warmup_samples=cap["warmup"])
        except ValueError as exc:
            self._fail(f"Could not analyse the capture: {exc}")
            return
        number = len(self.captures) + 1
        self._make_folder()
        raw_file = f"capture_{number:02d}_{slug(cap['label'])}.csv"
        self._save_raw(raw_file, rows, mv, cap["warmup"])
        self.captures.append({
            "number": number, "time": cap["time"].isoformat(timespec="seconds"), "label": cap["label"],
            "sim": cap["sim"], "seconds": cap["seconds"], "samples": len(rows) - cap["warmup"], "lost": result["lost"],
            "restarted": result["restarted"], "raw_file": raw_file, "channels": channels,
        })
        self._save_table()
        self._end_capture()
        self.progress["value"] = 100
        text = (f"Saved capture #{number} \"{cap['label']}\": Fp1 {channels[0]['rms_uv']:.2f} µV RMS, "
                f"Fp2 {channels[1]['rms_uv']:.2f} µV RMS.")
        warned = bool(result["lost"] or result["restarted"])
        if warned:
            self._set_status(text + f"  WARNING: {result['lost']} samples lost"
                             + (", the board restarted" if result["restarted"] else "") + ": capture it again.",
                             ORANGE)
        else:
            self._set_status(text, GREEN)
        self._refresh_views()
        if self.run is not None:
            self._next_in_run(warned)  # the next capture of the run, or the end of it

    # =========================================================================
    #                                SAVING
    # =========================================================================
    def _make_folder(self):
        if self.folder is not None:
            return
        stamp = datetime.now().strftime("%Y-%m-%d_%H-%M-%S")
        folder = self.folder_root / stamp
        n = 2
        while folder.exists():
            folder = self.folder_root / f"{stamp}_{n}"
            n += 1
        folder.mkdir(parents=True)
        self.folder = folder
        self.folder_label.config(text=f"Saving to data_captures/{folder.name}/")
        link = self.link
        meta = {
            "created_at": datetime.now().isoformat(timespec="seconds"),
            "what": "Capture mode (signal tests) of python/stress_task",
            "eeg_source": link.eeg_source, "port": link.port, "firmware": link.info,
            "sample_rate_hz": self.fs,
            "channels": {"ch1": self.names[0], "ch2": self.names[1]},
            "amp_gains": self.gains, "divider_ratio": self.divider, "uv_per_mv": self.uv_per_mv,
            "method": {
                "units": "µV at the electrodes = ADC mV x uv_per_mv",
                "filter": (f"band-pass {cf.AS.BANDPASS_LOW_HZ:g}-{cf.AS.BANDPASS_HIGH_HZ:g} Hz Butterworth order "
                           f"{cf.AS.BANDPASS_ORDER} per edge + {cf.AS.NOTCH_HZ:g} Hz notch Q {cf.AS.NOTCH_Q:g}, "
                           "after removing the capture's mean, started settled (as python/analysis). "
                           f"The first {cf.FILTER_WARMUP_S:g} s of each capture is filter warm-up and is "
                           "not analysed (analyzed = 0 in the raw file)."),
                "welch": {"window": "hann", "window_s": cf.AS.WELCH_WINDOW_SECONDS, "step_s": cf.AS.WELCH_STEP_SECONDS,
                          "detrend": "constant", "scaling": "density (µV²/Hz)"},
                "bands_hz": cf.BANDS, "total_band_hz": list(cf.TOTAL_BAND),
                "band_power": "sum of the Welch spectrum over the band's bins x 0.5 Hz (low edge in, high edge out)",
                "time_domain_features": [key for key, _, _, _ in cf.TIME_DOMAIN_FEATURES],
                "time_domain_signal": "the filtered signal (µV)",
                "hum_60hz_uv": "amplitude of the 60 Hz sine before filtering",
            },
            "files": {"captures.csv": "one row per capture and channel, all features",
                      "capture_NN_<label>.csv": "raw samples: sample_index, seconds, analyzed (0 = filter warm-up), "
                                                "ch1/ch2 mV at the ADC, ch1/ch2 µV at the electrodes (capture mean "
                                                "removed, not filtered)"},
        }
        (folder / "meta.json").write_text(json.dumps(meta, indent=2, ensure_ascii=False), encoding="utf-8")

    def _save_raw(self, name: str, rows, mv: np.ndarray, warmup: int):
        """Every sample, warm-up included (analyzed = 0 for the warm-up second)."""
        uv = [(mv[ch] - mv[ch].mean()) * self.uv_per_mv[ch] for ch in range(2)]
        with open(self.folder / name, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["sample_index", "seconds", "analyzed", "ch1_mV", "ch2_mV", "ch1_uV", "ch2_uV"])
            for i, (index, seconds, ch1, ch2) in enumerate(rows):
                w.writerow([index, f"{seconds:.4f}", 0 if i < warmup else 1, f"{ch1:.2f}", f"{ch2:.2f}",
                            f"{uv[0][i]:.3f}", f"{uv[1][i]:.3f}"])

    def _save_table(self):
        """Rewrites captures.csv with every capture so far (one row per capture and channel)."""
        columns = ["capture", "time", "label", "eeg_source", "sim_signal", "duration_s", "samples", "lost_samples",
                   "board_restarted", "channel", "electrode", "amp_gain", "divider_ratio", "uv_per_mv"]
        columns += cf.feature_columns() + ["raw_file"]
        electrodes = [self.link.info.get("ch1_electrode", "Fp1"), self.link.info.get("ch2_electrode", "Fp2")]
        with open(self.folder / "captures.csv", "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(columns)
            for cap in self.captures:
                for ch in range(2):
                    values = cap["channels"][ch]
                    w.writerow([cap["number"], cap["time"], cap["label"], self.link.eeg_source, cap["sim"],
                                cap["seconds"], cap["samples"], cap["lost"], cap["restarted"], f"CH{ch + 1}",
                                electrodes[ch], self.gains[ch], round(self.divider, 6), round(self.uv_per_mv[ch], 6)]
                               + [f"{values[c]:.6g}" for c in cf.feature_columns()] + [cap["raw_file"]])

    # =========================================================================
    #                           TABLE, CHART, COMPARE
    # =========================================================================
    def _refresh_views(self):
        self._refresh_table()
        self._refresh_chart()
        self._refresh_compare()

    @staticmethod
    def _format(key: str, value) -> str:
        if isinstance(value, str):
            return value
        if value is None or (isinstance(value, float) and np.isnan(value)):
            return "-"
        if key.startswith("rel_"):
            return f"{100.0 * value:.1f}"
        if key in ("peak_hz",):
            return f"{value:.1f}"
        if key == "hum_60hz_uv":
            return f"{value:.2f}"
        return f"{value:.3g}"

    def _refresh_table(self):
        self.table.delete(*self.table.get_children())
        for cap in self.captures:
            for ch in range(2):
                values = cap["channels"][ch]
                row = {"number": cap["number"], "label": cap["label"], "channel": self.short_names[ch],
                       "seconds": f"{cap['seconds']:g}", "lost": f"{cap['lost']}{' !' if cap['restarted'] else ''}"}
                cells = [self._format(key, row.get(key, values.get(key))) for key, _, _ in self._table_columns()]
                self.table.insert("", "end", values=cells, tags=("shade",) if cap["number"] % 2 == 0 else ())
        children = self.table.get_children()
        if children:
            self.table.see(children[-1])

    def _style_axes(self, ax):
        ax.set_facecolor(SURFACE)
        for side in ("top", "right"):
            ax.spines[side].set_visible(False)
        for side in ("left", "bottom"):
            ax.spines[side].set_color(GRID)
        ax.tick_params(colors=INK_SECONDARY, labelsize=8)
        ax.grid(True, axis="y", color=GRID, linewidth=0.8)
        ax.set_axisbelow(True)

    @staticmethod
    def _tidy(figure):
        """tight_layout, quietly (it warns while the window is still being drawn and tiny)."""
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            figure.tight_layout()

    def _empty(self, ax, canvas, figure, text: str):
        ax.clear()
        ax.set_axis_off()
        ax.text(0.5, 0.5, text, transform=ax.transAxes, ha="center", va="center", color=MUTED, fontsize=10)
        self._tidy(figure)
        canvas.draw_idle()

    def _grouped_bars(self, ax, group_names: list[str], values_by_band: dict[str, list[float]],
                      legend_on_right: bool = False, rotate_after: int = 5):
        """One group of bars per capture/label, one bar per band (colors in a fixed order)."""
        bands = list(values_by_band)
        width = 0.8 / len(bands)
        x = np.arange(len(group_names))
        for k, band in enumerate(bands):
            low, high = cf.BANDS[band]
            color = BAND_COLORS[k] if k < len(BAND_COLORS) else "#8a8984"
            ax.bar(x - 0.4 + width * (k + 0.5), values_by_band[band], width, color=color, edgecolor=SURFACE,
                   linewidth=1, label=f"{band} {low:g}-{high:g} Hz")
        rotate = len(group_names) > rotate_after or max(len(n) for n in group_names) > 16
        ax.set_xticks(x, group_names, rotation=25 if rotate else 0, ha="right" if rotate else "center")
        if legend_on_right:
            ax.legend(loc="upper left", bbox_to_anchor=(1.01, 1.0), frameon=False, fontsize=8,
                      labelcolor=INK_SECONDARY)
        else:
            ax.legend(ncol=len(bands), loc="lower left", bbox_to_anchor=(0, 1.0), frameon=False, fontsize=8,
                      labelcolor=INK_SECONDARY)

    def _refresh_chart(self):
        ax, fig, canvas = self.chart_axes, self.chart_figure, self.chart_canvas
        if not self.captures:
            self._empty(ax, canvas, fig, "No captures yet: choose a label and press Capture.")
            return
        ax.clear()
        ax.set_axis_on()
        self._style_axes(ax)
        ch = self.channel_var.get()
        absolute = self.scale_var.get() == "absolute"
        values = {band: [cap["channels"][ch][f"abs_{band}_uv2"] if absolute else 100.0 * cap["channels"][ch][f"rel_{band}"]
                         for cap in self.captures] for band in cf.BANDS}
        self._grouped_bars(ax, [f"#{cap['number']} {cap['label']}" for cap in self.captures], values)
        if absolute:
            ax.set_yscale("log")
            ax.set_ylabel("Band power (µV²), log scale", color=INK, fontsize=9)
        else:
            ax.set_ylabel("Share of 1-40 Hz power (%)", color=INK, fontsize=9)
        ax.set_title(f"Band power per capture: {self.names[ch]}", color=INK, fontsize=10, loc="left", pad=22)
        self._tidy(fig)
        canvas.draw_idle()

    def _refresh_compare(self):
        labels = list(dict.fromkeys(cap["label"] for cap in self.captures))  # in capture order, no repeats
        self.reference_box["values"] = labels
        reference = self.reference_var.get()
        if reference not in labels:
            noise = [label for label in labels if any(word in label.lower() for word in ("short", "sponge", "off-head"))]
            reference = (noise or labels or [""])[0]
            self.reference_var.set(reference)
        self.compare_table.delete(*self.compare_table.get_children())
        ax, fig, canvas = self.compare_axes, self.compare_figure, self.compare_canvas
        if len(labels) < 2:
            self._empty(ax, canvas, fig, "Capture at least two different labels\n"
                                         "(e.g. \"off-head shorted\" and \"eyes closed\") to compare them.")
            return
        ch = self.channel_var.get()
        rows = cf.compare_to_reference(self.captures, reference, ch)
        for row in rows:
            cells = [row["label"] + (" (ref.)" if row["is_reference"] else ""), row["captures"]]
            cells += [f"{row[f'{b}_db']:+.1f}" for b in list(cf.BANDS) + ["total"]]
            self.compare_table.insert("", "end", values=cells, tags=("reference",) if row["is_reference"] else ())
        others = [row for row in rows if not row["is_reference"]]
        ax.clear()
        ax.set_axis_on()
        self._style_axes(ax)
        self._grouped_bars(ax, [row["label"] for row in others],
                           {band: [row[f"{band}_db"] for row in others] for band in cf.BANDS},
                           legend_on_right=True, rotate_after=2)
        ax.axhline(0, color=INK_SECONDARY, linewidth=0.8)
        ax.set_ylabel(f"dB vs. \"{reference}\"", color=INK, fontsize=9)
        ax.set_title(f"Relative to \"{reference}\": {self.short_names[ch]}", color=INK, fontsize=10, loc="left")
        self._tidy(fig)
        canvas.draw_idle()

    # =========================================================================
    #                          STATUS + LEAVING
    # =========================================================================
    def _update_stream_status(self):
        link = self.link
        now = time.perf_counter()
        elapsed = max(1e-3, now - getattr(self, "_last_status_time", now - 1.0))
        rate = round((link.samples_received - self._last_received) / elapsed)
        self._last_received = link.samples_received
        self._last_status_time = now
        text = f"EEG ({link.eeg_source}): {rate} samples/s  ·  {len(self.captures)} capture(s)"
        color = MUTED
        if link.error or link.is_stalled():
            text = "EEG PROBLEM: " + (link.error or "no data is arriving") + "   ·   " + text
            color = RED
        self.stream_label.config(text=text, fg=color)
        self.app.after(1000, self._update_stream_status)

    def leave(self):
        self.run = None  # stops a run's countdown or next capture
        if self.capturing is not None:
            self.link.cancel_capture()
        if self.link.simulated:
            self.link.set_sim_mode("normal")
        self.app.leave_capture_mode()
