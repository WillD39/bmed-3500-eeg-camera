"""
live_plot.py - the live plot of both EEG channels (used by the signal check
and by Capture mode).

Each channel gets its own half of the canvas and its own vertical scale,
centred on the channel's average, so a small signal on top of a big DC level
(~1650 mV at the ADC pin) is still easy to see. Redrawn 10 times per second.
"""

from __future__ import annotations

import tkinter as tk

PLOT_COLORS = ("#e8590c", "#1f6feb")  # CH1 orange, CH2 blue
LABEL_COLOR = "#6b7280"
GRID_COLOR = "#d8dde5"
FONT = "Segoe UI"


class LivePlot:
    """plot = LivePlot(parent, link, names, schedule); plot.canvas.pack()

    link      the EegLink (its recent_samples() are drawn)
    names     the two channel names, e.g. ("CH1 (Fp1, A0)", "CH2 (Fp2, A1)")
    schedule  a function like root.after(ms, callback) - the app's own, so the
              plot stops by itself when the screen changes
    uv_per_mv optional, one number per channel: also show the scale in µV at the electrodes
    """

    def __init__(self, parent, link, names, schedule, width: int = 1100, height: int = 420,
                 seconds: float = 5.0, uv_per_mv=None):
        self.link = link
        self.names = names
        self.schedule = schedule
        self.width, self.height = width, height
        self.seconds = seconds
        self.uv_per_mv = uv_per_mv
        self.canvas = tk.Canvas(parent, width=width, height=height, bg="white", highlightthickness=1,
                                highlightbackground=GRID_COLOR)
        self.panel = height / 2
        self.lines = [self.canvas.create_line(0, 0, 0, 0, fill=PLOT_COLORS[i], width=1) for i in range(2)]
        self.texts = [self.canvas.create_text(8, 8 + i * self.panel, anchor="nw", text=names[i], fill=LABEL_COLOR,
                                              font=(FONT, 10)) for i in range(2)]
        self.canvas.create_line(0, self.panel, width, self.panel, fill=GRID_COLOR)
        self._draw()

    def _draw(self):
        samples = self.link.recent_samples(self.seconds)
        left = 10
        if len(samples) > 2:
            per_pixel = max(1, len(samples) // (self.width - left))
            n_max = self.seconds * self.link.sample_rate_hz
            for ch in range(2):
                values = [s[ch] for s in samples]
                mean = sum(values) / len(values)
                span = max(5.0, max(abs(v - mean) for v in values)) * 1.15
                middle = ch * self.panel + self.panel / 2 + 8
                scale = (self.panel / 2 - 16) / span
                coords = []
                for start in range(0, len(values), per_pixel):  # min and max per pixel: hum stays visible
                    chunk = values[start:start + per_pixel]
                    x = self.width - (len(values) - start) / n_max * (self.width - left)
                    coords += [x, middle - (max(chunk) - mean) * scale, x, middle - (min(chunk) - mean) * scale]
                self.canvas.coords(self.lines[ch], *coords)
                text = f"{self.names[ch]}   (scale ±{span:.0f} mV around {mean:.0f} mV"
                if self.uv_per_mv:
                    text += f" = ±{span * self.uv_per_mv[ch]:.0f} µV at the electrodes"
                self.canvas.itemconfigure(self.texts[ch], text=text + ")")
        self.schedule(100, self._draw)
