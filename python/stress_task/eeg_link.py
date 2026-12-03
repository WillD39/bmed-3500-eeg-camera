"""
eeg_link.py - talks to the XIAO running Stage 7, and records the EEG.

What it does:
  - Opens the serial (USB) port, asks the board for its "info", and starts the
    stream. Lines from the board are one of three kinds:
        1234,1672.41,1658.03    data: sample_index, ch1 mV, ch2 mV
        {"firmware": ...}       the answer to "info" (JSON)
        # some message          everything else (warnings start with "# WARNING")
  - Reads the stream in a BACKGROUND THREAD, so the experiment screens never
    have to wait for it, and writes every sample to eeg.csv.
  - Writes events to events.csv. Each event is stamped with the sample_index
    of the newest sample received, so EEG and events line up exactly.
  - Notices lost samples (a jump in sample_index) and writes a
    "dropped_samples" event, and notices if the board restarted.
  - Has a SIMULATED board (fake EEG made on the laptop), so the whole app can
    be tested with no XIAO at all.
  - For Capture mode: streams without recording a session, and collects
    "the next N samples" of both channels on request (begin_capture).

The experiment screens are in stress_task.py.
"""

from __future__ import annotations

import csv
import json
import math
import random
import threading
import time
from collections import deque
from pathlib import Path

# The name shown in the port list for "no board, fake EEG made on the laptop"
SIMULATED_PORT = "Simulated (no board)"

# The simulated board's signal modes (Capture mode): shown name -> mode
SIM_MODES = {
    "eyes open (normal)": "normal",
    "eyes closed (strong alpha)": "eyes_closed",
    "shorted inputs (noise only)": "shorted",
}

# What the stress-task app expects to talk to
EXPECTED_FIRMWARE = "stage7_eeg_stream"

BAUD_RATE = 115200          # (the XIAO's USB port ignores it, but pyserial needs a number)

# The timing and the signal-quality limits are app settings, in app_settings.py:
#   STALL_SECONDS          no data for this long while recording = "stream_stalled"
#   FLUSH_EVERY_SECONDS    how often eeg.csv is pushed to the disk
#   RECENT_SECONDS         how much signal is kept in memory for the live plot
#   QUALITY_SECONDS, CLIP_LOW_MV, CLIP_HIGH_MV, FLAT_RMS_MV, LARGE_RMS_MV,
#   LARGE_PEAK_TO_PEAK_MV, HUM_SHARE, HUM_MIN_MV, LINE_FREQ_HZ
#                          the signal-quality checks (mV at the ADC pin), see check_quality()
from app_settings import (  # noqa: E402
    STALL_SECONDS, FLUSH_EVERY_SECONDS, RECENT_SECONDS,
    AUTO_RECONNECT, RECONNECT_AFTER_S, RECONNECT_EVERY_S, RESET_BOARD_ON_RECONNECT,
    QUALITY_SECONDS, CLIP_LOW_MV, CLIP_HIGH_MV, FLAT_RMS_MV, LARGE_RMS_MV, LARGE_PEAK_TO_PEAK_MV,
    HUM_SHARE, HUM_MIN_MV, LINE_FREQ_HZ,
    # The simulated board is built like the real one: these come from include/hardware_config.h
    AFE_BIAS_MV, AFE_SUPPLY_MV, BOARD_AMP_GAIN, BOARD_DIVIDER_RATIO, ADC_MAX_MV, hardware_constant,
)


# =============================================================================
#                             SIGNAL-QUALITY CHECK
# =============================================================================
def check_quality(values: list[float], sample_rate_hz: float) -> dict:
    """Looks at one channel's recent values (mV at the ADC) and returns
    {"flags": [...], "dc": ..., "rms": ..., "hum": ...}. flags is ["OK"] if fine."""
    n = len(values)
    if n < sample_rate_hz * 0.5:
        return {"flags": ["NO DATA"], "dc": 0.0, "rms": 0.0, "hum": 0.0}
    mean = sum(values) / n
    rms = math.sqrt(sum((v - mean) ** 2 for v in values) / n)
    low, high = min(values), max(values)

    # Size of the 60 Hz part: compare the signal with a 60 Hz sine and cosine
    # (this is one point of a Fourier transform). 2 s holds exactly 120 cycles.
    re = im = 0.0
    step = 2.0 * math.pi * LINE_FREQ_HZ / sample_rate_hz
    for i, v in enumerate(values):
        re += (v - mean) * math.cos(step * i)
        im += (v - mean) * math.sin(step * i)
    hum = 2.0 * math.hypot(re, im) / n  # the 60 Hz sine's size (amplitude), mV

    flags = []
    if low <= CLIP_LOW_MV or high >= CLIP_HIGH_MV:
        flags.append("CLIPPING")
    if rms < FLAT_RMS_MV:
        flags.append("FLAT LINE")
    if rms > LARGE_RMS_MV or high - low > LARGE_PEAK_TO_PEAK_MV:
        flags.append("VERY LARGE")
    if hum > HUM_MIN_MV and (hum * hum / 2.0) > HUM_SHARE * rms * rms:
        flags.append("STRONG 60 Hz")
    return {"flags": flags or ["OK"], "dc": mean, "rms": rms, "hum": hum}


