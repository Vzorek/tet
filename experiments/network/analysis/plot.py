#!/usr/bin/env python3
"""Render thesis-sized vector figures from raw records and their run-level tables."""

import argparse
import csv
import itertools
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

from summarise import limits, rows

WIDTH = 127 / 25.4
C = ["#006899", "#B44D00", "#00856A", "#6B548A", "#444444"]
MARK = ["o", "s", "^", "D", "v"]
STY = ["-", "--", "-.", ":", "-"]
plt.rcParams.update(
    {
        "font.family": "cmr10",
        "font.size": 9,
        "axes.labelsize": 9,
        "legend.fontsize": 8,
        "xtick.labelsize": 8,
        "ytick.labelsize": 8,
        "lines.linewidth": 1.3,
        "lines.markersize": 4,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.linewidth": 0.65,
        "axes.formatter.use_mathtext": True,
        "axes.unicode_minus": False,
        "pdf.fonttype": 42,
        "svg.fonttype": "path",
        "svg.hashsalt": "tet-eval",
        "savefig.transparent": False,
    }
)


def select(data, **values):
    return [r for r in data if all(r.get(k) == v for k, v in values.items())]


def canvas(n=2):
    fig, axes = plt.subplots(
        n, 1, figsize=(WIDTH, 1.66 * n + 0.45), squeeze=False, layout="constrained"
    )
    return fig, axes[:, 0]


def curve(ax, records, x, style, label, limit=None, marker=True):
    if not records:
        return
    pairs = sorted((float(x(r)), r) for r in records)
    xs = np.asarray([n for n, _ in pairs])
    ys = np.asarray([float(r["mean"]) for _, r in pairs])
    lo = np.asarray([float(r["lo95"]) if r["lo95"] != "" else np.nan for _, r in pairs])
    hi = np.asarray([float(r["hi95"]) if r["hi95"] != "" else np.nan for _, r in pairs])
    if limit:
        lo = np.clip(lo, *limit)
        hi = np.clip(hi, *limit)
    ax.plot(xs, ys, STY[style], color=C[style], marker=MARK[style] if marker else None, label=label)
    if np.isfinite(lo).any():
        if marker:
            ax.vlines(xs, lo, hi, color=C[style], lw=0.95)
        else:
            ax.fill_between(xs, lo, hi, color=C[style], alpha=0.14, lw=0)


