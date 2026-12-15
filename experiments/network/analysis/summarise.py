#!/usr/bin/env python3
"""Reduce one independent simulator invocation to one estimate per stratum."""

import argparse
import csv
import itertools
import json
import math
from collections import defaultdict
from pathlib import Path

import numpy as np
from scipy.stats import t
from functools import lru_cache
from radio import initial_packets, phy_metrics


@lru_cache(maxsize=None)
def critical(n):
    return float(t.ppf(0.975, n - 1))


FIELDS = ["experiment", "scenario", "policy", "population", "phase", "kind", "stratum", "metric"]


def rows(path):
    if path.exists():
        with path.open(newline="") as f:
            yield from csv.DictReader(f)


def num(row, *keys):
    for key in keys:
        value = row.get(key)
        if value is not None and value.strip() != "":
            v = float(value)
            if math.isfinite(v):
                return v
    return None


def output(path, fields, records):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(records)


def operation_groups(folder, exp):
    groups = defaultdict(list)
    src = "traffic_operations.csv" if exp == "traffic" else "operations.csv"
    for r in rows(folder / src):
        issued = num(r, "issued_ms", "issue_ms")
        if issued is None and r.get("outcome") == "not_issued":
            issued = 0  # scheduled command never began: retained as unfinished
        if issued is None:
            raise ValueError(f"{folder}: missing operation issue time in {r}")
        kind = r["kind"]
        if exp == "traffic":
            outcomes = (
                {"request": num(r, "received_ms"), "ack": num(r, "ack_ms")}
                if kind == "claim"
                else {kind: num(r, "received_ms")}
            )
        elif exp == "scale" and kind in ("claim", "request"):
            outcomes = {"request": num(r, "root_ms"), "ack": num(r, "completed_ms")}
        else:
            outcomes = {kind: num(r, "observed_ms", "completed_ms")}
        end = num(r, "deadline_ms", "window_end_ms")
        dist = num(r, "distance_m")
        strata = ["all"]
        if dist is not None and exp == "propagation":
            # Preserve exact radii (multiple grid sites can be equidistant).
            strata.append(f"r={dist:.1f}m")
        for k, done in outcomes.items():
            delay = (
                None
                if done is None or done < 0 or (end is not None and done > end)
                else done - issued
            )
            if delay is not None and delay < 0:
                raise ValueError(f"{folder}: negative latency in {r}")
            for s in strata:
                groups[(r.get("phase") or "measurement", k, s)].append(
                    (delay, num(r, "accepted", "admitted"))
                )
    return groups


def ops_metrics(values):
    lat = [x for x, _ in values if x is not None]
    admitted = [x for _, x in values if x is not None]
    n = len(values)
    yield "attempts", n
    yield "completed", len(lat)
    yield "unfinished", n - len(lat)
    yield "delivery_pct", 100 * len(lat) / n
    if admitted:
        yield "locally_admitted_pct", 100 * sum(v > 0 for v in admitted) / len(admitted)
    if lat:
        for q in (50, 90, 95, 100):
            yield f"p{q}_ms", float(np.percentile(lat, q))
    # A deadline-based fraction has the entire issued cohort as denominator.
    for budget in (100, 250, 500, 1000, 3000, 10000):
        yield f"within_{budget}ms_pct", 100 * sum(x <= budget for x in lat) / n