# =============================================================================
#                      FAKE EEG (for the simulated board)
# =============================================================================
class _BandPass:
    """A 2nd-order band-pass filter (Audio EQ Cookbook, peak gain 1) that turns
    white noise into noise around one frequency, like an EEG rhythm."""

    def __init__(self, sample_rate_hz: float, center_hz: float, q: float):
        w0 = 2 * math.pi * center_hz / sample_rate_hz
        alpha = math.sin(w0) / (2 * q)
        a0 = 1 + alpha
        self.b0, self.b2 = alpha / a0, -alpha / a0
        self.a1, self.a2 = -2 * math.cos(w0) / a0, (1 - alpha) / a0
        self.z1 = self.z2 = 0.0

    def process(self, x: float) -> float:
        y = self.b0 * x + self.z1
        self.z1 = -self.a1 * y + self.z2
        self.z2 = self.b2 * x - self.a2 * y
        return y


class FakeEeg:
    """Realistic-ish EEG for two channels, in mV at the ADC pin (like the board):
    1/f background noise + alpha (around 10 Hz) + beta (around 20 Hz), plus a
    little amplifier noise and 60 Hz hum that are always there.
    With stress = True, alpha is halved and beta doubled (like the board's
    "fake_stress on"). Same idea as the fake signal in Stage 7.

    Capture mode can also pick a "mode" (see SIM_MODES):
        normal       eyes open, as above
        eyes_closed  alpha 3x bigger (what closing the eyes does to real EEG)
        shorted      no EEG at all, only amplifier noise + hum: like the
                     amp inputs connected together (a noise-floor test)

    Calibration mode uses one more mode, "calibration" (set_calibration()):
    a function generator's sine goes into ONE channel's amp board, which is
    simulated like Ty's analog front end (AFE, schematic in docs/02):
        AFE output = 1.65 V resting level + gain x first-order high-pass (0.45 Hz)
                     x first-order low-pass (45.2 Hz) x the input sine + noise,
                     kept inside the 0 - 3.3 V supply
        ADC pin    = AFE output x the divider ratio (1.0: our boards have none)
    plus the board's own 80 Hz anti-aliasing low-pass (it is in the real
    stream too). CAL_GAINS are the "true" gains a calibration should find
    (times the filters' loss at the test frequency: see cal_expected_gain()).
    The resting level, supply, divider and gain come from include/hardware_config.h,
    like on the real board."""

    BACKGROUND_UV = 10.0   # 1/f ("pink") background, uV RMS at the electrodes
    ALPHA_UV = 8.0         # alpha rhythm, uV RMS (relaxed)
    BETA_UV = 3.0          # beta activity, uV RMS (relaxed)
    AMP_NOISE_UV = 0.5     # the amplifier's own noise, uV RMS (white, always there)
    HUM_UV = 0.5           # 60 Hz mains pickup, uV amplitude (always there)
    STRESS_ALPHA = 0.5
    STRESS_BETA = 2.0
    ADC_NOISE_MV = 1.0
    DC_MV = (1670.0, 1655.0)
    TOTAL_GAIN = BOARD_AMP_GAIN * BOARD_DIVIDER_RATIO  # amp gain x divider, like the board (hardware_config.h)
    # (background, alpha, beta) size factors for each mode
    MODE_FACTORS = {"normal": (1.0, 1.0, 1.0), "eyes_closed": (1.0, 3.0, 1.0), "shorted": (0.0, 0.0, 0.0)}

    # ---- The simulated amp boards for Calibration mode ("calibration" mode) ----
    CAL_GAINS = (1000.0, 1200.0)  # mid-band gain of CH1 and CH2 (electrodes -> AFE output)
    # Ty's schematic: high-pass R4 16 kOhm + C1 22 uF, low-pass R5 1.6 MOhm || C2 2.2 nF
    CAL_HPF_HZ = 1.0 / (2.0 * math.pi * 16e3 * 22e-6)    # the AFE's first-order high-pass (0.452 Hz)
    CAL_LPF_HZ = 1.0 / (2.0 * math.pi * 1.6e6 * 2.2e-9)  # the AFE's first-order low-pass (45.2 Hz)
    CAL_BIAS_MV = AFE_BIAS_MV     # the AFE output's resting level (1650 mV, hardware_config.h)
    CAL_DIVIDER = BOARD_DIVIDER_RATIO  # between the AFE output and the ADC pin (1.0 = none)
    CAL_NOISE_MV = 2.0            # noise at the AFE output, mV RMS
    CAL_HUM_MV = 0.5              # 60 Hz pickup at the AFE output, mV amplitude
    CAL_AFE_MAX_MV = AFE_SUPPLY_MV  # the AFE output can't go below 0 V or above its 3.3 V supply
    # (the ADC itself reads 0 .. ADC_MAX_MV = 3100 mV, from hardware_config.h)
    # the board's anti-aliasing low-pass (Butterworth), from hardware_config.h
    BOARD_AA_HZ = hardware_constant("ANTI_ALIAS_CUTOFF_HZ")
    BOARD_AA_ORDER = int(hardware_constant("ANTI_ALIAS_ORDER"))

    def __init__(self, sample_rate_hz: float = 250.0, seed: int | None = None):
        self.rng = random.Random(seed)
        self.stress = False
        self.mode = "normal"
        self.sample_rate_hz = sample_rate_hz
        self.alpha_gain = self.beta_gain = self.background_gain = 1.0
        self.hum_phase = 0.0
        # Calibration mode: which channel gets the generator's sine, its frequency and size
        self.cal_channel, self.cal_freq_hz, self.cal_input_uvpp = 0, 10.0, 0.0
        self.cal_phase = 0.0
        self.channels = [self._new_channel(sample_rate_hz) for _ in range(2)]
        # Measure each part's size once, so it can be scaled to exactly the wanted RMS
        test = self._new_channel(sample_rate_hz)
        sums = [0.0, 0.0, 0.0]
        count = 6000
        for i in range(count + 500):
            parts = self._parts(test)
            if i >= 500:  # skip the first 2 s while the filters settle
                for k in range(3):
                    sums[k] += parts[k] ** 2
        self.scales = [1.0 / math.sqrt(s / count) for s in sums]

    def _new_channel(self, sample_rate_hz):
        return {"pink": [0.0, 0.0, 0.0], "alpha": _BandPass(sample_rate_hz, 10.0, 10.0 / 3.0),
                "beta": _BandPass(sample_rate_hz, 20.0, 2.0)}

    def _parts(self, ch) -> tuple[float, float, float]:
        """One step of each part, unscaled: (pink noise, alpha noise, beta noise)"""
        white = self.rng.gauss(0.0, 1.0)
        p = ch["pink"]  # Paul Kellet's "economy" pink-noise filter
        p[0] = 0.99765 * p[0] + white * 0.0990460
        p[1] = 0.96300 * p[1] + white * 0.2965164
        p[2] = 0.57000 * p[2] + white * 1.0526913
        pink = p[0] + p[1] + p[2] + white * 0.1848
        return pink, ch["alpha"].process(self.rng.gauss(0.0, 1.0)), ch["beta"].process(self.rng.gauss(0.0, 1.0))

    # ---------------------------------------------------- Calibration mode
    def set_calibration(self, channel: int, freq_hz: float, input_uvpp: float):
        """Switches to "calibration" mode: a sine of input_uvpp (µV peak-to-peak at
        the AFE input) at freq_hz goes into channel 0 (CH1) or 1 (CH2)."""
        self.mode = "calibration"
        self.cal_channel, self.cal_freq_hz, self.cal_input_uvpp = int(channel), float(freq_hz), float(input_uvpp)

    @classmethod
    def cal_response(cls, freq_hz: float) -> complex:
        """The simulated AFE's filters + the board's anti-aliasing filter at one
        frequency, as a complex number (its size = the gain factor, its angle = the phase)."""
        x_high, x_low = freq_hz / cls.CAL_HPF_HZ, freq_hz / cls.CAL_LPF_HZ
        high_pass = 1j * x_high / (1.0 + 1j * x_high)   # first-order high-pass
        low_pass = 1.0 / (1.0 + 1j * x_low)             # first-order low-pass
        anti_alias = 1.0 / math.sqrt(1.0 + (freq_hz / cls.BOARD_AA_HZ) ** (2 * cls.BOARD_AA_ORDER))
        return high_pass * low_pass * anti_alias

    @classmethod
    def cal_expected_gain(cls, channel: int, freq_hz: float) -> float:
        """The gain a perfect calibration should measure at freq_hz (AFE output / AFE input)."""
        return cls.CAL_GAINS[channel] * abs(cls.cal_response(freq_hz))

    def _calibration_sample(self) -> tuple[float, float]:
        step = 2.0 * math.pi * self.cal_freq_hz / self.sample_rate_hz
        self.cal_phase = (self.cal_phase + step) % (2.0 * math.pi)
        self.hum_phase = (self.hum_phase + 2.0 * math.pi * 60.0 / self.sample_rate_hz) % (2.0 * math.pi)
        response = self.cal_response(self.cal_freq_hz)
        out = []
        for ch in range(2):
            afe_mv = self.CAL_BIAS_MV + self.rng.gauss(0.0, self.CAL_NOISE_MV) + self.CAL_HUM_MV * math.sin(self.hum_phase)
            if ch == self.cal_channel:
                # input amplitude: µVpp / 2 = µV peak -> mV peak at the AFE output
                peak_mv = self.cal_input_uvpp / 2.0 / 1000.0 * self.CAL_GAINS[ch] * abs(response)
                afe_mv += peak_mv * math.sin(self.cal_phase + math.atan2(response.imag, response.real))
            afe_mv = min(max(afe_mv, 0.0), self.CAL_AFE_MAX_MV)
            mv = afe_mv * self.CAL_DIVIDER + self.rng.gauss(0.0, self.ADC_NOISE_MV)
            out.append(min(max(mv, 0.0), ADC_MAX_MV))
        return out[0], out[1]

    def next_sample(self) -> tuple[float, float]:
        if self.mode == "calibration":
            return self._calibration_sample()
        # Move the sizes smoothly (about 0.2 s) toward their targets
        background, alpha_mode, beta_mode = self.MODE_FACTORS.get(self.mode, (1.0, 1.0, 1.0))
        alpha_target = alpha_mode * (self.STRESS_ALPHA if self.stress else 1.0)
        beta_target = beta_mode * (self.STRESS_BETA if self.stress else 1.0)
        self.background_gain += 0.02 * (background - self.background_gain)
        self.alpha_gain += 0.02 * (alpha_target - self.alpha_gain)
        self.beta_gain += 0.02 * (beta_target - self.beta_gain)
        self.hum_phase = (self.hum_phase + 2.0 * math.pi * 60.0 / self.sample_rate_hz) % (2.0 * math.pi)
        hum = self.HUM_UV * math.sin(self.hum_phase)
        out = []
        for i, ch in enumerate(self.channels):
            pink, alpha, beta = self._parts(ch)
            uv = (self.BACKGROUND_UV * self.background_gain * self.scales[0] * pink +
                  self.ALPHA_UV * self.alpha_gain * self.scales[1] * alpha +
                  self.BETA_UV * self.beta_gain * self.scales[2] * beta +
                  self.rng.gauss(0.0, self.AMP_NOISE_UV) + hum)
            mv = self.DC_MV[i] + uv * self.TOTAL_GAIN / 1000.0 + self.rng.gauss(0.0, self.ADC_NOISE_MV)
            out.append(min(max(mv, 0.0), ADC_MAX_MV))
        return out[0], out[1]


