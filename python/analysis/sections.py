"""
sections.py - steps 3, 4 and 7: cut sessions into 4-s sections, reject bad
ones, and compare every section with the person's own baseline.

    * The baseline (60 s) and every task block (30 s) are cut into
      non-overlapping 4-s sections, starting at the block's first sample.
      Fp1 and Fp2 are always cut at the same samples. Leftover time at the end
      of a block (e.g. the last 2 s of a 30-s block) is not used.
    * Each section goes through signal_processing.process_section(), which
      gives its quality flags and its 6 relative band powers.
    * Baseline normalization: for each session, the median of every feature
      over the GOOD baseline sections is that person's "normal". Every section
      then gets  log(feature / baseline median).
      (A participant normally has one session. If someone has two, each session
      uses its own baseline - the electrodes were put on again, and the ESP32
      also records a fresh baseline every time it starts.)
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from . import settings as S
from .loading import Session
from .signal_processing import QUALITY_NAMES, describe_quality, normalize, process_section


@dataclass
class Section:
    session: str
    participant: str
    kind: str              # "baseline" or "task"
    condition: str         # "baseline", "easy" or "hard"
    block: int
    rating: int | None
    number: int            # 1st, 2nd, ... section of its block
    start: int             # position of the first sample in the session arrays
    start_index: int       # sample_index of the first sample (as in eeg.csv)
    quality: int           # 0 = good
    reasons: str           # the quality flags in words
    rms_uv: tuple          # per channel
    peak_to_peak_uv: tuple
    line_noise_uv: tuple
    relative: np.ndarray   # 6 relative band powers
    normalized: np.ndarray | None = None  # 6 features after baseline normalization
    label: int | None = None              # 0 = lower stress, 1 = higher stress (set by model.py)
    probability: float | None = None      # model output in cross-validation (set by model.py)

    @property
    def good(self) -> bool:
        return self.quality == 0


def cut_session(session: Session) -> list[Section]:
    """All 4-s sections of one session's baseline and task blocks, with quality and features."""
    out = []
    for block in session.blocks:
        count = (block.end - block.start) // S.SECTION_SAMPLES
        for i in range(count):
            start = block.start + i * S.SECTION_SAMPLES
            raw = session.mv[:, start:start + S.SECTION_SAMPLES]
            result = process_section(raw, session.uv_per_mv)
            out.append(Section(
                session=session.name, participant=session.participant, kind=block.kind,
                condition=block.condition, block=block.block, rating=block.rating, number=i + 1,
                start=start, start_index=start + session.first_index, quality=result.quality,
                reasons=describe_quality(result.quality),
                rms_uv=tuple(round(c.rms_uv, 3) for c in result.channels),
                peak_to_peak_uv=tuple(round(c.peak_to_peak_uv, 3) for c in result.channels),
                line_noise_uv=tuple(round(c.line_noise_uv, 3) for c in result.channels),
                relative=result.relative_features,
            ))
    return out


@dataclass
class SessionSections:
    session: Session
    sections: list[Section]
    baseline_medians: np.ndarray | None  # None = not enough good baseline sections
    used: bool


def build_sections(sessions: list[Session], log=print) -> list[SessionSections]:
    """Cuts, checks and normalizes every session."""
    out = []
    for session in sessions:
        sections = cut_session(session)
        good_baseline = [s for s in sections if s.kind == "baseline" and s.good]
        medians = None
        if len(good_baseline) >= S.MIN_BASELINE_SECTIONS:
            medians = np.median(np.array([s.relative for s in good_baseline]), axis=0)
            for s in sections:
                if s.good:
                    s.normalized = normalize(s.relative, medians)
        else:
            log(f"  {session.name}: only {len(good_baseline)} good baseline sections "
                f"(need {S.MIN_BASELINE_SECTIONS}) - session NOT used")
        out.append(SessionSections(session, sections, medians, medians is not None))
    return out


def rejection_table(all_sessions: list[SessionSections]) -> list[dict]:
    """How many sections each participant had, how many were rejected, and why.
    (A section with two problems is counted under both reasons.)"""
    rows = {}
    for ss in all_sessions:
        row = rows.setdefault(ss.session.participant, {"participant": ss.session.participant,
                                                       "sections": 0, "accepted": 0, "rejected": 0,
                                                       "baseline_accepted": 0, "baseline_total": 0,
                                                       **{name: 0 for name in QUALITY_NAMES.values()}})
        for s in ss.sections:
            row["sections"] += 1
            if s.kind == "baseline":
                row["baseline_total"] += 1
                row["baseline_accepted"] += s.good
            if s.good:
                row["accepted"] += 1
            else:
                row["rejected"] += 1
                for bit, name in QUALITY_NAMES.items():
                    if s.quality & bit:
                        row[name] += 1
    return list(rows.values())
