"""
loading.py - reads the session folders saved by the stress-task app.

Each session folder (for example data/P01_2026-11-13_14-03-22/) holds:
    eeg.csv     sample_index, host_time, ch1_mV, ch2_mV   (250 rows per second)
    events.csv  sample_index, host_time, event, details   (baseline_start, block_start, rating, ...)
    meta.json   participant ID, amp gain, divider ratio, ratings, ...

This file turns one folder into a Session object with:
    * the two channels as numpy arrays, one entry per sample_index
      (a lost sample becomes NaN, so we can tell where the holes are)
    * the conversion factor from ADC millivolts to microvolts at the electrodes
    * the baseline period and every task block (start, end, condition, rating)
"""

from __future__ import annotations

import csv
import json
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

from . import settings as S


@dataclass
class Block:
    kind: str            # "baseline" or "task"
    condition: str       # "baseline", "easy" or "hard"
    block: int           # block number within its condition (0 for the baseline)
    start: int           # first sample (position in the arrays, not sample_index)
    end: int             # one past the last sample
    rating: int | None = None  # the participant's stress rating for this block (1 - 10)


@dataclass
class Session:
    folder: Path
    participant: str
    meta: dict
    mv: np.ndarray            # shape (2, n_samples): Fp1, Fp2 in ADC millivolts (NaN = lost sample)
    first_index: int          # sample_index of mv[:, 0]
    uv_per_mv: float          # multiply ADC mV by this to get µV at the electrodes
    blocks: list[Block] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)

    @property
    def name(self) -> str:
        return self.folder.name


def parse_details(text: str) -> dict[str, str]:
    """'condition=easy; block=2' -> {'condition': 'easy', 'block': '2'}"""
    out = {}
    for part in (text or "").split(";"):
        if "=" in part:
            key, value = part.split("=", 1)
            out[key.strip()] = value.strip()
    return out


def microvolts_per_millivolt(meta: dict) -> float:
    """µV at the electrodes for 1 mV at the ADC pin.
    The amp multiplies the electrode voltage by amp_gain, then the voltage
    divider shrinks it by divider_ratio, so:
        electrode µV = ADC mV x 1000 / (amp_gain x divider_ratio)"""
    gain, ratio = meta.get("amp_gain"), meta.get("divider_ratio")
    if not gain or not ratio:
        raise ValueError("meta.json has no amp_gain / divider_ratio (was the board's info line received?)")
    return 1000.0 / (float(gain) * float(ratio))


def read_eeg(path: Path) -> tuple[np.ndarray, int]:
    """Reads eeg.csv into a (2, n) array covering every sample_index from the
    first to the last one. Missing sample_index values become NaN."""
    table = np.loadtxt(path, delimiter=",", skiprows=1, usecols=(0, 2, 3), ndmin=2)
    if len(table) == 0:
        raise ValueError("eeg.csv is empty")
    index = table[:, 0].astype(np.int64)
    first = int(index.min())
    mv = np.full((2, int(index.max()) - first + 1), np.nan)
    mv[0, index - first] = table[:, 1]
    mv[1, index - first] = table[:, 2]
    return mv, first


def read_events(path: Path) -> list[dict]:
    with open(path, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    for row in rows:
        row["index"] = int(row["sample_index"]) if row.get("sample_index") else None
        row["info"] = parse_details(row.get("details", ""))
    return rows


def find_blocks(events: list[dict], first_index: int, n_samples: int, notes: list[str]) -> list[Block]:
    """Finds the baseline period and every task block from the start/end events."""
    blocks: list[Block] = []
    open_baseline = None
    open_blocks: dict[tuple[str, int], int] = {}
    ratings: dict[tuple[str, int], int] = {}
    for ev in events:
        name, idx, info = ev["event"], ev["index"], ev["info"]
        if idx is None:
            continue
        pos = idx - first_index
        if name == "baseline_start":
            open_baseline = pos
        elif name == "baseline_end" and open_baseline is not None:
            blocks.append(Block("baseline", "baseline", 0, open_baseline, min(pos, n_samples)))
            open_baseline = None
        elif name == "block_start":
            open_blocks[(info.get("condition", "?"), int(info.get("block", 0)))] = pos
        elif name == "block_end":
            key = (info.get("condition", "?"), int(info.get("block", 0)))
            if key in open_blocks:
                blocks.append(Block("task", key[0], key[1], open_blocks.pop(key), min(pos, n_samples)))
        elif name == "rating":
            try:
                ratings[(info.get("condition", "?"), int(info.get("block", 0)))] = int(info["value"])
            except (KeyError, ValueError):
                pass
    if open_baseline is not None:
        notes.append("baseline never finished (no baseline_end): baseline skipped")
    for key in open_blocks:
        notes.append(f"{key[0]} block {key[1]} never finished (no block_end): skipped")
    for b in blocks:
        if b.kind == "task":
            b.rating = ratings.get((b.condition, b.block))
    return blocks


def load_session(folder: Path) -> Session:
    meta = json.loads((folder / "meta.json").read_text(encoding="utf-8"))
    mv, first = read_eeg(folder / "eeg.csv")
    events = read_events(folder / "events.csv")
    notes: list[str] = []
    rate = meta.get("sample_rate_hz")
    if rate and int(rate) != S.SAMPLE_RATE_HZ:
        raise ValueError(f"recorded at {rate} samples/s, the analysis expects {S.SAMPLE_RATE_HZ}")
    total_gain = meta.get("total_gain")
    uv_per_mv = microvolts_per_millivolt(meta)
    if total_gain and abs(1000.0 / uv_per_mv - float(total_gain)) > 0.01 * float(total_gain):
        notes.append(f"total_gain {total_gain} does not equal amp_gain x divider_ratio - using amp_gain x divider_ratio")
    missing = int(np.sum(np.isnan(mv[0])))
    if missing:
        notes.append(f"{missing} lost samples in eeg.csv (sections that contain them are rejected)")
    blocks = find_blocks(events, first, mv.shape[1], notes)
    participant = str(meta.get("participant_id") or folder.name.split("_")[0])
    return Session(folder, participant, meta, mv, first, uv_per_mv, blocks, notes)


def find_sessions(data_folder: Path, include_quick: bool = False, include_fake: bool = False,
                  log=print) -> list[Session]:
    """Loads every session folder inside data_folder, skipping (with a message):
    quick tests and fake/simulated EEG (unless asked), and folders that can't be read."""
    sessions = []
    folders = sorted(p for p in data_folder.iterdir() if p.is_dir() and (p / "meta.json").exists())
    if not folders:
        log(f"No session folders (with a meta.json) found in {data_folder}")
    for folder in folders:
        try:
            meta = json.loads((folder / "meta.json").read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            log(f"  skip {folder.name}: can't read meta.json ({exc})")
            continue
        if meta.get("quick_test") and not include_quick:
            log(f"  skip {folder.name}: quick test (add --include-quick to use it)")
            continue
        if meta.get("eeg_source") in S.FAKE_EEG_SOURCES and not include_fake:
            log(f"  skip {folder.name}: eeg_source={meta.get('eeg_source')} (add --include-fake to use it)")
            continue
        try:
            session = load_session(folder)
        except (OSError, ValueError, KeyError) as exc:
            log(f"  skip {folder.name}: {exc}")
            continue
        sessions.append(session)
    return sessions
