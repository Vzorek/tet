#!/usr/bin/env python3
"""Check production coverage, statistical denominators, and both vector exports."""

import argparse
import csv
import json
from collections import defaultdict
from pathlib import Path
import xml.etree.ElementTree as ET


def records(path):
    with path.open(newline="") as f:
        yield from csv.DictReader(f)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("raw", "results", "figures"):
        p.add_argument(key, type=Path)
    p.add_argument("--seeds", type=int, default=10)
    p.add_argument("--configs", nargs="+", type=Path, required=True)
    args = p.parse_args()
    plan = {c["id"] for f in args.configs for c in json.loads(f.read_text())}
    expected = {(c, s) for c in plan for s in range(1, args.seeds + 1)}
    status = {
        (d["case"], int(d["seed"])): d
        for f in args.raw.rglob("status.json")
        for d in [json.loads(f.read_text())]
    }
    if status.keys() != expected:
        raise ValueError(
            f"Campaign mismatch; missing={expected - status.keys()}, unexpected={status.keys() - expected}"
        )
    incomplete = {k for k, v in status.items() if v["status"] == "running"}
    if incomplete:
        raise ValueError(f"Pending runs: {len(incomplete)}")
    inv = list(records(args.results / "analysed_runs.csv"))
    if len(inv) != len(expected) or sum(int(r["completed_run"]) for r in inv) != sum(
        d["status"] == "ok" for d in status.values()
    ):
        raise ValueError("Analysed inventory mismatch")
    metrics = defaultdict(dict)
    for r in records(args.results / "run_metrics.csv"):
        if r["metric"] in ("completed", "attempts", "unfinished", "delivery_pct"):
            k = tuple(
                r[s]
                for s in (
                    "experiment",
                    "scenario",
                    "policy",
                    "population",
                    "phase",
                    "kind",
                    "stratum",
                    "seed",
                )
            )
            metrics[k][r["metric"]] = float(r["value"])
    for k, m in metrics.items():
        if "attempts" in m and (
            m["completed"] + m["unfinished"] != m["attempts"]
            or abs(m["delivery_pct"] - 100 * m["completed"] / m["attempts"]) > 1e-7
        ):
            raise ValueError(f"Inconsistent completion accounting for {k}")
    for r in records(args.results / "summary.csv"):
        if r["metric"] in ("delivery_pct", "local_busy_pct", "peak_local_busy_pct") and (
            float(r["mean"]) < 0 or float(r["mean"]) > 100.01
        ):
            raise ValueError(f"Invalid percentage in {r}")
    covers = {p.stem for p in args.figures.glob("*.svg")}
    if not covers or covers != {p.stem for p in args.figures.glob("*.pdf")}:
        raise ValueError("Incomplete figure pairs")
    for name in sorted(covers):
        pdf = (args.figures / f"{name}.pdf").read_bytes()
        art = ET.parse(args.figures / f"{name}.svg").getroot()
        if pdf[:4] != b"%PDF" or abs(float(art.attrib["width"].removesuffix("pt")) - 360) > 0.1:
            raise ValueError(f"Vector format or final width mismatch: {name}")
    print(
        f"{len(expected)} run statuses checked; {sum(d['status'] == 'ok' for d in status.values())} completed gameplay windows."
    )
    print(
        f"{len(covers)} PDF/SVG pairs checked at 127 mm; completion denominators and percentage bounds passed."
    )


if __name__ == "__main__":
    main()