def counter_metrics(folder):
    samples = defaultdict(dict)
    for r in rows(folder / "counters.csv"):
        if r["phase"] == "treatment_start":
            continue
        ts = num(r, "time_ms")
        if (ts, r["node"]) in samples[r["phase"]]:
            raise ValueError(f"{folder}: repeated sample timestamp/node")
        samples[r["phase"]][(ts, r["node"])] = r
    ordered = sorted(
        (ts, node, phase, r)
        for phase, entries in samples.items()
        for (ts, node), r in entries.items()
    )
    previous = {}
    windows = defaultdict(lambda: defaultdict(lambda: defaultdict(float)))
    ttl = defaultdict(list)
    radii = defaultdict(float)
    queue_peaks = defaultdict(lambda: defaultdict(float))
    keys = (
        "offered_frames",
        "offered_us",
        "raw_rx",
        "local",
        "forwarded",
        "dropped_expiry",
        "dropped_pool",
        "dropped_egress",
        "dropped_radio",
        "application_submits",
        "duplicate_rx",
        "evicted",
        "seen_evicted",
    )
    for ts, node, phase, r in ordered:
        for key in ("queued_mesh", "queued_mesh_bytes", "queued_radio"):
            v = num(r, key)
            if v is not None:
                queue_peaks[phase][key] = max(queue_peaks[phase][key], v)
        value = num(r, "ttl")
        if value is not None and ts % 10000 == 0:
            ttl[(phase, ts)].append(value)
            xy = num(r, "x_m"), num(r, "y_m")
            if None not in xy:
                radii[phase, ts] = max(radii[phase, ts], math.hypot(*xy))
        if node in previous:
            then, old = previous[node]
            if ts > then:
                win = windows[phase][(then, ts)]
                win["nodes"] += 1
                for key in keys:
                    new, base = num(r, key), num(old, key)
                    if new is not None and base is not None:
                        if new < base:
                            raise ValueError(f"{folder}: {key} decreased at {ts}, node {node}")
                        win[key] += new - base
        previous[node] = ts, r
    for phase, bins in windows.items():
        times = list(bins)
        exposure = sum(b - a for a, b in times)
        totals = {
            k: sum(v[k] for v in bins.values()) for k in keys if all(k in v for v in bins.values())
        }
        yield phase, "network", "all", "exposure_s", exposure / 1000
        for k, v in totals.items():
            yield phase, "network", "all", k, v
        if "offered_us" in totals:
            yield phase, "network", "all", "offered_pct", totals["offered_us"] / (10 * exposure)
            yield (
                phase,
                "network",
                "all",
                "peak_offered_pct",
                max(v["offered_us"] / (10 * (b - a)) for (a, b), v in bins.items()),
            )
        if totals.get("local", 0) > 0 and "forwarded" in totals:
            yield (
                phase,
                "network",
                "all",
                "forwards_per_local",
                totals["forwarded"] / totals["local"],
            )
    for phase, peaks in queue_peaks.items():
        for k, v in peaks.items():
            yield phase, "network", "all", "sampled_peak_" + k, v
    for (phase, ts), values in ttl.items():
        if (phase, ts) in radii:
            yield phase, "geometry", f"t={ts:g}ms", "max_radius_m", radii[phase, ts]
        for q in (10, 50, 90):
            yield phase, "ttl", f"t={ts:g}ms", f"p{q}", float(np.percentile(values, q))


def traffic_metrics(folder):
    ev = list(rows(folder / "traffic_events.csv"))
    beg = [r for r in ev if r["event"] == "package_begin"]
    if not beg:
        return
    start = num(beg[0], "time_ms")
    size = num(beg[0], "value")
    complete = [num(r, "time_ms") for r in ev if r["event"] == "package_complete"]
    yield "measurement", "package", "all", "completed", int(bool(complete))
    if complete:
        yield "measurement", "package", "all", "duration_ms", min(complete) - start
    progress = [num(r, "value") for r in ev if r["event"] == "package_progress"]
    if size:
        yield (
            "measurement",
            "package",
            "all",
            "final_progress_pct",
            100 * (size if complete else max(progress, default=0)) / size,
        )


def limits(values):
    n = len(values)
    avg = float(np.mean(values))
    if n < 2:
        return avg, "", ""
    half = critical(n) * np.std(values, ddof=1) / math.sqrt(n)
    return avg, avg - half, avg + half


def summarise(records):
    groups = defaultdict(dict)
    for r in records:
        g = tuple(r[k] for k in FIELDS)
        if r["seed"] in groups[g]:
            raise ValueError(f"duplicate run estimate for {g}, seed={r['seed']}")
        groups[g][r["seed"]] = r["value"]
    result = []
    for g, runs in sorted(groups.items()):
        mean, lo, hi = limits(list(runs.values()))
        result.append(
            dict(
                zip(FIELDS, g),
                runs=len(runs),
                mean=mean,
                lo95=lo,
                hi95=hi,
                min=min(runs.values()),
                max=max(runs.values()),
            )
        )
    return result