def save(fig, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    for suffix in (".pdf", ".svg"):
        metadata = {"CreationDate": None, "ModDate": None} if suffix == ".pdf" else {"Date": None}
        fig.savefig(path.with_suffix(suffix), metadata=metadata)
    plt.close(fig)


def topology(reference, out):
    layout = list(rows(reference))
    if not layout:
        return
    fig, axes = plt.subplots(
        2,
        1,
        figsize=(WIDTH, 2.50),
        gridspec_kw={"height_ratios": [1, 3]},
        sharex=True,
        layout="constrained",
    )
    for ax, name in zip(axes, ("line12", "grid50")):
        group = select(layout, layout=name)
        if not group:
            raise ValueError(f"No coordinates for {name} in {reference}")
        xy = [(float(r["x_m"]), float(r["y_m"])) for r in group]
        cutoff = float(group[0]["max_qualifying_sampled_distance_m"])
        for (x, y), (xx, yy) in itertools.combinations(xy, 2):
            if np.hypot(x - xx, y - yy) <= cutoff:
                ax.plot((x, xx), (y, yy), c=".70", lw=0.55, zorder=1)
        ax.scatter(
            *zip(*[(x, y) for x, y in xy if (x, y) != (0, 0)]),
            s=11,
            marker="o",
            color=C[0],
            zorder=2,
        )
        ax.scatter([0], [0], s=27, marker="s", color=C[1], zorder=3)
        ax.set_aspect("equal", adjustable="box")
        ax.set_ylabel("y (m)")
        ax.set_yticks([0] if name == "line12" else [-24, 0, 24])
        ax.set_ylim((-8, 8) if name == "line12" else (-31, 31))
    axes[1].set_xlabel("x (m)")
    axes[0].set_xlim(-6, 140)
    axes[1].set_xticks([0, 24, 48, 72, 96, 120])
    save(fig, out / "mesh-topologies")


def propagate(data, out):
    if not select(data, experiment="propagation"):
        return
    fig, axes = canvas()
    for i, (layout, label) in enumerate((("line", "12-device line"), ("grid", "50-device grid"))):
        sub = [
            r
            for r in select(data, experiment="propagation", scenario=layout, phase="static")
            if r["stratum"].startswith("r=")
        ]
        curve(
            axes[0],
            select(sub, metric="delivery_pct", kind="request_first"),
            lambda r: r["stratum"][2:-1],
            i,
            label,
            (0, 100),
        )
        lat = []
        for r in select(sub, metric="p90_ms", kind="ack"):
            lat.append(
                dict(
                    r,
                    **{
                        k: float(r[k]) / 1000 if r[k] != "" else ""
                        for k in ("mean", "lo95", "hi95")
                    },
                )
            )
        curve(axes[1], lat, lambda r: r["stratum"][2:-1], i, label, (0, np.inf))
    axes[0].set_ylabel("First request delivered (%)")
    axes[0].set_ylim(-2, 102)
    axes[0].legend(frameon=False)
    axes[1].set_ylabel("90th percentile ACK delay (s)")
    axes[1].set_ylim(bottom=0)
    axes[1].set_xlabel("Distance from root (m)")
    save(fig, out / "propagation-comparison")
    for layout in sorted({r["scenario"] for r in data if r["experiment"] == "propagation"}):
        sub = select(data, experiment="propagation", scenario=layout, phase="static")
        sub = [r for r in sub if r["stratum"].startswith("r=")]
        if not sub:
            continue
        fig, axes = canvas()
        for ax, metric in zip(axes, ("delivery_pct", "p90_ms")):
            for i, (kind, label) in enumerate(
                (
                    ("award", "Organiser award"),
                    ("request", "Request at root"),
                    ("ack", "ACK at player"),
                )
            ):
                series = select(sub, metric=metric, kind=kind)
                curve(
                    ax,
                    series,
                    lambda r: r["stratum"][2:-1],
                    i,
                    label,
                    (0, 100) if metric == "delivery_pct" else (0, np.inf),
                )
        axes[0].set_ylabel("Completed (\u0025)")
        axes[0].set_ylim(-2, 102)
        axes[1].set_ylabel("90th percentile delay (ms)")
        axes[1].set_ylim(bottom=0)
        axes[1].set_xlabel("Distance from root (m)")
        axes[0].legend(loc="best", ncols=2, frameon=False)
        save(fig, out / f"propagation-{layout}")
        fig, axes = canvas()
        for ax, k, label in zip(axes, ("award", "request"), ("Award", "Request")):
            for i, (kind, policy) in enumerate(
                ((k + "_first", "First mesh packet"), (k, "Application by deadline"))
            ):
                curve(
                    ax,
                    select(sub, metric="delivery_pct", kind=kind),
                    lambda r: r["stratum"][2:-1],
                    i,
                    policy,
                    (0, 100),
                )
            ax.set_ylabel(label + " delivered (%)")
            ax.set_ylim(-2, 102)
        axes[0].legend(frameon=False, loc="best")
        axes[1].set_xlabel("Distance from root (m)")
        save(fig, out / f"first-packet-{layout}")


def density(data, out):
    sub = select(data, experiment="scale", phase="measurement", stratum="all")
    if not sub:
        return
    fig, axes = canvas(3)
    cases = [("idle", "Idle"), ("ordinary", "Ordinary"), ("burst", "Burst"), ("heavy", "Heavy")]
    for c, (work, title) in enumerate(cases):
        for ax, (kind, metric) in zip(
            axes,
            (("network", "offered_pct"), ("phy", "local_busy_pct"), ("ack", "within_1000ms_pct")),
        ):
            curve(
                ax,
                select(sub, scenario=work, kind=kind, metric=metric),
                lambda r: r["population"],
                c,
                title,
                (0, 100) if kind != "network" else (0, np.inf),
            )
    for ax, y in zip(axes, ("Offered airtime (%)", "Local busy time (%)", "ACK within 1 s (%)")):
        ax.set_ylabel(y)
        ax.set_ylim(bottom=0)
        ax.set_xticks(sorted({int(r["population"]) for r in sub}))
    axes[-1].set_ylim(-2, 102)
    axes[0].legend(ncols=4, frameon=False)
    axes[-1].set_xlabel("Devices in playing area")
    save(fig, out / "density")
    fig, axes = canvas()
    for ax, kind, title in zip(axes, ("score", "ack"), ("Score at root", "ACK at player")):
        for c, (work, label) in enumerate(cases):
            curve(
                ax,
                select(sub, scenario=work, kind=kind, metric="p90_ms"),
                lambda r: r["population"],
                c,
                label,
                (0, np.inf),
            )
        ax.set_ylabel(title + " (ms)")
        ax.set_ylim(bottom=0)
        ax.set_xticks(sorted({int(r["population"]) for r in sub}))
    axes[-1].legend(ncols=3, frameon=False, loc="best")
    axes[-1].set_xlabel("Devices in playing area")
    save(fig, out / "density-tail")


def ttl_figures(data, out):
    sub = select(data, experiment="ttl", stratum="all")
    for case, phase in (("line", "static"), ("moving", "spread")):
        base = select(sub, scenario=case, phase=phase)
        if not base:
            continue
        fig, axes = canvas()
        labels = ["3", "6", "10", "16", "adaptive"]
        for i, pol in enumerate(labels):
            for k, (metric, offset, title) in enumerate(
                (("within_1000ms_pct", -0.10, "Within 1 s"), ("delivery_pct", 0.10, "By deadline"))
            ):
                values = select(base, kind="ack", metric=metric, policy=pol)
                if values:
                    curve(
                        axes[0], values, lambda r: i + offset, k, title if i == 0 else "", (0, 100)
                    )
            values = select(base, kind="network", metric="forwards_per_local", policy=pol)
            if values:
                curve(axes[1], values, lambda r: i, 4 if i < 4 else 0, "", (0, np.inf))
        for ax in axes:
            ax.set_ylim(bottom=0)
            ax.set_xlim(-0.4, 4.4)
            ax.set_xticks(range(len(labels)), ["3", "6", "10", "16", "Adaptive"])
        axes[0].set_ylabel("ACK received (%)")
        axes[0].set_ylim(-2, 102)
        axes[0].legend(frameon=False, ncols=2, loc="lower right")
        axes[1].set_ylabel("Forwards per original")
        axes[-1].set_xlabel("TTL policy")
        save(fig, out / f"ttl-tradeoff-{case}")
    sub = select(data, experiment="ttl", scenario="moving", policy="adaptive", kind="ttl")
    if sub:
        fig, axes = canvas(2)
        ax = axes[0]
        geo = select(
            data,
            experiment="ttl",
            scenario="moving",
            policy="adaptive",
            kind="geometry",
            metric="max_radius_m",
        )
        curve(axes[1], geo, lambda r: float(r["stratum"][2:-2]) / 60000, 4, "", (0, np.inf), False)
        axes[1].set_ylabel("Outer player distance (m)")
        axes[1].set_ylim(bottom=0)
        axes[1].set_xlabel("Elapsed time (min)")
        for c, q in enumerate(("p10", "p50", "p90")):
            curve(
                ax,
                select(sub, metric=q),
                lambda r: float(r["stratum"][2:-2]) / 60000,
                c,
                q.upper() + " across devices",
                (0, 255),
                False,
            )
        for phase in ("walk_out", "spread", "walk_back", "return"):
            v = select(sub, phase=phase, metric="p50")
            if v:
                for panel in axes:
                    panel.axvline(
                        min(float(r["stratum"][2:-2]) / 60000 for r in v),
                        color=".7",
                        lw=0.6,
                        zorder=0,
                    )
        ax.set_ylabel("Origin TTL")
        ax.set_ylim(bottom=0)
        ax.legend(frameon=False, ncols=3, loc="lower center", bbox_to_anchor=(0.5, 1.0))
        save(fig, out / "ttl-evolution")


def score_distribution(raw, inventory, out, dest):
    n = "50"
    cases = ["ordinary", "heavy"]
    sub = [
        r
        for r in inventory
        if r["experiment"] == "scale"
        and r["population"] == n
        and r["scenario"] in cases
        and r["completed_run"] == "1"
    ]
    if not sub:
        return
    series = defaultdict(lambda: defaultdict(list))
    # Every action has at least this follow-up in the planned dense workloads.
    grid = np.geomspace(20, 8000, 100)
    for r in sub:
        operations = [x for x in rows(raw / r["path"] / "operations.csv") if x["kind"] == "score"]
        if not operations:
            continue
        followup = min(float(x["window_end_ms"]) - float(x["issue_ms"]) for x in operations)
        lat = np.sort(
            [
                float(x["completed_ms"]) - float(x["issue_ms"])
                for x in operations
                if x["completed_ms"]
            ]
        )
        for t in grid[grid <= followup]:
            series[r["scenario"]][t].append(
                100 * np.searchsorted(lat, t, side="right") / len(operations)
            )
    if not series:
        return
    fig, axes = canvas(1)
    ax = axes[0]
    combined = []
    for case in cases:
        values = []
        for x, v in series[case].items():
            mean, lo, hi = limits(v)
            values.append({"x": x, "mean": mean, "lo95": lo, "hi95": hi})
            combined.append(
                {
                    "load": case,
                    "devices": n,
                    "elapsed_ms": x,
                    "runs": len(v),
                    "mean_pct": mean,
                    "lo95": lo,
                    "hi95": hi,
                }
            )
        curve(
            ax,
            values,
            lambda r: r["x"],
            0 if case == "ordinary" else 3,
            case.capitalize(),
            (0, 100),
            False,
        )
    ax.set_xscale("log")
    ax.set_ylim(-2, 102)
    ax.set_xlabel("Time since score input (ms)")
    ax.set_ylabel("Scores observed at root (%)")
    ax.legend(frameon=False)
    save(fig, out / "score-delay-distribution")
    with (dest / "score_delay_distribution.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=combined[0])
        w.writeheader()
        w.writerows(combined)


def traffic(raw, inventory, out, dest, case):
    by_policy = defaultdict(list)
    for r in inventory:
        if r["experiment"] != "traffic" or r["scenario"] != case or r["completed_run"] != "1":
            continue
        events = list(rows(raw / r["path"] / "traffic_events.csv"))

        def event(name):
            return [e for e in events if e["event"] == name]

        p = event("pause_issued")
        begin = event("package_begin")
        finish = event("window_end")
        if not p or not begin or not finish:
            continue
        zero = float(p[0]["time_ms"])
        size = float(begin[0]["value"])
        n = int(r["population"]) - 1
        times = [
            (float(e["time_ms"]) - zero, 100 * float(e["value"]) / size)
            for e in events
            if e["event"] in ("package_progress", "package_complete")
        ]
        arrivals = sorted(float(e["time_ms"]) - zero for e in event("pause_received"))
        by_policy[r["policy"]].append(
            (zero, float(finish[0]["time_ms"]) - zero, sorted(times), arrivals, n)
        )
    if not by_policy:
        return
    fig, axes = canvas(2)
    combined = []
    labels = {
        "current": "Current",
        "no_forward": "Forwarding limit off",
        "no_app": "Application limit off",
        "neither": "Both off",
    }
    same_forwarding = all(
        left in by_policy and right in by_policy and by_policy[left] == by_policy[right]
        for left, right in [("current", "no_forward"), ("no_app", "neither")]
    )
    for j, key in enumerate(labels):
        if key not in by_policy:
            continue
        records = by_policy[key]
        end = min(r[1] for r in records)
        start = max(-r[0] for r in records)
        for metric, ax in enumerate(axes):
            xs = np.unique(
                np.r_[
                    np.arange(
                        max(-3000, start) if metric == 0 else 0,
                        (end if metric == 0 else min(2000, end)) + 1,
                        100 if metric == 0 else 20,
                    ),
                    0,
                ]
            )
            series = []
            for x in xs:
                vals = []
                for _, _, progress, arrivals, n in records:
                    if metric == 0:
                        vals.append(next((v for t, v in reversed(progress) if t <= x), 0))
                    else:
                        vals.append(100 * np.searchsorted(arrivals, x, side="right") / n)
                mean, lo, hi = limits(vals)
                series.append({"x": x / 1000, "mean": mean, "lo95": lo, "hi95": hi})
                combined.append(
                    {
                        "policy": key,
                        "unit": "package_pct" if metric == 0 else "pause_pct",
                        "since_pause_ms": x,
                        "runs": len(vals),
                        "mean": mean,
                        "lo95": lo,
                        "hi95": hi,
                    }
                )
            if same_forwarding:
                if key in ("current", "no_app"):
                    curve(
                        ax,
                        series,
                        lambda r: r["x"],
                        0 if key == "current" else 1,
                        "Application pacing " + ("on" if key == "current" else "off"),
                        (0, 100),
                        False,
                    )
            else:
                curve(ax, series, lambda r: r["x"], j, labels[key], (0, 100), False)
    for ax, y in zip(axes, ("Package assembled (%)", "Devices paused (%)")):
        ax.set_ylim(-2, 102)
        ax.set_ylabel(y)
        ax.axvline(0, color=".55", lw=0.65, zorder=0)
    axes[0].set_xlabel("Time from organiser pause (s)")
    axes[0].axvline(2, color=".55", ls=":", lw=0.8, zorder=0)
    axes[0].legend(ncols=2, frameon=False, loc="best")
    axes[-1].set_xlabel("Time from organiser pause (s)")
    save(fig, out / f"download-and-pause-{case}")
    with (dest / f"traffic_timeline_{case}.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=combined[0])
        w.writeheader()
        w.writerows(combined)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("raw", type=Path)
    p.add_argument("results", type=Path)
    p.add_argument("figures", type=Path)
    args = p.parse_args()
    data = list(rows(args.results / "summary.csv"))
    if any(r["experiment"] == "propagation" for r in data):
        topology(
            Path(__file__).resolve().parents[1] / "calibration" / "reference_graph.csv",
            args.figures,
        )
    propagate(data, args.figures)
    ttl_figures(data, args.figures)
    density(data, args.figures)
    score_distribution(
        args.raw, rows(args.results / "analysed_runs.csv"), args.figures, args.results
    )
    for case in sorted({r["scenario"] for r in data if r["experiment"] == "traffic"}):
        traffic(
            args.raw, rows(args.results / "analysed_runs.csv"), args.figures, args.results, case
        )


if __name__ == "__main__":
    main()
