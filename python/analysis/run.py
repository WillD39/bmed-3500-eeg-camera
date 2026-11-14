"""
run.py - the whole stress analysis in one command.

Run it from the python/ folder:
    python -m analysis.run --data data_synthetic          (fake data, for testing)
    python -m analysis.run --data data                    (the real recordings)
    python -m analysis.run --data data --labels rating    (use the participants' ratings as labels)

Options:
    --labels condition|rating  how to decide "higher stress" (default: condition, easy = 0 / hard = 1)
    --out FOLDER               where to save the report and plots (default: analysis_results/<data>_<labels>)
    --no-export                don't overwrite include/stress_model.h, the test vector and models/stress_model.json
    --testvector-data FOLDER   take the test-vector section from this data instead (e.g. data_synthetic,
                               so no real EEG ends up in include/stress_model_testvector.h)
    --include-quick            also use "quick test" sessions (normally skipped: too short)
    --include-fake             also use sessions recorded with the simulated / fake-on-board EEG

What it does (each step is explained in the file it lives in):
    loading.py           read every session; ADC mV -> µV at the electrodes
    signal_processing.py filters, quality checks, Welch spectrum, band powers
    sections.py          4-s sections, rejection report, baseline normalization
    model.py             labels, leave-one-participant-out test, metrics, plots
    export.py            include/stress_model.h, models/stress_model.json, the test vector
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from pathlib import Path

import numpy as np

from . import settings as S
from .export import model_version, pick_test_section, write_model, write_testvector
from .loading import find_sessions
from .model import (assign_labels, leave_one_participant_out, metrics, plot_confusion, plot_features,
                    plot_roc, rating_medians, train_final_model)
from .sections import build_sections, rejection_table
from .signal_processing import QUALITY_NAMES


class Report:
    """Prints lines AND keeps them, so the same text can be saved to report.txt."""

    def __init__(self):
        self.lines: list[str] = []

    def __call__(self, text: str = ""):
        print(text)
        self.lines.append(text)

    def heading(self, text: str):
        self("")
        self(text)
        self("-" * len(text))

    def table(self, rows: list[dict], columns: list[tuple[str, str]]):
        """columns: (key, header). Numbers between 0 and 1 are shown as percentages
        only if the key is a rate; everything else as-is."""
        def show(v):
            if v is None:
                return "-"
            if isinstance(v, float):
                return "n/a" if math.isnan(v) else f"{v:.2f}"
            return str(v)
        cells = [[show(r.get(k)) for k, _ in columns] for r in rows]
        widths = [max(len(h), *(len(c[i]) for c in cells)) if cells else len(h)
                  for i, (_, h) in enumerate(columns)]
        self("  " + "  ".join(h.rjust(w) for (_, h), w in zip(columns, widths)))
        for c in cells:
            self("  " + "  ".join(v.rjust(w) for v, w in zip(c, widths)))


def resolve_folder(text: str) -> Path:
    """Finds a data folder given as typed: relative to where you are, or to the project folder."""
    for candidate in (Path(text), S.REPO_ROOT / text):
        if candidate.is_dir():
            return candidate.resolve()
    raise SystemExit(f"Data folder not found: {text}\n"
                     f"(looked in {Path(text).resolve()} and {S.REPO_ROOT / text})")


def save_sections_csv(path: Path, all_sessions):
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["session", "participant", "kind", "condition", "block", "rating", "section", "start_index",
                    "quality", "reasons", "rms_fp1_uv", "rms_fp2_uv", "ptp_fp1_uv", "ptp_fp2_uv",
                    "hum60_fp1_uv", "hum60_fp2_uv",
                    *[f"rel_{n}" for n in S.FEATURE_NAMES], *[f"feat_{n}" for n in S.FEATURE_NAMES],
                    "label", "cv_probability"])
        for ss in all_sessions:
            for s in ss.sections:
                norm = s.normalized if s.normalized is not None else [None] * len(S.FEATURE_NAMES)
                w.writerow([s.session, s.participant, s.kind, s.condition, s.block, s.rating, s.number,
                            s.start_index, s.quality, s.reasons, *s.rms_uv, *s.peak_to_peak_uv, *s.line_noise_uv,
                            *[f"{v:.6f}" for v in s.relative],
                            *["" if v is None else f"{v:.6f}" for v in norm],
                            "" if s.label is None else s.label,
                            "" if s.probability is None else f"{s.probability:.6f}"])


def main(argv=None):
    parser = argparse.ArgumentParser(prog="python -m analysis.run", description="Train and test the EEG stress model.")
    parser.add_argument("--data", default="data", help="folder with session folders (default: data)")
    parser.add_argument("--labels", choices=S.LABEL_RULES, default="condition")
    parser.add_argument("--out", default=None)
    parser.add_argument("--no-export", action="store_true")
    parser.add_argument("--testvector-data", default=None)
    parser.add_argument("--include-quick", action="store_true")
    parser.add_argument("--include-fake", action="store_true")
    args = parser.parse_args(argv)

    report = Report()
    data_folder = resolve_folder(args.data)
    out = Path(args.out) if args.out else S.RESULTS_FOLDER / f"{data_folder.name}_{args.labels}"
    out.mkdir(parents=True, exist_ok=True)

    # ------------------------------------------------------------------ 1. load
    report.heading(f"1. Loading sessions from {data_folder}")
    sessions = find_sessions(data_folder, args.include_quick, args.include_fake, log=report)
    if not sessions:
        raise SystemExit("No usable sessions - nothing to analyse.")
    for s in sessions:
        task_blocks = [b for b in s.blocks if b.kind == "task"]
        report(f"  {s.name}: participant {s.participant}, {s.mv.shape[1] / S.SAMPLE_RATE_HZ:.0f} s of EEG, "
               f"{len(task_blocks)} task blocks, 1 uV = {1 / s.uv_per_mv:.3f} mV at the ADC "
               f"(gain {s.meta.get('amp_gain')} x divider {s.meta.get('divider_ratio'):.3f})")
        for note in s.notes:
            report(f"      note: {note}")

    # -------------------------------------------------- 2-7. sections + quality
    report.heading("2-7. Filtering, 4-s sections, rejecting bad sections, baseline normalization")
    report(f"  filters: band-pass {S.BANDPASS_LOW_HZ:g}-{S.BANDPASS_HIGH_HZ:g} Hz (Butterworth, order "
           f"{S.BANDPASS_ORDER} per edge) + {S.NOTCH_HZ:g} Hz notch (Q {S.NOTCH_Q:g})")
    report(f"  rejection: clipping <= {S.CLIP_LOW_MV:g} or >= {S.CLIP_HIGH_MV:g} mV raw, flat RMS < "
           f"{S.FLAT_RMS_MIN_UV:g} uV, peak-to-peak > {S.PEAK_TO_PEAK_MAX_UV:g} uV, "
           f"60 Hz > {S.LINE_NOISE_MAX_UV:g} uV, missing samples")
    all_sessions = build_sections(sessions, log=report)
    used = [ss for ss in all_sessions if ss.used]
    if not used:
        raise SystemExit("No session has enough good baseline sections.")
    report("")
    report("  Sections per participant (a section with two problems counts under both reasons):")
    report.table(rejection_table(all_sessions),
                 [("participant", "participant"), ("sections", "sections"), ("accepted", "accepted"),
                  ("rejected", "rejected"), ("baseline_accepted", "baseline ok"),
                  *[(name, name) for name in QUALITY_NAMES.values()]])

    # ---------------------------------------------------------------- 8. labels
    all_sections = [s for ss in used for s in ss.sections]
    labelled = assign_labels(all_sections, args.labels)
    report.heading(f"8. Labels: rule = {args.labels}")
    if args.labels == "condition":
        report("  easy blocks = 0 (lower stress), hard blocks = 1 (higher stress)")
    else:
        report("  a block rated ABOVE the participant's median block rating = 1, otherwise 0")
        for p, m in sorted(rating_medians(all_sections).items()):
            report(f"    {p}: median rating {m:g}")
    participants = sorted({s.participant for s in labelled})
    for p in participants:
        mine = [s for s in labelled if s.participant == p]
        report(f"  {p}: {sum(s.label == 0 for s in mine)} sections labelled 0, "
               f"{sum(s.label == 1 for s in mine)} labelled 1")
    if len({s.label for s in labelled}) < 2:
        raise SystemExit("All sections have the same label - can't train a model.")

    # ------------------------------------------------------ 9. cross-validation
    report.heading("9. Leave-one-participant-out test (the model never sees the person it is tested on)")
    cv_result = {"accuracy": float("nan"), "auc": float("nan")}
    tested = []
    if len(participants) < 2:
        report("  Only 1 participant: can't test on an unseen person. Record more participants!")
    else:
        folds = leave_one_participant_out(labelled, log=report)
        tested = [s for s in labelled if s.probability is not None]
        rows = []
        for p in participants:
            mine = [s for s in tested if s.participant == p]
            if not mine:
                continue
            m = metrics(np.array([s.label for s in mine]), np.array([s.probability for s in mine]))
            rows.append({"participant": p, **m})
        overall = metrics(np.array([s.label for s in tested]), np.array([s.probability for s in tested]))
        mean_row = {"participant": "MEAN", **{k: float(np.nanmean([r[k] for r in rows]))
                                               for k in ("accuracy", "sensitivity", "specificity", "auc")}}
        rows.append(mean_row)
        rows.append({"participant": "ALL", **overall})
        report(f"  threshold {S.DECISION_THRESHOLD:g}: probability >= threshold -> 'higher stress'")
        report("  sensitivity = higher-stress sections caught; specificity = lower-stress sections left alone")
        report.table(rows, [("participant", "participant"), ("sections", "sections"), ("correct", "correct"),
                            ("accuracy", "accuracy"), ("sensitivity", "sensitivity"),
                            ("specificity", "specificity"), ("false_alarms", "false alarms"),
                            ("missed", "missed"), ("auc", "AUC")])
        tn, fp = overall["confusion"][0]
        fn, tp = overall["confusion"][1]
        report("")
        report("  Confusion matrix (all participants):")
        report("                      predicted 0   predicted 1")
        report(f"    true 0 (lower)     {tn:>9}   {fp:>9}   <- {fp} false alarms")
        report(f"    true 1 (higher)    {fn:>9}   {tp:>9}   <- {fn} missed")
        cv_result = {"accuracy": overall["accuracy"], "auc": overall["auc"],
                     "sensitivity": overall["sensitivity"], "specificity": overall["specificity"],
                     "mean_participant_accuracy": mean_row["accuracy"]}
        plot_roc(tested, out / "roc_curve.png", f"ROC, leave-one-participant-out ({args.labels} labels)")
        plot_confusion(overall["confusion"], out / "confusion_matrix.png",
                       f"Confusion matrix ({args.labels} labels)")
        with open(out / "per_participant.csv", "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            keys = ["participant", "sections", "correct", "accuracy", "sensitivity", "specificity",
                    "false_alarms", "missed", "auc"]
            w.writerow(keys)
            for r in rows:
                w.writerow([r.get(k, "") for k in keys])
        fold_coefficients = folds["fold_coefficients"]
    plot_features(all_sections, out / "features.png", args.labels)

    # ---------------------------------------------------------- 10. final model
    final_model = train_final_model(labelled)
    report.heading(f"10. Final model (trained on all {len(participants)} participants, {len(labelled)} sections)")
    report("  coefficient > 0: a higher value of that feature -> more likely 'higher stress'")
    report("  (coefficients are per standard deviation of the feature, so they can be compared)")
    coefficients = final_model[-1].coef_[0]
    for k, name in enumerate(S.FEATURE_NAMES):
        line = f"    {name:<10} {coefficients[k]:+.3f}"
        if tested:
            line += (f"   (left-out tests: {np.mean(fold_coefficients[:, k]):+.3f} "
                     f"+/- {np.std(fold_coefficients[:, k]):.3f})")
        report(line)
    report(f"    intercept  {final_model[-1].intercept_[0]:+.3f}")

    info = {"model_version": model_version(), "data_name": data_folder.name, "label_rule": args.labels,
            "participants": len(participants), "sections": len(labelled), "cv": cv_result}
    run_info = {**info, "data_folder": str(data_folder), "results_folder": str(out),
                "include_quick": args.include_quick, "include_fake": args.include_fake}

    # --------------------------------------------------------------- 11. export
    if args.no_export:
        report.heading("11. Export skipped (--no-export)")
    else:
        report.heading("11. Export for the ESP32")
        model = write_model(final_model, info)
        report(f"  wrote {S.MODEL_HEADER.relative_to(S.REPO_ROOT)} and {S.MODEL_JSON.relative_to(S.REPO_ROOT)}")
        tv_sessions = used
        tv_name = data_folder.name
        if args.testvector_data:
            tv_folder = resolve_folder(args.testvector_data)
            tv_name = tv_folder.name
            tv_sessions = [ss for ss in build_sections(find_sessions(tv_folder, args.include_quick,
                                                                     args.include_fake, log=report),
                                                       log=report) if ss.used]
        candidates = [s for ss in tv_sessions for s in ss.sections]
        section = pick_test_section(candidates, final_model)
        if section is None:
            report("  WARNING: no clean task section found for the test vector - not written")
        else:
            ss = next(x for x in tv_sessions if x.session.name == section.session)
            tv = write_testvector(section, ss.session, ss.baseline_medians, model, tv_name)
            run_info["testvector"] = tv
            report(f"  wrote {S.TESTVECTOR_HEADER.relative_to(S.REPO_ROOT)} from {tv['source']}")
            report(f"    expected features: {', '.join(f'{v:+.4f}' for v in tv['features'])}")
            report(f"    expected probability: {tv['probability']:.4f}")
            if ss.session.meta.get("eeg_source") == "real":
                report("  NOTE: the test vector holds 4 s of REAL EEG. Check your ethics approval allows")
                report("        committing it, or rerun with --testvector-data data_synthetic.")

    # ----------------------------------------------------------------- save
    save_sections_csv(out / "sections.csv", all_sessions)
    (out / "run_info.json").write_text(json.dumps(run_info, indent=2, default=float) + "\n", encoding="utf-8")
    report.heading("Saved")
    report(f"  {out}")
    report("    report.txt, sections.csv (every section), per_participant.csv, run_info.json,")
    report("    roc_curve.png, confusion_matrix.png, features.png")
    (out / "report.txt").write_text("\n".join(report.lines) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