def paired(records):
    groups = defaultdict(lambda: defaultdict(dict))
    common = [k for k in FIELDS if k != "policy"]
    for r in records:
        if r["experiment"] in ("ttl", "traffic"):
            groups[tuple(r[k] for k in common)][r["policy"]][r["seed"]] = r["value"]
    for g, policies in sorted(groups.items()):
        for left, right in itertools.combinations(sorted(policies), 2):
            seeds = policies[left].keys() & policies[right].keys()
            if not seeds:
                continue
            diffs = [policies[left][s] - policies[right][s] for s in sorted(seeds)]
            mean, lo, hi = limits(diffs)
            yield dict(
                zip(common, g),
                left=left,
                right=right,
                pairs=len(seeds),
                left_unpaired=len(policies[left]) - len(seeds),
                right_unpaired=len(policies[right]) - len(seeds),
                difference=mean,
                lo95=lo,
                hi95=hi,
            )


def load_config(folder):
    cfg = {r["key"]: r["value"] for r in rows(folder / "config.csv")}
    exp = cfg.get("experiment") or cfg.get("scenario", "")
    exp = {
        "prop": "propagation",
        "distance": "propagation",
        "scalability": "scale",
        "management": "traffic",
    }.get(exp, exp)
    case = cfg.get("load") if exp in ("scale", "traffic") else cfg.get("layout")
    if exp == "ttl":
        case = cfg.get("mobility") or case
    policy = cfg.get("management", "current") if exp == "traffic" else cfg.get("policy", "adaptive")
    seed = cfg.get("seed") or cfg.get("run") or cfg.get("radio_seed")
    pop = cfg.get("n") or cfg.get("population") or cfg.get("nodes") or cfg.get("devices")
    if not all([exp, seed, pop]):
        raise ValueError(f"{folder}: incomplete run identity {cfg}")
    return {
        "experiment": exp,
        "scenario": case or exp,
        "policy": policy,
        "population": pop,
        "seed": seed,
    }


def recovery(folder, ops):
    spread = defaultdict(float)
    for r in rows(folder / "locations.csv"):
        i = int(r["device"])
        if i:
            spread[i] = max(spread[i], math.hypot(float(r["x_m"]), float(r["y_m"])))
    ordered = sorted(spread, key=lambda i: (spread[i], i))
    far = set(ordered[-math.ceil(len(ordered) / 3) :])
    for r in rows(folder / "phases.csv"):
        phase = r["phase"]
        if phase not in ("spread", "return"):
            continue
        start, end = float(r["start_ms"]), float(r["end_ms"])
        streak = []
        for op in sorted(ops, key=lambda x: float(x["issued_ms"])):
            if op["phase"] != phase or op["kind"] != "ack" or int(op["source"]) not in far:
                continue
            done = num(op, "observed_ms")
            if done is not None and done <= end and done - float(op["issued_ms"]) <= 2000:
                streak.append(done)
                if len(streak) == 3:
                    break
            else:
                streak = []
        yield phase, "recovery", "far", "met_pct", 100 * int(len(streak) == 3)
        if len(streak) == 3:
            yield phase, "recovery", "far", "time_ms", max(streak) - start


