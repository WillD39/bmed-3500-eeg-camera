"""
calibration_mode.py - CALIBRATION MODE: measures each channel's amp gain with
a function generator, so the µV numbers everywhere are right.

The bench setup (NO person connected - the generator is mains-powered):
    function generator -> resistor attenuator (100k top, 100 Ω bottom, ~1/1001)
    -> one channel's amp board (AFE) -> XIAO (env:stream; no divider on our boards)
Measure the generator's amplitude with the oscilloscope, type it in, pick the
channel and frequency, and press Measure. For each measurement:
    input at the AFE  = generator Vpp x R_bottom / (R_top + R_bottom)
    AFE output        = ADC mV / divider ratio (1.0: no divider); first 2 s dropped
    sine fit at the known frequency -> output Vpp, DC level, noise
    gain              = output Vpp / input Vpp   (and in dB: 20 log10)
The math is in calibration_math.py; the settings in app_settings.py.

The screen:
    live plot | channel, frequency, generator Vpp, attenuator, duration, Measure
    tab "Fit check"           the analysed signal with the fitted sine on top
    tab "Results"             one row per measurement; "Save gains"
    tab "Frequency response"  gain vs frequency per channel, -3 dB cutoffs

Saved in data_captures/calibration/<date>_<time>/ (git-ignored):
    results.csv, one raw CSV per measurement, meta.json
"Save gains" writes python/stress_task/calibration.json (git-ignored); the app
then uses those gains (see CHANNEL_AMP_GAINS in app_settings.py) and prints the
firmware command and the hardware_config.h line to paste.
"""

from __future__ import annotations

import csv
import json
import time
import tkinter as tk
import warnings
from datetime import datetime
from pathlib import Path
from tkinter import messagebox, ttk

import numpy as np
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
from matplotlib.figure import Figure

import calibration_math as cm
from app_settings import calibrated_amp_gains
from eeg_link import FakeEeg
from live_plot import LivePlot

# ---- Colors (the app's) ----
BG = "#f4f5f7"
TEXT = "#1d2330"
MUTED = "#6b7280"
RED = "#c62828"
ORANGE = "#e8590c"
GREEN = "#2e7d32"
FONT = "Segoe UI"
CHANNEL_COLORS = ("#e8590c", "#1f6feb")  # CH1 orange, CH2 blue (same as the live plot)
SURFACE = "#fcfcfb"
INK = "#0b0b0b"
INK_SECONDARY = "#52514e"
GRID = "#e4e3df"
RAW_GREY = "#8a8984"


