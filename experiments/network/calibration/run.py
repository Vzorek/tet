#!/usr/bin/env python3
"""Run the isolated-link pilot or sweep, preserving the per-frame reception bitmap."""
import argparse
import csv
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("binary", type=Path)
parser.add_argument("--pilot", action="store_true")
parser.add_argument("--output", type=Path)
args = parser.parse_args()
binary = args.binary.resolve(strict=True)
config = json.loads((HERE / "config.json").read_text())
output = args.output or HERE / ("pilot.csv" if args.pilot else "raw.csv")
runs = [1] if args.pilot else config["runs"]
sizes = [config["reference_bytes"]] if args.pilot else config["encoded_bytes"]
attempts = 50 if args.pilot else config["attempts"]
with output.open("w", newline="") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(["rng_run","encoded_bytes","distance_m","sent","received","reception_sequence"])
    for run in runs:
        for size in sizes:
            params = [run, attempts, config["interval_ms"], size, *config["distance_m"]]
            response = subprocess.run([binary, *map(str, params)], text=True, capture_output=True, check=True)
            rows = list(csv.reader(response.stdout.splitlines()))
            assert len(rows) == len(config["distance_m"])
            for index, row in enumerate(rows):
                assert tuple(map(int, row[:2])) == (run, size)
                assert float(row[2]) == config["distance_m"][index]
                assert int(row[3]) == attempts == len(row[5])
                assert set(row[5]) <= {"1", "0"} and row[5].count("1") == int(row[4])
            writer.writerows(rows)
            stream.flush()