def analyse(raw, dest, experiment=None):
    records, inventory, packets = [], [], []
    folders = {p.parent for pattern in ("config.csv", "status.json") for p in raw.rglob(pattern)}
    hashes = defaultdict(set)
    for folder in sorted(folders):
        status = (
            json.loads((folder / "status.json").read_text())
            if (folder / "status.json").exists()
            else {}
        )
        if not (folder / "config.csv").exists():
            args = dict(zip(status.get("arguments", [])[::2], status.get("arguments", [])[1::2]))
            exp = args.get("--scenario", "")
            info = dict(
                experiment=exp,
                scenario=args.get("--load", "ordinary")
                if exp in ("scale", "traffic")
                else args.get("--layout", "grid"),
                policy=args.get("--management", "current")
                if exp == "traffic"
                else args.get("--policy", "adaptive"),
                population=args.get("--devices", ""),
                seed=str(status.get("seed", "")),
            )
        else:
            info = load_config(folder)
        if experiment and info["experiment"] != experiment:
            continue
        if status.get("status") == "ok":
            hashes[info["experiment"]].add(
                (status.get("binary_sha256"), status.get("package_sha256"))
            )

        window = next(rows(folder / "window.csv"), {})
        completed = bool(window.get("sim_end_ms")) and status.get("status", "ok") == "ok"
        groups = operation_groups(folder, info["experiment"]) if completed else {}

        def add(phase, kind, stratum, metric, value):
            records.append(
                dict(info, phase=phase, kind=kind, stratum=stratum, metric=metric, value=value)
            )

        for (phase, kind, stratum), values in groups.items():
            for metric, value in ops_metrics(values):
                add(phase, kind, stratum, metric, value)
        if completed:
            for calc in (counter_metrics, traffic_metrics, phy_metrics):
                for result in calc(folder):
                    add(*result)
            if info["experiment"] in ("ttl", "propagation"):
                ops = list(rows(folder / "operations.csv"))
                for result in recovery(folder, ops):
                    add(*result)
                first = defaultdict(list)
                for r in initial_packets(folder, ops):
                    for stratum in (
                        ("all", f"r={r['distance_m']:.1f}m")
                        if info["experiment"] == "propagation"
                        else ("all",)
                    ):
                        first[r["phase"], r["kind"] + "_first", stratum].append(r)
                    packets.append(dict(info, **r))
                for (phase, kind, stratum), data in first.items():
                    got = [r for r in data if r["first_receive_ms"] is not None]
                    sent = sum(r["first_submit_ms"] is not None for r in data)
                    add(phase, kind, stratum, "first_submitted_pct", 100 * sent / len(data))
                    add(phase, kind, stratum, "delivery_pct", 100 * len(got) / len(data))
                    if got:
                        add(
                            phase,
                            kind,
                            stratum,
                            "p50_traversals",
                            np.median([r["traversals"] for r in got]),
                        )
                        add(
                            phase,
                            kind,
                            stratum,
                            "p50_ms",
                            np.median([r["first_receive_ms"] - r["issued_ms"] for r in got]),
                        )
        inventory.append(
            dict(
                info,
                path=str(folder.relative_to(raw)),
                completed_run=int(completed),
                status=status.get("status", "untracked"),
                operation_groups=len(groups),
                counters_present=int((folder / "counters.csv").exists()),
            )
        )
    if any(len(v) > 1 for v in hashes.values()):
        raise ValueError(f"Campaign mixes binary or package hashes within a family: {hashes}")
    if not inventory:
        raise SystemExit(f"No config.csv under {raw}")
    output(dest / "run_metrics.csv", FIELDS + ["seed", "value"], records)
    output(
        dest / "summary.csv",
        FIELDS + ["runs", "mean", "lo95", "hi95", "min", "max"],
        summarise(records),
    )
    output(
        dest / "first_packets.csv",
        [
            "experiment",
            "scenario",
            "policy",
            "population",
            "seed",
            "id",
            "kind",
            "source",
            "target",
            "phase",
            "distance_m",
            "issued_ms",
            "first_submit_ms",
            "first_receive_ms",
            "traversals",
            "deadline_ms",
        ],
        packets,
    )
    output(
        dest / "paired.csv",
        [k for k in FIELDS if k != "policy"]
        + [
            "left",
            "right",
            "pairs",
            "left_unpaired",
            "right_unpaired",
            "difference",
            "lo95",
            "hi95",
        ],
        paired(records),
    )
    output(
        dest / "analysed_runs.csv",
        [
            "experiment",
            "scenario",
            "policy",
            "population",
            "seed",
            "path",
            "completed_run",
            "status",
            "operation_groups",
            "counters_present",
        ],
        inventory,
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "raw", type=Path, help="directory for one campaign (pilots and final data must be separate)"
    )
    parser.add_argument("results", type=Path)
    parser.add_argument("--experiment", choices=("ttl", "propagation", "traffic", "scale"))
    args = parser.parse_args()
    analyse(args.raw, args.results, args.experiment)
