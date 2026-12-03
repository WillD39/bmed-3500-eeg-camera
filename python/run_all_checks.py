"""
run_all_checks.py - runs every software check of the project and prints one
PASS/FAIL line per check. No board needed.

Run it from the project folder, with the virtual environment active:
    python python/run_all_checks.py              all Python checks (about 5 minutes)
    python python/run_all_checks.py --no-gui     skip the 4 checks that open (hidden) windows
    python python/run_all_checks.py --firmware   ALSO build all four firmware programs (+ ~3 minutes)
    python python/run_all_checks.py --verbose    show every check's full output

The checks (each is a normal script you can also run by itself):
  analysis self_check       the analysis math vs. scipy, and the exported model files agree
  check_firmware            Stage 8's live detector simulated with the board's fake signal
                            (+ Stage 8's real C++ code, if a C++ compiler is installed)
  capture_self_check        Capture mode's numbers on known signals + the simulated board
  calibration_self_check    Calibration mode's sine fit, the full simulated sweep (gains, cutoffs),
                            clipping, Save gains, which gain the app uses
  test_link_backend         arithmetic, fake EEG, recording, lost samples, board restart, stall,
                            automatic reconnect
  test_session_flow         a whole study session with a robot participant (hidden window)
  test_session_flow --abort the same, stopped halfway with Esc
  test_capture_mode         Capture mode: 5 captures, table, Compare, a 3-capture run, a stopped
                            run, files (hidden window)
  test_calibration_mode     Calibration mode: 5 measurements, clipping, frequency response,
                            Save gains, files (hidden window)
  firmware: <env>           (with --firmware) PlatformIO builds env:camera, env:eeg_test,
                            env:stream and env:live_stress
Nothing here writes to data/, data_captures/ or calibration.json (only
temporary folders), and nothing re-exports the model.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

PYTHON_FOLDER = Path(__file__).resolve().parent
PROJECT_FOLDER = PYTHON_FOLDER.parent
TESTS = PYTHON_FOLDER / "tests"
FIRMWARE_ENVIRONMENTS = ["camera", "eeg_test", "stream", "live_stress"]

# (name, command, folder to run it in, opens a window?)
CHECKS = [
    ("analysis self_check", [sys.executable, "-m", "analysis.self_check"], PYTHON_FOLDER, False),
    ("check_firmware", [sys.executable, "-m", "analysis.check_firmware"], PYTHON_FOLDER, False),
    ("capture_self_check", [sys.executable, str(TESTS / "capture_self_check.py")], PROJECT_FOLDER, False),
    ("calibration_self_check", [sys.executable, str(TESTS / "calibration_self_check.py")], PROJECT_FOLDER, False),
    ("test_link_backend", [sys.executable, str(TESTS / "test_link_backend.py")], PROJECT_FOLDER, False),
    ("test_session_flow", [sys.executable, str(TESTS / "test_session_flow.py")], PROJECT_FOLDER, True),
    ("test_session_flow --abort", [sys.executable, str(TESTS / "test_session_flow.py"), "--abort"], PROJECT_FOLDER, True),
    ("test_capture_mode", [sys.executable, str(TESTS / "test_capture_mode.py")], PROJECT_FOLDER, True),
    ("test_calibration_mode", [sys.executable, str(TESTS / "test_calibration_mode.py")], PROJECT_FOLDER, True),
]


def find_platformio() -> str | None:
    """The PlatformIO command: on the PATH, or the copy the VS Code extension installs."""
    for name in ("pio", "platformio"):
        path = shutil.which(name)
        if path:
            return path
    home = Path.home() / ".platformio" / "penv"
    for candidate in (home / "Scripts" / "platformio.exe", home / "bin" / "platformio"):
        if candidate.exists():
            return str(candidate)
    return None


def summary_line(output: str) -> str:
    """The most useful last line of a check's output (its verdict)."""
    for line in reversed(output.splitlines()):
        text = line.strip()
        if any(word in text for word in ("ALL PASSED", "FAILED", "SUCCESS", "FAILED", "SKIP")):
            return text
    lines = [line.strip() for line in output.splitlines() if line.strip()]
    return lines[-1] if lines else ""


def main() -> int:
    no_gui = "--no-gui" in sys.argv
    verbose = "--verbose" in sys.argv
    checks = [c for c in CHECKS if not (no_gui and c[3])]
    if "--firmware" in sys.argv:
        pio = find_platformio()
        if pio is None:
            print("FAIL  firmware: PlatformIO not found (install the PlatformIO extension in VS Code)")
            return 1
        for env in FIRMWARE_ENVIRONMENTS:
            checks.append((f"firmware: {env}", [pio, "run", "-e", env], PROJECT_FOLDER, False))

    print(f"Running {len(checks)} checks (no board needed)...\n")
    results = []
    for name, command, folder, _ in checks:
        start = time.perf_counter()
        run = subprocess.run(command, cwd=folder, capture_output=True, text=True, encoding="utf-8",
                             errors="replace", env={**os.environ, "PYTHONIOENCODING": "utf-8"})
        seconds = time.perf_counter() - start
        output = run.stdout + run.stderr
        passed = run.returncode == 0
        results.append(passed)
        print(f"{'PASS' if passed else 'FAIL'}  {name:<28} {seconds:5.0f} s   {summary_line(output)}")
        if verbose or not passed:
            shown = output.splitlines() if verbose else output.splitlines()[-25:]
            print("      " + "\n      ".join(shown) + "\n")
        if name == "check_firmware" and "SKIP" in output:
            print("      (Part B, Stage 8's C++ on the laptop, was skipped: no C++ compiler. "
                  "One-time fix: pip install ziglang)")

    print()
    if all(results):
        print(f"ALL {len(results)} CHECKS PASSED")
        return 0
    print(f"{results.count(False)} OF {len(results)} CHECKS FAILED (their last output is shown above)")
    return 1


if __name__ == "__main__":
    sys.exit(main())