class SimulatedBoard:
    """Pretends to be a XIAO running Stage 7, so the app can run with no board.
    It has the same methods the app uses on a real serial port (readline,
    write, close), and makes fake EEG lines in real time, 250 per second."""

    def __init__(self, sample_rate_hz: int = 250):
        self.sample_rate_hz = sample_rate_hz
        self.fake = FakeEeg(sample_rate_hz)
        self.lock = threading.Lock()
        self.pending = deque([b"# SIMULATED board: fake EEG made on the laptop (no XIAO needed)\n"])
        self.streaming = False
        self.index = 0
        self.next_time = 0.0

    def write(self, data: bytes) -> int:
        for command in data.decode("ascii", "replace").splitlines():
            self._handle(command.strip().lower())
        return len(data)

    def _handle(self, command: str):
        with self.lock:
            if command == "start":
                self.streaming, self.index, self.next_time = True, 0, time.perf_counter()
                self.pending.append(b"# streaming started (sample_index starts at 0)\n")
            elif command == "stop":
                self.streaming = False
                self.pending.append(b"# streaming stopped\n")
            elif command == "info":
                info = {"firmware": "simulator", "version": "1.0.0", "sample_rate_hz": self.sample_rate_hz,
                        "ch1_pin": "A0", "ch1_electrode": "Fp1", "ch2_pin": "A1", "ch2_electrode": "Fp2",
                        "units": "mV at the ADC pin, DC not removed", "divider_ratio": BOARD_DIVIDER_RATIO,
                        "amp_gain": BOARD_AMP_GAIN, "total_gain": FakeEeg.TOTAL_GAIN, "adc_max_mv": ADC_MAX_MV,
                        "streaming": self.streaming, "fake": True, "fake_stress": self.fake.stress}
                self.pending.append((json.dumps(info) + "\n").encode())
            elif command in ("fake_stress on", "fake_stress off"):
                self.fake.stress = command.endswith("on")
                self.pending.append(f"# fake_stress {'ON' if self.fake.stress else 'OFF'}\n".encode())
            elif command.startswith("sim ") and command[4:] in FakeEeg.MODE_FACTORS:
                # Simulator only (the real Stage 7 doesn't know this command)
                self.fake.mode = command[4:]
                self.pending.append(f"# simulated signal: {self.fake.mode}\n".encode())
            elif command.startswith("sim_cal "):
                # Simulator only: "sim_cal <channel 0|1> <freq Hz> <input uVpp>" (Calibration mode)
                try:
                    channel, freq_hz, input_uvpp = command.split()[1:4]
                    self.fake.set_calibration(int(channel), float(freq_hz), float(input_uvpp))
                    self.pending.append(f"# simulated calibration: CH{int(channel) + 1}, {float(freq_hz):g} Hz, "
                                        f"{float(input_uvpp):g} uVpp in\n".encode())
                except ValueError:
                    self.pending.append(b"# ERROR: sim_cal <channel 0|1> <freq Hz> <input uVpp>\n")

    def readline(self) -> bytes:
        with self.lock:
            if self.pending:
                return self.pending.popleft()
            streaming = self.streaming
        if not streaming:
            time.sleep(0.02)
            return b""
        wait = self.next_time - time.perf_counter()
        if wait > 0:
            time.sleep(min(wait, 0.02))
            if time.perf_counter() < self.next_time:
                return b""
        with self.lock:
            ch1, ch2 = self.fake.next_sample()
            line = f"{self.index},{ch1:.2f},{ch2:.2f}\n".encode()
            self.index += 1
            self.next_time += 1.0 / self.sample_rate_hz
        return line

    def reset_input_buffer(self):
        pass

    def close(self):
        pass


