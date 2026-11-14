"""
model.py - steps 8 and 9: labels, the logistic regression model, and an
honest test of how well it works on people it has never seen.

LABELS (which sections count as "higher stress" = 1):
    condition (default): easy blocks = 0, hard blocks = 1
    rating:              a block rated ABOVE that participant's median rating = 1,
                         otherwise 0 (so each person is compared with themselves)

MODEL: StandardScaler (make every feature average 0, spread 1) followed by
logistic regression (a weighted sum of the 6 features, squashed into a
probability between 0 and 1).

TEST: leave-one-participant-out cross-validation. For each participant:
    1. train the scaler AND the model on everybody else's task sections,
    2. predict the left-out participant's task sections.
The left-out person only contributes their own baseline (to normalize their
own features) - nothing about them is used for training. This tells us how
the model would do on a NEW person, which is what the ESP32 will face.
"""

from __future__ import annotations

import numpy as np

from . import settings as S
from .sections import Section

# Chart colors (reference data-viz palette, light mode)
COLOR_LOW = "#2a78d6"       # lower stress / easy
COLOR_HIGH = "#eb6834"      # higher stress / hard
COLOR_BASELINE = "#8a8984"  # baseline
INK = "#0b0b0b"
INK_SECONDARY = "#52514e"
GRID = "#e4e3df"
SURFACE = "#fcfcfb"


# =============================================================================
#                                  LABELS
# =============================================================================
def assign_labels(sections: list[Section], rule: str) -> list[Section]:
    """Sets section.label (0 or 1) on every usable task section and returns them.
    Sections without a label (no rating, rejected, not normalized) are left out."""
    if rule not in S.LABEL_RULES:
        raise ValueError(f"label rule must be one of {S.LABEL_RULES}")
    usable = [s for s in sections if s.kind == "task" and s.good and s.normalized is not None]
    if rule == "condition":
        for s in usable:
            s.label = 1 if s.condition == "hard" else 0
        return usable
    # rating rule: compare each block's rating with that participant's median block rating
    out = []
    by_participant: dict[str, dict] = {}
    for s in usable:
        if s.rating is not None:
            by_participant.setdefault(s.participant, {})[(s.session, s.condition, s.block)] = s.rating
    medians = {p: float(np.median(list(r.values()))) for p, r in by_participant.items()}
    for s in usable:
        if s.rating is None:
            continue
        s.label = 1 if s.rating > medians[s.participant] else 0
        out.append(s)
    return out


def rating_medians(sections: list[Section]) -> dict[str, float]:
    blocks = {}
    for s in sections:
        if s.kind == "task" and s.rating is not None:
            blocks[(s.participant, s.session, s.condition, s.block)] = s.rating
    per = {}
    for (p, *_), r in blocks.items():
        per.setdefault(p, []).append(r)
    return {p: float(np.median(v)) for p, v in per.items()}


# =============================================================================
#                                  MODEL
# =============================================================================
def make_model():
    from sklearn.linear_model import LogisticRegression
    from sklearn.pipeline import make_pipeline
    from sklearn.preprocessing import StandardScaler
    return make_pipeline(StandardScaler(),
                         LogisticRegression(C=S.LOGISTIC_C, class_weight=S.CLASS_WEIGHT, max_iter=1000))


def feature_matrix(sections: list[Section]) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    X = np.array([s.normalized for s in sections])
    y = np.array([s.label for s in sections])
    groups = np.array([s.participant for s in sections])
    return X, y, groups


def leave_one_participant_out(sections: list[Section], log=print) -> dict:
    """Runs the cross-validation. Sets section.probability for every tested section.
    Returns the fold models' coefficients (to show how stable the model is)."""
    X, y, groups = feature_matrix(sections)
    fold_coefficients = []
    skipped = []
    for participant in sorted(set(groups)):
        test = groups == participant
        train = ~test
        if len(set(y[train])) < 2:
            skipped.append(participant)
            continue
        model = make_model()
        model.fit(X[train], y[train])            # scaler + model see ONLY the other participants
        probabilities = model.predict_proba(X[test])[:, 1]
        for s, p in zip(np.array(sections, dtype=object)[test], probabilities):
            s.probability = float(p)
        fold_coefficients.append(model[-1].coef_[0])
    if skipped:
        log(f"  could not test {', '.join(skipped)}: the others don't have both labels")
    return {"fold_coefficients": np.array(fold_coefficients), "skipped": skipped}


