#!/usr/bin/env python3
"""Replay each run with Schwi's RAM event log and compare bitwise against the main run."""
import csv
import io
import json
import os
import subprocess
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
cfg = json.loads((here / "config.json").read_text())
with (here / "raw.csv").open() as stream:
    raw = list(csv.DictReader(stream))
with (here / "rssi_audit.csv").open("w") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(["rng_run","encoded_bytes","below_minus82_failed","below_minus82_received",
                     "at_or_above_minus82_failed","at_or_above_minus82_received"])
    for run in cfg["runs"]:
        for size in cfg["encoded_bytes"]:
            params = [run, cfg["attempts"], cfg["interval_ms"], size, *cfg["distance_m"]]
            response = subprocess.run([sys.argv[1], *map(str, params)], text=True, capture_output=True,
                                      env={**os.environ, "CALIBRATION_RSSI_AUDIT":"1"}, check=True)
            rows = list(csv.reader(io.StringIO(response.stdout)))
            expected = [list(row.values()) for row in raw if int(row["rng_run"]) == run and int(row["encoded_bytes"]) == size]
            assert rows == expected, f"logging changed outcomes for run {run}, size {size}"
            writer.writerow(next(csv.reader([response.stderr.strip()])))