# =============================================================================
#                                 PORTS
# =============================================================================
def list_serial_ports() -> list[tuple[str, str]]:
    """Returns [(device, description), ...]. Espressif boards (the XIAO) come first."""
    try:
        from serial.tools import list_ports
    except ImportError:
        return []
    ports = sorted(list_ports.comports(), key=lambda p: (p.vid != 0x303A, p.device))
    return [(p.device, f"{p.device} - {p.description}") for p in ports]


# =============================================================================
#                                THE LINK
# =============================================================================
class EegLink:
    """The connection to the board, plus the recording of eeg.csv and events.csv.

    Use it like this (stress_task.py does):
        link = EegLink(port="COM3", use_fake=False)   # port=None = simulated board
        link.connect()                                # (slow: run it in a thread)
        link.start_recording(session_folder, t0)
        link.mark_event("baseline_start")
        ...
        link.stop()
    """

    def __init__(self, port: str | None, use_fake: bool):
        self.port = port
        self.simulated = port is None
        self.use_fake = use_fake or self.simulated
        self.eeg_source = "simulated" if self.simulated else ("fake_on_board" if use_fake else "real")
        self.info: dict = {}
        self.sample_rate_hz = 250.0
        self.error = ""                     # set if the connection is lost
        self.board_messages: deque = deque(maxlen=50)

        self.samples_received = 0           # data lines received (recording or not)
        self.samples_written = 0            # data lines written to eeg.csv
        self.dropped_total = 0              # samples missing (gaps in sample_index)
        self.restarts = 0                   # times the board's sample_index started over
        self.reconnects = 0                 # times the app reopened the port by itself
        self.latest_index: int | None = None  # newest sample_index written to eeg.csv
        self.last_data_time = 0.0           # time.perf_counter() of the newest data line
        self.recent: deque = deque(maxlen=int(RECENT_SECONDS * 250))  # (ch1, ch2) for the plot

        self._conn = None
        self._thread: threading.Thread | None = None
        self._stop = threading.Event()
        self._info_received = threading.Event()
        self._write_lock = threading.Lock()
        self._events_lock = threading.Lock()

        self._recording = False
        self._waiting_for_first_sample = False
        self._t0 = 0.0
        self._eeg_file = self._eeg_writer = None
        self._events_file = self._events_writer = None
        self._last_flush = 0.0
        self._last_device_index: int | None = None
        self._last_rx_time = 0.0
        self._offset = 0                    # added to the board's index after a board restart
        self._stall_reported = False
        self._last_start_sent = 0.0         # when "start" was last sent because of a stall
        self._reconnect_tries = 0           # reconnect tries since the data stopped
        self._next_reconnect = 0.0          # time.perf_counter() of the next try
        self._fake_stress = False           # fake EEG only: is "fake_stress" on (resent after a reset)
        self._streaming = False             # streaming WITHOUT recording (Capture mode)
        self._capture: dict | None = None   # the capture being collected (Capture mode)
        self._capture_lock = threading.Lock()

    # ------------------------------------------------------------------ setup
    def connect(self, timeout_s: float = 8.0):
        """Opens the port, checks it is Stage 7, and sets the fake signal on/off.
        Raises ConnectionError with a plain-English message if anything fails."""
        if self.simulated:
            self._conn = self._open_port()
        else:
            try:
                import serial
            except ImportError:
                raise ConnectionError("pyserial is not installed. Run:  pip install -r python/requirements.txt")
            try:
                self._conn = self._open_port()
            except serial.SerialException as exc:
                raise ConnectionError(
                    f"Could not open {self.port}. Is the PlatformIO Serial Monitor, Teleplot or the "
                    f"live plot page still using it? Close them and try again.\n({exc})")
        self._stop.clear()
        self._thread = threading.Thread(target=self._reader_loop, name="eeg-reader", daemon=True)
        self._thread.start()

        # Ask for "info" until it answers. Opening the port may restart the board,
        # which then needs a moment before it listens.
        deadline = time.perf_counter() + timeout_s
        while not self._info_received.is_set():
            if time.perf_counter() > deadline:
                hint = ""
                if any("STAGE 6" in m for m in self.board_messages):
                    hint = " The board is running Stage 6: upload Stage 7."
                self.close()
                raise ConnectionError(f"No answer from the board on {self.port}. Is Stage 7 uploaded?{hint}")
            self.send("stop")
            self.send("info")
            self._info_received.wait(0.6)

        firmware = self.info.get("firmware")
        if firmware not in (EXPECTED_FIRMWARE, "simulator"):
            self.close()
            raise ConnectionError(f"The board runs '{firmware}', not '{EXPECTED_FIRMWARE}'. Upload Stage 7.")
        self.sample_rate_hz = float(self.info.get("sample_rate_hz", 250))
        self.recent = deque(maxlen=int(RECENT_SECONDS * self.sample_rate_hz))
        self._send_setup()

    def _open_port(self):
        """A new connection to the board: the serial port (or a new simulated board).
        Used by connect() and by the reconnect."""
        if self.simulated:
            return SimulatedBoard()
        import serial
        return serial.Serial(self.port, BAUD_RATE, timeout=0.2, write_timeout=1.0)

    def _send_setup(self):
        """Fake signal on/off as chosen on the start screen. Sent after connecting, and
        again after a reconnect (a reset board forgets it)."""
        if not self.simulated:
            self.send("fake on" if self.use_fake else "fake off")
        self.send("fake_stress on" if self._fake_stress else "fake_stress off")

    def start_recording(self, session_dir: Path, t0: float):
        """Opens eeg.csv and events.csv in session_dir and starts the stream.
        t0 = time.perf_counter() at the start of the session (host_time = seconds since then)."""
        self._t0 = t0
        self._eeg_file = open(session_dir / "eeg.csv", "w", newline="", encoding="utf-8")
        self._eeg_writer = csv.writer(self._eeg_file)
        self._eeg_writer.writerow(["sample_index", "host_time", "ch1_mV", "ch2_mV"])
        self._events_file = open(session_dir / "events.csv", "w", newline="", encoding="utf-8")
        self._events_writer = csv.writer(self._events_file)
        self._events_writer.writerow(["sample_index", "host_time", "event", "details"])
        self._last_device_index = None
        self._waiting_for_first_sample = True
        self.last_data_time = time.perf_counter()  # give the stream STALL_SECONDS to begin
        self._stall_reported = False
        self._reconnect_tries = 0
        self._recording = True
        self.send("start")  # the board starts again at sample_index 0

    # ---------------------------------------------------- Capture mode
    def start_stream(self):
        """Starts the stream WITHOUT recording a session (Capture mode): the
        samples only go to the live plot and to captures."""
        self.last_data_time = time.perf_counter()
        self._stall_reported = False
        self._reconnect_tries = 0
        self._streaming = True
        self.send("start")

    def set_sim_mode(self, mode: str):
        """Simulated board only: 'normal', 'eyes_closed' or 'shorted' (see SIM_MODES)."""
        if self.simulated:
            self.send(f"sim {mode}")

    def set_sim_calibration(self, channel: int, freq_hz: float, input_uvpp: float):
        """Simulated board only (Calibration mode): feed a sine of input_uvpp (µV
        peak-to-peak at the amp input) at freq_hz into channel 0 (CH1) or 1 (CH2).
        With a real board this does nothing: the function generator does it."""
        if self.simulated:
            self.send(f"sim_cal {int(channel)} {float(freq_hz):.6g} {float(input_uvpp):.6g}")

    def capture_rows_so_far(self) -> list:
        """A copy of the samples the running capture has collected so far
        (for a live plot while it records). [] if no capture is running."""
        with self._capture_lock:
            return list(self._capture["rows"]) if self._capture is not None else []

    def begin_capture(self, n_samples: int):
        """Collects the NEXT n_samples samples (both channels) in memory.
        Check capture_progress(), then take_capture() when it is complete."""
        with self._capture_lock:
            self._capture = {"want": int(n_samples), "rows": [], "lost": 0, "restarted": False,
                             "last": None, "t0": time.perf_counter()}

    def capture_progress(self) -> tuple[int, int]:
        """(samples collected so far, samples wanted). (0, 0) if no capture is running."""
        with self._capture_lock:
            if self._capture is None:
                return 0, 0
            return len(self._capture["rows"]), self._capture["want"]

    def take_capture(self) -> dict | None:
        """The finished capture, or None if it isn't complete yet:
        {"rows": [(sample_index, seconds, ch1_mV, ch2_mV), ...], "lost": N, "restarted": bool}"""
        with self._capture_lock:
            cap = self._capture
            if cap is None or len(cap["rows"]) < cap["want"]:
                return None
            self._capture = None
            return {"rows": cap["rows"], "lost": cap["lost"], "restarted": cap["restarted"]}

    def cancel_capture(self):
        with self._capture_lock:
            self._capture = None

    def _add_to_capture(self, device_index: int, now: float, ch1: float, ch2: float):
        with self._capture_lock:
            cap = self._capture
            if cap is None or len(cap["rows"]) >= cap["want"]:
                return
            if cap["last"] is not None:
                if device_index > cap["last"] + 1:
                    cap["lost"] += device_index - cap["last"] - 1  # a gap: samples were lost
                elif device_index <= cap["last"]:
                    cap["restarted"] = True                        # the board started counting again
            cap["last"] = device_index
            cap["rows"].append((device_index, now - cap["t0"], ch1, ch2))

    # ---------------------------------------------------------------- events
    def mark_event(self, event: str, details: str = "", index: int | None = None):
        """Writes one row to events.csv, stamped with the newest sample_index
        received (or 'index' if given). Safe to call from any thread."""
        with self._events_lock:
            if self._events_writer is None:
                return
            if index is None:
                index = self.latest_index
            host_time = time.perf_counter() - self._t0
            self._events_writer.writerow(["" if index is None else index, f"{host_time:.4f}", event, details])
            self._events_file.flush()  # events are rare and precious: save each one right away

    def set_fake_stress(self, on: bool):
        """Fake EEG only: switch the 'stressed' fake signal on or off (and log it)."""
        if self.use_fake:
            self._fake_stress = on
            self.send("fake_stress on" if on else "fake_stress off")
            self.mark_event("fake_stress_on" if on else "fake_stress_off")

    def send(self, command: str):
        with self._write_lock:
            if self._conn is not None:
                try:
                    self._conn.write((command + "\n").encode("ascii"))
                except Exception as exc:  # e.g. the cable was pulled out
                    self.error = f"Could not send to the board: {exc}"

    # ------------------------------------------------------------ shut down
    def stop(self):
        """Stops the stream, finishes the files and closes the port."""
        if self._recording or self._streaming:
            self.send("stop")
            time.sleep(0.2)  # let the last lines arrive
        self.close()

    def close(self):
        self._stop.set()
        if self._thread is not None and self._thread is not threading.current_thread():
            self._thread.join(timeout=2.0)
        self._recording = False
        self._streaming = False
        with self._events_lock:
            for f in (self._eeg_file, self._events_file):
                if f is not None:
                    f.close()
            self._eeg_file = self._events_file = None
            self._eeg_writer = self._events_writer = None
        if self._conn is not None:
            try:
                self._conn.close()
            except Exception:
                pass
            self._conn = None

    # ---------------------------------------------------------------- status
    def recent_samples(self, seconds: float) -> list[tuple[float, float]]:
        data = list(self.recent)  # (a copy: the reader thread keeps adding)
        return data[-int(seconds * self.sample_rate_hz):]

    def is_stalled(self) -> bool:
        return (self._recording or self._streaming) and time.perf_counter() - self.last_data_time > STALL_SECONDS

    def problem(self) -> str:
        """What is wrong with the EEG stream right now, in a few words ("" = nothing).
        The app's status lines show it in red after "EEG PROBLEM: "."""
        stalled = self.is_stalled()
        if not (self.error or stalled):
            return ""
        text = self.error or f"no data for {time.perf_counter() - self.last_data_time:.0f} s"
        if AUTO_RECONNECT and (stalled or self._conn is None):  # (only when a reconnect is coming)
            text += "  ·  reconnecting by itself"
            if self._reconnect_tries:
                text += f" (try {self._reconnect_tries})"
        return text

    # ------------------------------------------------- the background thread
    def _reader_loop(self):
        partial = b""
        while not self._stop.is_set():
            conn = self._conn
            if conn is None:  # the port is closed between two reconnect tries
                self._stop.wait(0.2)
                self._check_for_stall()
                continue
            try:
                chunk = conn.readline()
            except Exception as exc:
                if self._stop.is_set():
                    return  # the app closed the port on purpose
                self.error = f"Lost the connection to the board: {exc}"
                self.mark_event("connection_lost", str(exc))
                if not AUTO_RECONNECT:
                    return
                # Close the broken port; _check_for_stall opens it again (right away,
                # then every RECONNECT_EVERY_S), as soon as Windows has it back
                self._close_port()
                self._stall_reported = True
                self._reconnect_tries = 0
                self._next_reconnect = time.perf_counter()
                partial = b""
                continue
            if not chunk:
                self._check_for_stall()
                continue
            if not chunk.endswith(b"\n"):  # half a line (timeout): keep it for next time
                partial += chunk
                continue
            line = (partial + chunk).decode("ascii", "replace").strip()
            partial = b""
            if not line:
                continue
            if line[0].isdigit():
                self._handle_data(line)
            elif line.startswith("{"):
                try:
                    self.info = json.loads(line)
                    self._info_received.set()
                except json.JSONDecodeError:
                    pass
            else:
                message = line.lstrip("#").strip()
                self.board_messages.append(message)
                if self._recording:
                    self.mark_event("board_message", message)

    def _handle_data(self, line: str):
        parts = line.split(",")
        if len(parts) != 3:
            return
        try:
            device_index, ch1, ch2 = int(parts[0]), float(parts[1]), float(parts[2])
        except ValueError:
            return
        now = time.perf_counter()
        self.samples_received += 1
        self.recent.append((ch1, ch2))
        if self._capture is not None:
            self._add_to_capture(device_index, now, ch1, ch2)
        if not self._recording:
            self.last_data_time = now
            if self._stall_reported:
                self._stall_reported = False
                self._reconnect_tries = 0
                self.error = ""  # data flows again: an old "could not send" no longer matters
            return

        # Right after "start", skip any old lines still on their way from before
        if self._waiting_for_first_sample:
            if device_index > self.sample_rate_hz:
                return
            self._waiting_for_first_sample = False

        if self._last_device_index is not None:
            expected = self._last_device_index + 1
            if device_index > expected:
                # Some sample numbers are missing: those samples were lost
                missing = device_index - expected
                self.dropped_total += missing
                self.mark_event("dropped_samples",
                                f"missing={missing}; first_missing_index={expected + self._offset}",
                                index=device_index + self._offset)
            elif device_index < expected:
                # The numbers started again: the board restarted (or "start" was sent again).
                # Keep sample_index going up, adding the samples that the gap took.
                gap_samples = max(0, round((now - self._last_rx_time) * self.sample_rate_hz) - 1)
                new_offset = self._last_device_index + self._offset + 1 + gap_samples - device_index
                self.restarts += 1
                self.dropped_total += gap_samples
                self.mark_event("stream_restarted",
                                f"board_index_was={self._last_device_index}; board_index_now={device_index}; "
                                f"estimated_missing={gap_samples}", index=device_index + new_offset)
                self._offset = new_offset

        index = device_index + self._offset
        host_time = now - self._t0
        self._eeg_writer.writerow([index, f"{host_time:.4f}", f"{ch1:.2f}", f"{ch2:.2f}"])
        self.samples_written += 1
        self.latest_index = index
        self._last_device_index = device_index
        self._last_rx_time = now
        self.last_data_time = now
        if self._stall_reported:
            self._stall_reported = False
            self._reconnect_tries = 0
            self.error = ""  # data flows again: an old "could not send" no longer matters
            self.mark_event("stream_resumed")
        if now - self._last_flush > FLUSH_EVERY_SECONDS:
            self._eeg_file.flush()
            self._last_flush = now

    def _check_for_stall(self):
        """No data for a while during the recording (or Capture mode): note it once,
        and ask the board to start again (it may have restarted, and then it waits for 'start').
        If that doesn't help, reconnect: reopen the port, then reset the board and reopen it.
        Runs in the reader thread whenever no line arrived (about 5 times a second)."""
        now = time.perf_counter()
        stalled = self.is_stalled()
        if stalled and not self._stall_reported:
            self._stall_reported = True
            self._reconnect_tries = 0
            self._next_reconnect = self.last_data_time + RECONNECT_AFTER_S
            self.mark_event("stream_stalled", f"no data for {STALL_SECONDS:.0f} s")
            self.send("start")
            self._last_start_sent = now
            return
        if stalled and now - self._last_start_sent > STALL_SECONDS:
            # Keep asking: a board that was just reset needs a moment before it listens
            self.send("start")
            self._last_start_sent = now
        port_lost = self._conn is None
        if not AUTO_RECONNECT or not (port_lost or (stalled and self._stall_reported)):
            return
        if now < self._next_reconnect:
            return
        self._reconnect_tries += 1
        # The first try only reopens the port; the later ones also reset the board
        # (if the port is open: a missing port can't be reset)
        reset = RESET_BOARD_ON_RECONNECT and self._reconnect_tries >= 2 and not port_lost
        self._reconnect(reset)
        self._next_reconnect = time.perf_counter() + RECONNECT_EVERY_S

    def _reconnect(self, reset: bool):
        """Closes the port (after resetting the board if reset=True), opens it again
        and asks the board to stream. Waits up to RECONNECT_EVERY_S for the port to come
        back (after a reset or a sleeping laptop, Windows may need a few seconds)."""
        try_number = self._reconnect_tries
        if reset:
            self._reset_board()
        self._close_port()
        deadline = time.perf_counter() + RECONNECT_EVERY_S
        while True:
            # (wait() returns True if the app is closing: then give up at once)
            if self._stop.wait(1.0 if reset else 0.2):
                return
            try:
                conn = self._open_port()
                break
            except Exception as exc:
                if time.perf_counter() > deadline:
                    self.mark_event("reconnect_failed", f"try {try_number}: {exc}")
                    return
        with self._write_lock:
            if self._stop.is_set():  # the app closed while we were opening
                try:
                    conn.close()
                except Exception:
                    pass
                return
            self._conn = conn
        self.reconnects += 1
        self.error = ""
        how = "reset the board and reopened" if reset else "reopened"
        self.mark_event("reconnected", f"try {try_number}: {how} {self.port or 'the simulated board'}")
        self._send_setup()
        if self._recording or self._streaming:
            self.send("start")
            self._last_start_sent = time.perf_counter()

    def _reset_board(self):
        """Restarts the XIAO like its RESET button, through the USB cable: the ESP32-S3's
        built-in USB serial holds the chip in reset while RTS is on and DTR is off
        (the same trick esptool uses after an upload). DTR stays off, so the board
        starts its program normally (not the upload mode). Stage 7 then waits for "start"."""
        with self._write_lock:
            conn = self._conn
            if conn is None or self.simulated:
                return  # (a simulated board is "reset" by opening a new one)
            try:
                conn.dtr = False
                conn.rts = True   # reset on (Windows passes DTR on only when RTS is set)
                time.sleep(0.2)
                conn.rts = False  # reset off: the board starts again
            except Exception:
                pass  # the port is already gone: reopening is all we can do
        self.mark_event("board_reset", "through the USB port (RTS)")

    def _close_port(self):
        """Closes the port and forgets it (send() does nothing until it is reopened)."""
        with self._write_lock:
            conn, self._conn = self._conn, None
        if conn is not None:
            try:
                conn.close()
            except Exception:
                pass