def metrics(labels: np.ndarray, probabilities: np.ndarray, threshold: float = S.DECISION_THRESHOLD) -> dict:
    """Counts and rates for one group of sections. 1 = higher stress."""
    labels = np.asarray(labels).astype(int)
    predicted = (np.asarray(probabilities) >= threshold).astype(int)
    tp = int(np.sum((predicted == 1) & (labels == 1)))
    tn = int(np.sum((predicted == 0) & (labels == 0)))
    fp = int(np.sum((predicted == 1) & (labels == 0)))   # false alarms
    fn = int(np.sum((predicted == 0) & (labels == 1)))   # missed higher-stress sections
    n = len(labels)
    out = {
        "sections": n,
        "correct": tp + tn,
        "accuracy": (tp + tn) / n if n else float("nan"),
        "sensitivity": tp / (tp + fn) if tp + fn else float("nan"),   # share of higher-stress sections caught
        "specificity": tn / (tn + fp) if tn + fp else float("nan"),   # share of lower-stress sections left alone
        "false_alarms": fp,
        "missed": fn,
        "confusion": [[tn, fp], [fn, tp]],  # rows = true label 0/1, columns = predicted 0/1
        "auc": float("nan"),
    }
    if len(set(labels)) == 2:
        from sklearn.metrics import roc_auc_score
        out["auc"] = float(roc_auc_score(labels, probabilities))
    return out


def train_final_model(sections: list[Section]):
    """Step 10: the model that goes on the ESP32, trained on EVERY participant."""
    X, y, _ = feature_matrix(sections)
    model = make_model()
    model.fit(X, y)
    return model


# =============================================================================
#                                  PLOTS
# =============================================================================
def _style(ax):
    ax.set_facecolor(SURFACE)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(GRID)
    ax.tick_params(colors=INK_SECONDARY, labelsize=9)
    ax.grid(True, color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)


def plot_roc(tested: list[Section], path, title: str):
    """ROC curve: how many higher-stress sections are caught (up) against how many
    false alarms (right), for every possible threshold. Top-left corner = perfect,
    the diagonal = guessing. Thin gray lines = each left-out participant."""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from sklearn.metrics import roc_auc_score, roc_curve

    fig, ax = plt.subplots(figsize=(5.6, 5.2), dpi=150, facecolor=SURFACE)
    _style(ax)
    ax.plot([0, 1], [0, 1], linestyle="--", color=GRID, linewidth=1.5, label="Guessing (AUC 0.50)")
    participants = sorted({s.participant for s in tested})
    first = True
    for p in participants:
        group = [s for s in tested if s.participant == p]
        y = [s.label for s in group]
        if len(set(y)) < 2:
            continue
        fpr, tpr, _ = roc_curve(y, [s.probability for s in group])
        ax.plot(fpr, tpr, color=COLOR_BASELINE, linewidth=1.0, alpha=0.6,
                label="Each left-out participant" if first else None)
        first = False
    y = [s.label for s in tested]
    prob = [s.probability for s in tested]
    fpr, tpr, thresholds = roc_curve(y, prob)
    auc = roc_auc_score(y, prob)
    ax.plot(fpr, tpr, color=COLOR_LOW, linewidth=2.0, label=f"All participants (AUC {auc:.2f})")
    # Mark where the chosen decision threshold sits on the curve
    m = metrics(np.array(y), np.array(prob))
    ax.plot([1 - m["specificity"]], [m["sensitivity"]], marker="o", markersize=8, color=COLOR_HIGH,
            markeredgecolor=SURFACE, markeredgewidth=2, linestyle="none",
            label=f"Threshold {S.DECISION_THRESHOLD:g}")
    ax.set_xlim(-0.01, 1.01)
    ax.set_ylim(-0.01, 1.01)
    ax.set_xlabel("False alarm rate (1 - specificity)", color=INK, fontsize=10)
    ax.set_ylabel("Higher-stress sections caught (sensitivity)", color=INK, fontsize=10)
    ax.set_title(title, color=INK, fontsize=11, loc="left")
    ax.legend(loc="lower right", fontsize=8, frameon=False, labelcolor=INK_SECONDARY)
    fig.tight_layout()
    fig.savefig(path, facecolor=SURFACE)
    plt.close(fig)