class CalibrationMode:
    def __init__(self, app, link, divider: float, board_gain: float, settings: dict):
        """settings: the CALIBRATION_... values from app_settings.py (passed in by stress_task.py)."""
        self.app = app
        self.link = link
        self.divider = divider          # the board's divider ratio (from its info line): ADC = AFE x divider
        self.board_gain = board_gain    # AMP_GAIN the board reports (used if a channel was never calibrated)
        self.s = settings
        self.fs = link.sample_rate_hz
        self.folder: Path | None = None
        self.results: list[dict] = []
        self.measuring: dict | None = None
        self._last_received = link.samples_received
        self._poll_count = 0
        self._build()

    # =========================================================================
    #                               THE SCREEN
    # =========================================================================
    def _build(self):
        app, link, s = self.app, self.link, self.s
        frame = app.clear_screen("calibration")
        frame.place_configure(relx=0, rely=0, relwidth=1, relheight=1, anchor="nw")
        info = link.info
        self.channel_names = [f"CH1 ({info.get('ch1_electrode', 'Fp1')})", f"CH2 ({info.get('ch2_electrode', 'Fp2')})"]

        top = tk.Frame(frame, bg=BG)
        top.pack(fill="x", padx=16, pady=(10, 0))
        tk.Label(top, text="Calibration mode: amp gain", bg=BG, fg=TEXT, font=(FONT, 18, "bold")).pack(side="left")
        tk.Button(top, text="Back to start screen", font=(FONT, 10), command=self.leave).pack(side="right")
        source = {"simulated": "Simulated board (no XIAO)", "fake_on_board": f"{link.port}, FAKE EEG from the board",
                  "real": f"{link.port}"}.get(link.eeg_source, link.eeg_source)
        tk.Label(frame, text=f"Source: {source}.   The board streams mV at the ADC pin; this screen undoes the "
                             f"divider ({self.divider:.4f}) to get the amp board (AFE) output.   "
                             f"Gain = AFE output Vpp / AFE input Vpp.",
                 bg=BG, fg=MUTED, font=(FONT, 10), anchor="w").pack(fill="x", padx=16)
        if link.simulated:
            tk.Label(frame, text=f"SIMULATED amp boards: mid-band gain CH1 {FakeEeg.CAL_GAINS[0]:g}, CH2 "
                                 f"{FakeEeg.CAL_GAINS[1]:g}, filters {FakeEeg.CAL_HPF_HZ:g}-{FakeEeg.CAL_LPF_HZ:g} Hz",
                     bg=BG, fg=ORANGE, font=(FONT, 10, "bold"), anchor="w").pack(fill="x", padx=16)
        elif link.use_fake:
            tk.Label(frame, text="The board sends its FAKE signal: untick \"Fake EEG\" to calibrate the real amp boards",
                     bg=BG, fg=RED, font=(FONT, 10, "bold"), anchor="w").pack(fill="x", padx=16)

        # Safety: the generator is mains-powered, so nobody may be connected
        self.no_person_var = tk.BooleanVar(value=False)
        self.no_person_check = tk.Checkbutton(
            frame, text="No person is connected to the amp boards (the function generator is mains-powered)",
            variable=self.no_person_var, bg=BG, fg=RED, font=(FONT, 11, "bold"), activebackground=BG,
            command=self._update_button)
        self.no_person_check.pack(anchor="w", padx=16, pady=(2, 0))

        self.plot = LivePlot(frame, link, app._channel_names(), app.after, width=1150, height=150, seconds=4)
        self.plot.canvas.pack(padx=16, pady=4, anchor="w")

        # ---- The inputs ----
        row = tk.Frame(frame, bg=BG)
        row.pack(fill="x", padx=16, pady=(2, 0))
        tk.Label(row, text="Channel:", bg=BG, font=(FONT, 11)).pack(side="left")
        self.channel_var = tk.IntVar(value=0)
        for ch in range(2):
            tk.Radiobutton(row, text=self.channel_names[ch], variable=self.channel_var, value=ch, bg=BG,
                           font=(FONT, 11), activebackground=BG, command=self._inputs_changed).pack(side="left")
        tk.Label(row, text="   Frequency (Hz):", bg=BG, font=(FONT, 11)).pack(side="left")
        self.freq_var = tk.StringVar(value=f"{s['default_hz']:g}")
        ttk.Combobox(row, textvariable=self.freq_var, values=[f"{f:g}" for f in s["sweep_hz"]], width=6,
                     font=(FONT, 11)).pack(side="left", padx=(4, 0))
        tk.Label(row, text="   Generator (Vpp, from the scope):", bg=BG, font=(FONT, 11)).pack(side="left")
        self.vpp_var = tk.StringVar(value="")
        tk.Entry(row, textvariable=self.vpp_var, width=7, font=(FONT, 11)).pack(side="left", padx=(4, 0))
        tk.Label(row, text="   R_top (Ω):", bg=BG, font=(FONT, 11)).pack(side="left")
        self.r_top_var = tk.StringVar(value=f"{s['r_top_ohms']:g}")
        tk.Entry(row, textvariable=self.r_top_var, width=8, font=(FONT, 11)).pack(side="left", padx=(4, 0))
        tk.Label(row, text="  R_bottom (Ω):", bg=BG, font=(FONT, 11)).pack(side="left")
        self.r_bottom_var = tk.StringVar(value=f"{s['r_bottom_ohms']:g}")
        tk.Entry(row, textvariable=self.r_bottom_var, width=6, font=(FONT, 11)).pack(side="left", padx=(4, 0))

        row2 = tk.Frame(frame, bg=BG)
        row2.pack(fill="x", padx=16, pady=(4, 0))
        self.input_label = tk.Label(row2, text="", bg=BG, fg=TEXT, font=(FONT, 11, "bold"))
        self.input_label.pack(side="left", padx=(0, 16))
        tk.Label(row2, text="Duration (s):", bg=BG, font=(FONT, 11)).pack(side="left")
        self.duration_var = tk.StringVar(value=f"{s['seconds']:g}")
        tk.Spinbox(row2, from_=4, to=600, increment=1, textvariable=self.duration_var, width=5,
                   font=(FONT, 11)).pack(side="left", padx=(4, 14))
        self.measure_button = tk.Button(row2, text="Measure", font=(FONT, 12, "bold"), width=11,
                                        command=self.start_measurement)
        self.measure_button.pack(side="left", padx=(0, 10))
        app.primary_button = self.measure_button
        self.progress = ttk.Progressbar(row2, length=200, maximum=100)
        self.progress.pack(side="left", padx=(0, 10))
        self.status = tk.Label(frame, text="", bg=BG, fg=MUTED, font=(FONT, 10), anchor="w")
        self.status.pack(fill="x", padx=16)
        sweep = ", ".join(f"{f:g}" for f in s["sweep_hz"])
        tk.Label(frame, text=f"Suggested sweep: {sweep} Hz. Start at {s['reference_hz']:g} Hz (the reference for "
                             "the gain and the -3 dB line) with about 0.2 Vpp from the generator (the amp output "
                             "must stay inside its 3.3 V supply: CLIPPED = lower it; a tiny, noisy sine = raise it). "
                             f"The first {s['settle_s']:g} s of each measurement are "
                             "dropped (the amp's high-pass settles); below "
                             f"{s['min_cycles'] / max(s['seconds'] - s['settle_s'], 1):.2g} Hz it records longer (at "
                             f"least {s['min_cycles']:g} cycles). At 60 Hz mains hum adds to the signal; above ~60 Hz "
                             "the board's own 80 Hz anti-aliasing filter also lowers it (-3 dB at 80 Hz).",
                 bg=BG, fg=MUTED, font=(FONT, 9), anchor="w", justify="left", wraplength=1150).pack(fill="x", padx=16)

        # ---- The three tabs ----
        self.notebook = ttk.Notebook(frame)
        self.notebook.pack(fill="both", expand=True, padx=16, pady=(4, 2))
        self._build_fit_tab()
        self._build_results_tab()
        self._build_response_tab()
        self.footer = tk.Label(frame, text="", bg=BG, fg=MUTED, font=(FONT, 9), anchor="e")
        self.footer.pack(fill="x", padx=16, pady=(0, 4))

        for var in (self.freq_var, self.vpp_var, self.r_top_var, self.r_bottom_var):
            var.trace_add("write", lambda *args: self._inputs_changed())
        app._key_handler = self._on_key
        self._inputs_changed()
        self._update_stream_status()

    def _build_fit_tab(self):
        tab = tk.Frame(self.notebook, bg=BG)
        self.notebook.add(tab, text="  Fit check  ")
        self.fit_figure = Figure(figsize=(7.6, 2.7), dpi=100, facecolor=SURFACE)
        self.fit_axes = self.fit_figure.add_subplot(111)
        self.fit_canvas = FigureCanvasTkAgg(self.fit_figure, master=tab)
        self.fit_canvas.get_tk_widget().pack(side="left", fill="both", expand=True)
        self.summary = tk.Label(tab, text="No measurement yet.", bg=BG, fg=TEXT, font=("Consolas", 10),
                                justify="left", anchor="nw", width=46)
        self.summary.pack(side="left", fill="y", padx=(10, 0), pady=6)
        self._empty(self.fit_axes, self.fit_canvas, self.fit_figure,
                    "Press Measure: the analysed signal and the fitted sine appear here.")

    def _table_columns(self):
        return [("number", "#", 34), ("channel", "Channel", 80), ("freq", "Freq (Hz)", 70),
                ("input", "Input µVpp", 82), ("output", "Output mVpp", 90), ("gain", "Gain", 80),
                ("gain_db", "Gain dB", 64), ("dc", "DC (mV)", 70),
                ("dc_offset", f"DC − {self.s['bias_mv'] / 1000:g} V", 76),  # vs the amp's resting level
                ("noise", "Noise mV RMS", 92), ("clipped", "Clipped", 60), ("notes", "Notes", 420)]

    def _build_results_tab(self):
        tab = tk.Frame(self.notebook, bg=BG)
        self.notebook.add(tab, text="  Results  ")
        columns = self._table_columns()
        self.table = ttk.Treeview(tab, columns=[c[0] for c in columns], show="headings", height=5)
        for key, heading, width in columns:
            self.table.heading(key, text=heading)
            self.table.column(key, width=width, anchor="w" if key in ("channel", "notes") else "e", stretch=False)
        self.table.tag_configure("clipped", foreground=RED)
        x_scroll = ttk.Scrollbar(tab, orient="horizontal", command=self.table.xview)
        y_scroll = ttk.Scrollbar(tab, orient="vertical", command=self.table.yview)
        self.table.configure(xscrollcommand=x_scroll.set, yscrollcommand=y_scroll.set)
        self.table.grid(row=0, column=0, sticky="nsew")
        y_scroll.grid(row=0, column=1, sticky="ns")
        x_scroll.grid(row=1, column=0, sticky="ew")
        buttons = tk.Frame(tab, bg=BG)
        buttons.grid(row=2, column=0, columnspan=2, sticky="w", pady=(4, 2))
        tk.Button(buttons, text="Save gains", font=(FONT, 10, "bold"), command=self.save_gains).pack(side="left")
        tk.Button(buttons, text="Plot frequency response", font=(FONT, 10),
                  command=self.plot_response).pack(side="left", padx=8)
        tk.Label(buttons, text=f"Save gains: the median of each channel's {self.s['reference_hz']:g} Hz rows "
                               "(clipped rows don't count).", bg=BG, fg=MUTED, font=(FONT, 9)).pack(side="left")
        self.output_text = tk.Text(tab, height=6, font=("Consolas", 10), wrap="none", bg="white", relief="solid",
                                   borderwidth=1)
        self.output_text.grid(row=3, column=0, columnspan=2, sticky="nsew")
        tab.rowconfigure(0, weight=1)
        tab.columnconfigure(0, weight=1)

    def _build_response_tab(self):
        tab = tk.Frame(self.notebook, bg=BG)
        self.notebook.add(tab, text="  Frequency response  ")
        self.response_figure = Figure(figsize=(11.2, 2.6), dpi=100, facecolor=SURFACE)
        self.response_axes = self.response_figure.add_subplot(111)
        self.response_canvas = FigureCanvasTkAgg(self.response_figure, master=tab)
        self.response_canvas.get_tk_widget().pack(fill="both", expand=True)
        self.cutoff_label = tk.Label(tab, text="", bg=BG, fg=TEXT, font=(FONT, 10), anchor="w", justify="left")
        self.cutoff_label.pack(fill="x")
        self._empty(self.response_axes, self.response_canvas, self.response_figure,
                    "Measure a few frequencies, then press \"Plot frequency response\" (Results tab).")

    # =========================================================================
    #                                 INPUTS
    # =========================================================================
    def _read_inputs(self) -> dict:
        """The typed values as numbers. Raises ValueError with a readable message."""
        try:
            freq = float(self.freq_var.get())
        except ValueError:
            raise ValueError("Type the test frequency in Hz (e.g. 10).")
        if not 0 < freq < self.fs / 2:
            raise ValueError(f"The frequency must be between 0 and {self.fs / 2:g} Hz.")
        try:
            vpp = float(self.vpp_var.get())
        except ValueError:
            raise ValueError("Type the generator amplitude in Vpp (measured with the oscilloscope).")
        try:
            r_top, r_bottom = float(self.r_top_var.get()), float(self.r_bottom_var.get())
        except ValueError:
            raise ValueError("Type both attenuator resistors in ohms.")
        if vpp <= 0 or r_top <= 0 or r_bottom <= 0:
            raise ValueError("The amplitude and both resistors must be above 0.")
        return {"channel": self.channel_var.get(), "freq_hz": freq, "generator_vpp": vpp, "r_top": r_top,
                "r_bottom": r_bottom, "input_uvpp": cm.input_uvpp(vpp, r_top, r_bottom)}

    def _inputs_changed(self):
        try:
            values = self._read_inputs()
        except ValueError:
            self.input_label.config(text="= ? µVpp at the AFE input")
            self._update_button()
            return
        self.input_label.config(text=f"= {values['input_uvpp']:.1f} µVpp at the AFE input "
                                     f"(ratio 1/{1 / cm.attenuator_ratio(values['r_top'], values['r_bottom']):.0f})")
        # The simulated board plays the function generator
        if self.measuring is None:
            self.link.set_sim_calibration(values["channel"], values["freq_hz"], values["input_uvpp"])
        self._update_button()

    def _update_button(self):
        ready = self.no_person_var.get() and self.measuring is None
        self.measure_button.config(state="normal" if ready else "disabled")
        self.no_person_check.config(fg=GREEN if self.no_person_var.get() else RED)

    def _on_key(self, event):
        if event.keysym in ("Return", "KP_Enter"):
            self.start_measurement()

    def _set_status(self, text: str, color: str = MUTED):
        self.status.config(text=text, fg=color)

    # =========================================================================
    #                               MEASURING
    # =========================================================================
    def start_measurement(self):
        if self.measuring is not None:
            return
        if not self.no_person_var.get():
            self._set_status("Tick \"No person is connected\" first: the function generator is mains-powered.", RED)
            return
        try:
            values = self._read_inputs()
            duration = float(self.duration_var.get())
        except ValueError as exc:
            self._set_status(str(exc), RED)
            return
        if duration < self.s["settle_s"] + 2:
            self._set_status(f"Duration: at least {self.s['settle_s'] + 2:g} s.", RED)
            return
        seconds = cm.recording_seconds(duration, self.s["settle_s"], values["freq_hz"], self.s["min_cycles"])
        self.link.set_sim_calibration(values["channel"], values["freq_hz"], values["input_uvpp"])
        values.update({"seconds": seconds, "n": int(round(seconds * self.fs)), "time": datetime.now(),
                       "last_got": 0, "last_change": time.perf_counter()})
        self.measuring = values
        self.link.begin_capture(values["n"])
        self.measure_button.config(state="disabled", text="Measuring...")
        self.progress["value"] = 0
        self.notebook.select(0)
        self._poll()

    def _poll(self):
        m = self.measuring
        if m is None:
            return
        got, _ = self.link.capture_progress()
        now = time.perf_counter()
        if got != m["last_got"]:
            m["last_got"], m["last_change"] = got, now
        self.progress["value"] = 100.0 * got / max(1, m["n"])
        settle_left = self.s["settle_s"] - got / self.fs
        if settle_left > 0:
            self._set_status(f"Measuring {self.channel_names[m['channel']]} at {m['freq_hz']:g} Hz: letting the "
                             f"amp settle ({settle_left:.1f} s)...", MUTED)
        else:
            self._set_status(f"Measuring {self.channel_names[m['channel']]} at {m['freq_hz']:g} Hz: "
                             f"{got / self.fs:.1f} of {m['seconds']:.0f} s", MUTED)
        result = self.link.take_capture()
        if result is not None:
            self._finish(result)
            return
        if now - m["last_change"] > 3.0 or self.link.error:
            self.link.cancel_capture()
            self._end_measurement()
            self._set_status("Measurement stopped: no data is arriving. " + (self.link.error or
                             "Check the USB cable and that env:stream is running."), RED)
            return
        self._poll_count += 1
        if self._poll_count % 5 == 0:   # twice per second: fit what has arrived so far
            self._live_fit()
        self.app.after(100, self._poll)

    def _live_fit(self):
        """While recording: the signal so far (after the settle time) with a sine fitted to it."""
        m = self.measuring
        rows = self.link.capture_rows_so_far()
        if len(rows) < int((self.s["settle_s"] + 0.5) * self.fs):
            return
        index = np.array([r[0] for r in rows], dtype=np.float64)
        t = (index - index[0]) / self.fs
        afe = np.array([r[2 + m["channel"]] for r in rows]) / self.divider
        keep = t >= self.s["settle_s"]
        fit = cm.sine_fit(t[keep], afe[keep], m["freq_hz"])
        self._draw_fit(t[keep], afe[keep], fit["fitted"], m["freq_hz"], m["channel"],
                       f"live: {2 * fit['amplitude']:.1f} mVpp so far")

    def _end_measurement(self):
        self.measuring = None
        self.measure_button.config(text="Measure")
        self._update_button()

    def _finish(self, result: dict):
        m = self.measuring
        try:
            analysis = cm.analyze_measurement(
                result["rows"], m["channel"], m["freq_hz"], m["input_uvpp"], self.divider, self.fs,
                self.s["settle_s"], self.s["clip_low_mv"], self.s["clip_high_mv"], self.s["bias_mv"],
                self.s["frequency_tolerance"], self.s["rate_tolerance"])
        except ValueError as exc:
            self._end_measurement()
            self._set_status(f"Could not analyse the measurement: {exc}", RED)
            return
        if result["restarted"]:
            analysis["warnings"].append("the board restarted during the measurement: measure again")
        number = len(self.results) + 1
        self._make_folder()
        freq_text = f"{m['freq_hz']:g}".replace(".", "p")  # 0.2 Hz -> "0p2" (no dot in the file name)
        raw_file = f"cal_{number:02d}_ch{m['channel'] + 1}_{freq_text}Hz.csv"
        row = {
            "number": number, "time": m["time"].isoformat(timespec="seconds"), "channel": m["channel"],
            "freq_hz": m["freq_hz"], "generator_vpp": m["generator_vpp"], "r_top_ohms": m["r_top"],
            "r_bottom_ohms": m["r_bottom"], "input_uvpp": m["input_uvpp"], "recorded_s": m["seconds"],
            "output_mvpp": analysis["output_mvpp"], "gain": analysis["gain"], "gain_db": analysis["gain_db"],
            "dc_mv": analysis["dc_mv"], "dc_offset_mv": analysis["dc_offset_mv"],
            "noise_mv_rms": analysis["noise_mv_rms"], "noise_input_uv_rms": analysis["noise_input_uv_rms"],
            "clipped": analysis["clipped"], "clipped_samples": analysis["clipped_samples"],
            "measured_rate_hz": analysis["measured_rate_hz"], "lost_samples": analysis["lost_samples"],
            "strongest_freq_hz": analysis["strongest_freq_hz"], "phase_deg": analysis["phase_deg"],
            "warnings": "; ".join(analysis["warnings"]), "raw_file": raw_file,
        }
        if self.link.simulated:
            row["simulated_expected_gain"] = FakeEeg.cal_expected_gain(m["channel"], m["freq_hz"])
        self.results.append(row)
        self._save_raw(raw_file, result["rows"], m, analysis)
        self._save_results()
        self._end_measurement()
        self.progress["value"] = 100
        self._draw_fit(analysis["t"], analysis["afe_mv"], analysis["fitted_mv"], m["freq_hz"], m["channel"],
                       "final fit")
        self._show_summary(row)
        self._refresh_table()
        if row["clipped"]:
            self._set_status(f"#{number}: CLIPPED - the signal hit the ADC's limits, so no gain was computed. "
                             "Lower the generator amplitude and measure again.", RED)
        elif row["warnings"]:
            self._set_status(f"#{number}: gain {row['gain']:.1f} ({row['gain_db']:.2f} dB), but: {row['warnings']}",
                             ORANGE)
        else:
            self._set_status(f"#{number}: {self.channel_names[m['channel']]} at {m['freq_hz']:g} Hz: gain "
                             f"{row['gain']:.1f} ({row['gain_db']:.2f} dB).", GREEN)

    # =========================================================================
    #                          RESULTS, PLOTS, GAINS
    # =========================================================================
    @staticmethod
    def _fmt(value, digits=".1f") -> str:
        return "-" if value is None else format(value, digits)

    def _show_summary(self, row: dict):
        lines = [f"#{row['number']}  {self.channel_names[row['channel']]}  {row['freq_hz']:g} Hz",
                 f"input   {row['input_uvpp']:9.1f} µVpp  ({row['generator_vpp']:g} Vpp)",
                 f"output  {row['output_mvpp']:9.1f} mVpp at the AFE",
                 f"gain    {self._fmt(row['gain']):>9}  ({self._fmt(row['gain_db'], '.2f')} dB)",
                 f"DC      {row['dc_mv']:9.1f} mV  ({row['dc_offset_mv']:+.1f} vs {self.s['bias_mv']:g})",
                 f"noise   {row['noise_mv_rms']:9.2f} mV RMS  (= {self._fmt(row['noise_input_uv_rms'], '.2f')} µV in)",
                 f"rate    {row['measured_rate_hz']:9.1f} samples/s",
                 f"clipped {'YES' if row['clipped'] else 'no':>9}  ({row['clipped_samples']} samples)"]
        if "simulated_expected_gain" in row:
            lines.append(f"(simulator's true gain here: {row['simulated_expected_gain']:.1f})")
        if row["warnings"]:
            lines.append("")
            lines += [f"! {w}" for w in row["warnings"].split("; ")]
        self.summary.config(text="\n".join(lines), fg=RED if row["clipped"] else (ORANGE if row["warnings"] else TEXT))

    def _refresh_table(self):
        self.table.delete(*self.table.get_children())
        for r in self.results:
            cells = [r["number"], self.channel_names[r["channel"]], f"{r['freq_hz']:g}", f"{r['input_uvpp']:.1f}",
                     f"{r['output_mvpp']:.1f}", self._fmt(r["gain"]), self._fmt(r["gain_db"], ".2f"),
                     f"{r['dc_mv']:.1f}", f"{r['dc_offset_mv']:+.1f}", f"{r['noise_mv_rms']:.2f}",
                     "YES" if r["clipped"] else "no", r["warnings"]]
            self.table.insert("", "end", values=cells, tags=("clipped",) if r["clipped"] else ())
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
        ax.grid(True, color=GRID, linewidth=0.8)
        ax.set_axisbelow(True)

    @staticmethod
    def _tidy(figure):
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            figure.tight_layout()

    def _empty(self, ax, canvas, figure, text):
        ax.clear()
        ax.set_axis_off()
        ax.text(0.5, 0.5, text, transform=ax.transAxes, ha="center", va="center", color=MUTED, fontsize=10)
        self._tidy(figure)
        canvas.draw_idle()

    def _draw_fit(self, t, afe_mv, fitted_mv, freq_hz, channel, label):
        """The last few cycles (at least 1 s) of the analysed signal, and the fitted sine."""
        window = max(1.0, 3.0 / freq_hz)
        show = t >= t[-1] - window
        ax = self.fit_axes
        ax.clear()
        ax.set_axis_on()
        self._style_axes(ax)
        # The fitted sine as a line, the measured samples as dots ON TOP of it,
        # so you can see whether they follow it
        ax.plot(t[show], fitted_mv[show], color=CHANNEL_COLORS[channel], linewidth=2.0, zorder=1,
                label=f"fitted {freq_hz:g} Hz sine")
        ax.plot(t[show], afe_mv[show], linestyle="none", marker="o", markersize=2.5, color=INK_SECONDARY, zorder=2,
                label="measured samples (AFE output)")
        ax.set_xlabel("time in the recording (s)", color=INK, fontsize=9)
        ax.set_ylabel("AFE output (mV)", color=INK, fontsize=9)
        ax.set_title(f"{self.channel_names[channel]}, {label}", color=INK, fontsize=10, loc="left")
        ax.legend(loc="lower right", bbox_to_anchor=(1.0, 1.0), ncol=2, fontsize=8, frameon=False,
                  labelcolor=INK_SECONDARY)
        self._tidy(self.fit_figure)
        self.fit_canvas.draw_idle()

    def plot_response(self):
        """Gain vs frequency (log axis) per channel, each channel's -3 dB line
        (3 dB below its gain at the reference frequency) and the cutoffs."""
        response = cm.frequency_response(self.results, self.s["reference_hz"])
        self.notebook.select(2)
        ax, fig, canvas = self.response_axes, self.response_figure, self.response_canvas
        if not response:
            self._empty(ax, canvas, fig, "No unclipped measurements yet.")
            self.cutoff_label.config(text="")
            return
        ax.clear()
        ax.set_axis_on()
        self._style_axes(ax)
        ax.grid(True, which="both", color=GRID, linewidth=0.6)
        lines = []
        for channel, entry in response.items():
            color = CHANNEL_COLORS[channel]
            gains_db = [20.0 * np.log10(g) for g in entry["gains"]]
            ax.semilogx(entry["freqs"], gains_db, marker="o", markersize=6, linewidth=2.0, color=color,
                        markeredgecolor=SURFACE, markeredgewidth=1.5, label=self.channel_names[channel])
            if entry["reference_gain"]:
                level = 20.0 * np.log10(entry["reference_gain"]) - 3.0
                ax.axhline(level, color=color, linewidth=1.0, linestyle="--")
                for key in ("low_cutoff_hz", "high_cutoff_hz"):
                    if entry[key]:
                        ax.axvline(entry[key], color=color, linewidth=0.8, linestyle=":")
                low = f"{entry['low_cutoff_hz']:.3g} Hz" if entry["low_cutoff_hz"] else "not reached (measure lower)"
                high = f"{entry['high_cutoff_hz']:.3g} Hz" if entry["high_cutoff_hz"] else "not reached (measure higher)"
                lines.append(f"{self.channel_names[channel]}: gain {entry['reference_gain']:.1f} at "
                             f"{self.s['reference_hz']:g} Hz.  -3 dB cutoffs: low {low}, high {high}.")
            else:
                lines.append(f"{self.channel_names[channel]}: measure at {self.s['reference_hz']:g} Hz first "
                             "(the -3 dB line is relative to it).")
        # Plain numbers on the log axis (0.5, 1, 2 ... instead of 10^0, 10^1)
        all_freqs = sorted({f for e in response.values() for f in e["freqs"]})
        ticks = [f for f in (0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100) if all_freqs[0] / 1.5 <= f <= all_freqs[-1] * 1.5]
        ax.set_xticks(ticks, [f"{f:g}" for f in ticks])
        ax.minorticks_off()
        ax.set_xlabel("frequency (Hz, log scale)", color=INK, fontsize=9)
        ax.set_ylabel("gain (dB)", color=INK, fontsize=9)
        ax.set_title(f"Frequency response (dashed: 3 dB below each channel's {self.s['reference_hz']:g} Hz gain; "
                     "dotted: the cutoffs)", color=INK, fontsize=10, loc="left")
        ax.legend(loc="lower center", fontsize=8, frameon=False, labelcolor=INK_SECONDARY)
        self._tidy(fig)
        canvas.draw_idle()
        self.cutoff_label.config(text="\n".join(lines))

    def save_gains(self):
        """Stores each channel's gain at the reference frequency in calibration.json,
        and shows the firmware command and the hardware_config.h line."""
        refs = cm.reference_gains(self.results, self.s["reference_hz"])
        if all(r["gain"] is None for r in refs):
            self._set_status(f"Measure at {self.s['reference_hz']:g} Hz first (unclipped): \"Save gains\" uses "
                             "those measurements.", RED)
            self.notebook.select(1)
            return
        if self.link.use_fake and not messagebox.askyesno(
                "Save simulated gains?",
                "These gains come from the SIMULATED / fake signal, not from your amp boards.\n\n"
                "Save them to calibration.json anyway (the app will use them)?"):
            return
        previous = calibrated_amp_gains(self.s["calibration_file"])
        gains, kept = [], []
        for ch in (0, 1):
            if refs[ch]["gain"] is not None:
                gains.append(round(refs[ch]["gain"], 1))  # rounded ONCE: the file and the printed lines match
            else:
                gains.append(previous[ch])
                kept.append(ch)
        data = {
            "ch1_amp_gain": gains[0],
            "ch2_amp_gain": gains[1],
            "what": "amp gain = AFE output / AFE input (electrodes -> before the 10k/20k divider), "
                    "measured by Calibration mode at the reference frequency",
            "reference_hz": self.s["reference_hz"],
            "saved_at": datetime.now().isoformat(timespec="seconds"),
            "eeg_source": self.link.eeg_source,
            "session_folder": str(self.folder.relative_to(self.folder.parents[2])) if self.folder else None,
            "measurements_used": {"ch1": refs[0]["count"], "ch2": refs[1]["count"]},
            "kept_from_before": [f"ch{ch + 1}" for ch in kept],
            "divider_ratio": self.divider,
        }
        path = Path(self.s["calibration_file"])
        path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        if self.folder:
            (self.folder / "gains_saved.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        # The firmware needs a number for both channels: a channel never calibrated keeps the board's AMP_GAIN
        firmware = [g if g else self.board_gain for g in gains]
        mean = sum(firmware) / 2.0
        def describe(ch):
            if ch in kept:
                return f"CH{ch + 1} {firmware[ch]:.1f} (" + ("kept from before" if gains[ch] else "board AMP_GAIN") + ")"
            return f"CH{ch + 1} {firmware[ch]:.1f} (median of {refs[ch]['count']} at {self.s['reference_hz']:g} Hz)"
        text = "\n".join([
            f"Saved to {path.name}:  {describe(0)},  {describe(1)}",
            "The app now uses these for µV (Capture mode, session meta.json), unless CHANNEL_AMP_GAINS is set.",
            "",
            "Firmware serial command (type it in the Serial Monitor + Enter):",
            f"    gain {firmware[0]:.1f} {firmware[1]:.1f}",
            "include/hardware_config.h (it has ONE gain for both channels: their average):",
            f"    const float AMP_GAIN = {mean:.1f};  // calibrated {datetime.now():%Y-%m-%d}: "
            f"CH1 {firmware[0]:.1f}, CH2 {firmware[1]:.1f} at {self.s['reference_hz']:g} Hz",
        ])
        print("\n" + text + "\n")
        self.output_text.delete("1.0", "end")
        self.output_text.insert("1.0", text)
        self.notebook.select(1)
        self._set_status(f"Gains saved to {path.name}: CH1 {self._fmt(gains[0])}, CH2 {self._fmt(gains[1])}.", GREEN)

    # =========================================================================
    #                                 SAVING
    # =========================================================================
    def _make_folder(self):
        if self.folder is not None:
            return
        root = Path(self.s["folder"])
        stamp = datetime.now().strftime("%Y-%m-%d_%H-%M-%S")
        folder, n = root / stamp, 2
        while folder.exists():
            folder, n = root / f"{stamp}_{n}", n + 1
        folder.mkdir(parents=True)
        self.folder = folder
        self.footer.config(text=f"Saving to data_captures/calibration/{folder.name}/")
        link = self.link
        meta = {
            "created_at": datetime.now().isoformat(timespec="seconds"),
            "what": "Calibration mode of python/stress_task: amp gain per channel",
            "eeg_source": link.eeg_source, "port": link.port, "firmware": link.info,
            "sample_rate_hz": self.fs, "divider_ratio": self.divider, "board_amp_gain": self.board_gain,
            "settings": {k: (v if isinstance(v, (int, float, str, list, tuple)) else str(v)) for k, v in self.s.items()},
            "method": {
                "input_uvpp": "generator Vpp x R_bottom / (R_top + R_bottom) x 1e6",
                "afe_output_mv": "ADC mV / divider_ratio",
                "fit": "least squares a*sin(2 pi f t) + b*cos(2 pi f t) + c at the typed frequency f, "
                       "t from the board's sample_index, after dropping the settle time",
                "gain": "2 x sqrt(a^2 + b^2) (output mVpp) x 1000 / input uVpp",
                "noise": "RMS of the fit's residual (AFE output mV)",
                "clipping": "any analysed ADC reading <= clip_low_mv or >= clip_high_mv: no gain",
            },
            "simulated_true_gains": list(FakeEeg.CAL_GAINS) if link.simulated else None,
            "files": {"results.csv": "one row per measurement",
                      "cal_NN_chC_FHz.csv": "raw samples: sample_index, seconds, analyzed, ch1_mV, ch2_mV, "
                                            "afe_mV (channel under test), fit_mV",
                      "gains_saved.json": "what \"Save gains\" wrote to calibration.json"},
        }
        (folder / "meta.json").write_text(json.dumps(meta, indent=2, ensure_ascii=False), encoding="utf-8")

    def _save_raw(self, name: str, rows, m: dict, analysis: dict):
        index0 = rows[0][0]
        fitted = {}  # sample position (from the start) -> fitted value, for the analysed samples
        for t, value in zip(analysis["t"], analysis["fitted_mv"]):
            fitted[int(round(t * self.fs))] = value
        with open(self.folder / name, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["sample_index", "seconds", "analyzed", "ch1_mV", "ch2_mV", "afe_mV", "fit_mV"])
            for index, seconds, ch1, ch2 in rows:
                position = int(index - index0)
                fit = fitted.get(position)
                afe = (ch1, ch2)[m["channel"]] / self.divider
                w.writerow([index, f"{seconds:.4f}", 0 if fit is None else 1, f"{ch1:.2f}", f"{ch2:.2f}",
                            f"{afe:.2f}", "" if fit is None else f"{fit:.2f}"])

    def _save_results(self):
        columns = ["number", "time", "channel", "freq_hz", "generator_vpp", "r_top_ohms", "r_bottom_ohms",
                   "input_uvpp", "recorded_s", "output_mvpp", "gain", "gain_db", "dc_mv", "dc_offset_mv",
                   "noise_mv_rms", "noise_input_uv_rms", "clipped", "clipped_samples", "measured_rate_hz",
                   "lost_samples", "strongest_freq_hz", "phase_deg", "warnings", "raw_file"]
        if self.link.simulated:
            columns.append("simulated_expected_gain")
        with open(self.folder / "results.csv", "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(columns)
            for r in self.results:
                values = []
                for c in columns:
                    v = r.get(c)
                    if c == "channel":
                        v = f"CH{v + 1}"
                    elif isinstance(v, float):
                        v = f"{v:.6g}"
                    values.append("" if v is None else v)
                w.writerow(values)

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
        text = f"EEG ({link.eeg_source}): {rate} samples/s  ·  {len(self.results)} measurement(s)"
        if self.folder:
            text = f"Saving to data_captures/calibration/{self.folder.name}/   ·   " + text
        color = MUTED
        if link.error or link.is_stalled():
            text = "EEG PROBLEM: " + (link.error or "no data is arriving") + "   ·   " + text
            color = RED
        self.footer.config(text=text, fg=color)
        self.app.after(1000, self._update_stream_status)

    def leave(self):
        if self.measuring is not None:
            self.link.cancel_capture()
        if self.link.simulated:
            self.link.set_sim_mode("normal")
        self.app.leave_calibration_mode()
