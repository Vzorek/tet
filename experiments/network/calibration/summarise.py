#!/usr/bin/env python3
"""Run-level t intervals and an idle 150-byte threshold-graph reference."""
import csv
import json
import math
from collections import defaultdict, deque
from pathlib import Path
from statistics import mean, stdev

from scipy.stats import t

HERE = Path(__file__).resolve().parent
cfg = json.loads((HERE / "config.json").read_text())
with (HERE / "raw.csv").open() as stream:
    series = defaultdict(dict)
    for row in csv.DictReader(stream):
        key = int(row["encoded_bytes"]), float(row["distance_m"])
        run = int(row["rng_run"])
        assert run not in series[key]
        series[key][run] = int(row["received"]) / int(row["sent"])
assert len(series) == len(cfg["encoded_bytes"]) * len(cfg["distance_m"])

with (HERE / "summary.csv").open("w") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(["encoded_bytes","distance_m","runs","attempts_per_run","mean_delivery","ci95_low","ci95_high"])
    for key, runs in sorted(series.items()):
        assert sorted(runs) == cfg["runs"]
        values = list(runs.values())
        avg = mean(values)
        margin = t.ppf(.975, len(values) - 1) * stdev(values) / math.sqrt(len(values))
        writer.writerow([*key, len(values), cfg["attempts"], round(avg, 6), round(max(0, avg-margin),6), round(min(1, avg+margin),6)])

# Discrete observed cutoff, with monotonic interpolation assumed between sampled distances.
qualified = [distance for (size, distance), runs in series.items()
             if size == cfg["reference_bytes"] and mean(runs.values()) >= cfg["reference_probability"]]
threshold = max(qualified)
assert not any(mean(runs.values()) < cfg["reference_probability"] for (size,d), runs in series.items()
               if size == cfg["reference_bytes"] and d < threshold)

def graph(points, label, writer):
    neighbours = {pt: [other for other in points if pt != other and math.dist(pt, other) <= threshold]
                  for pt in points}
    distances = {(0,0): 0}
    queue = deque([(0,0)])
    while queue:
        pt = queue.popleft()
        for other in neighbours[pt]:
            if other not in distances:
                distances[other] = distances[pt] + 1
                queue.append(other)
    assert len(distances) == len(points)
    for x,y in points:
        writer.writerow([label, x, y, round(math.hypot(x,y),6), distances[(x,y)], len(neighbours[(x,y)]),
                         cfg["reference_bytes"],cfg["reference_probability"],threshold])

with (HERE / "reference_graph.csv").open("w") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(["layout","x_m","y_m","root_distance_m","reference_hops","reference_degree",
                     "encoded_bytes","min_delivery_probability","max_qualifying_sampled_distance_m"])
    graph([(12*i,0) for i in range(12)], "line12", writer)
    graph([(12*i,12*j) for i in range(10) for j in range(-2,3)], "grid50", writer)