def plot_confusion(confusion, path, title: str):
    """2 x 2 table of true label vs. predicted label, with counts."""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.colors import LinearSegmentedColormap

    cm = np.array(confusion)
    fig, ax = plt.subplots(figsize=(4.8, 4.2), dpi=150, facecolor=SURFACE)
    cmap = LinearSegmentedColormap.from_list("blues", ["#eef4fc", COLOR_LOW])  # one hue, light -> dark
    ax.imshow(cm, cmap=cmap, vmin=0, vmax=max(1, cm.max()))
    names = ["Lower stress (0)", "Higher stress (1)"]
    ax.set_xticks([0, 1], labels=names, fontsize=9, color=INK_SECONDARY)
    ax.set_yticks([0, 1], labels=names, fontsize=9, color=INK_SECONDARY, rotation=90, va="center")
    ax.set_xlabel("Predicted", color=INK, fontsize=10)
    ax.set_ylabel("True", color=INK, fontsize=10)
    words = [["correct", "false alarms"], ["missed", "correct"]]
    for i in range(2):
        for j in range(2):
            dark = cm[i, j] > 0.55 * cm.max()
            ax.text(j, i, f"{cm[i, j]}\n{words[i][j]}", ha="center", va="center", fontsize=11,
                    color=SURFACE if dark else INK)
    for side in ax.spines.values():
        side.set_visible(False)
    ax.set_title(title, color=INK, fontsize=11, loc="left")
    fig.tight_layout()
    fig.savefig(path, facecolor=SURFACE)
    plt.close(fig)


def plot_features(sections: list[Section], path, label_rule: str):
    """Small multiples: one panel per feature, showing the normalized feature
    (log of feature / baseline median) for baseline, lower- and higher-stress sections.
    0 = same as baseline."""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    good = [s for s in sections if s.normalized is not None]
    groups = [("Baseline", COLOR_BASELINE, [s for s in good if s.kind == "baseline"]),
              ("Lower stress (0)", COLOR_LOW, [s for s in good if s.label == 0]),
              ("Higher stress (1)", COLOR_HIGH, [s for s in good if s.label == 1])]
    fig, axes = plt.subplots(2, 3, figsize=(9.5, 5.6), dpi=150, facecolor=SURFACE, sharey=True)
    for k, (ax, name) in enumerate(zip(axes.flat, S.FEATURE_NAMES)):
        _style(ax)
        ax.grid(True, axis="y", color=GRID, linewidth=0.8)
        ax.grid(False, axis="x")
        data = [[s.normalized[k] for s in g] or [np.nan] for _, _, g in groups]
        parts = ax.boxplot(data, widths=0.55, patch_artist=True, showfliers=False,
                           medianprops={"color": INK, "linewidth": 1.5},
                           whiskerprops={"color": INK_SECONDARY, "linewidth": 1},
                           capprops={"color": INK_SECONDARY, "linewidth": 1})
        for box, (_, color, _) in zip(parts["boxes"], groups):
            box.set_facecolor(color)
            box.set_edgecolor(SURFACE)
            box.set_linewidth(2)
        ax.axhline(0, color=INK_SECONDARY, linewidth=0.8, linestyle=":")
        ax.set_xticks([1, 2, 3], labels=["Base", "Low", "High"], fontsize=8)
        ax.set_title(name.replace("_", " "), color=INK, fontsize=10, loc="left")
    axes[0, 0].set_ylabel("log(feature / baseline median)", color=INK, fontsize=9)
    axes[1, 0].set_ylabel("log(feature / baseline median)", color=INK, fontsize=9)
    handles = [plt.Rectangle((0, 0), 1, 1, color=c) for _, c, _ in groups]
    fig.legend(handles, [n for n, _, _ in groups], loc="upper right", ncol=3, fontsize=8, frameon=False,
               labelcolor=INK_SECONDARY)
    fig.suptitle(f"Relative band power vs. baseline (labels: {label_rule})", x=0.01, ha="left",
                 color=INK, fontsize=11)
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    fig.savefig(path, facecolor=SURFACE)
    plt.close(fig)
