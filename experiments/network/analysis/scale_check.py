#!/usr/bin/env python3
"""Check event accounting and produce per-run/seed-level crowd service summaries."""
import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path
from statistics import mean, stdev
from scipy.stats import t as student_t
import numpy as np


def read(path):
    with path.open(newline="") as f:
        return list(csv.DictReader(f))


def write(path, records, fields):
    with path.open("w", newline="") as f:
        dest = csv.DictWriter(f, fieldnames=fields)
        dest.writeheader()
        dest.writerows(records)


def verify(directory):
    cfg = {r["key"]: r["value"] for r in read(directory / "config.csv")}
    if cfg["scenario"] != "scale":
        return None
    load = cfg["load"]
    n, seed = int(cfg["devices"]), int(cfg["seed"])
    setup = read(directory / "scale_setup.csv")
    if len(setup) != n or not all(int(x["ready"]) for x in setup):
        raise ValueError(f"{directory} has incomplete preparation")
    window, drain = int(setup[0]["window_ms"]), int(setup[0]["drain_ms"])
    ops = read(directory / "operations.csv")
    groups = defaultdict(list)
    for op in ops:
        k, issued = op["kind"], int(op["issue_ms"])
        if not (0 <= issued < window and int(op["window_end_ms"]) == window + drain):
            raise ValueError(f"{directory} invalid operation horizon {op}")
        times = []
        for field in ("root_ms", "completed_ms"):
            if op[field] == "":
                times.append(None)
            else:
                ts = int(op[field])
                if not (issued <= ts <= window + drain) or int(op["admitted"]) != 1:
                    raise ValueError(f"{directory} invalid completion {op}")
                times.append(ts - issued)
        root, end = times
        if k == "request" and end is not None and (root is None or end < root):
            raise ValueError(f"{directory} acknowledgement precedes root {op}")
        if k == "request":
            groups["request"].append(root)
            groups["ack"].append(end)
        else:
            groups[k].append(end)
    if load == "idle" and ops:
        raise ValueError(f"{directory} unexpected idle inputs")
    if load != "idle":
        counts = Counter(r["kind"] for r in ops)
        expected_awards = len(range(5000, window, 10000)) * (n - 1)
        if counts["request"] != n-1 or counts["award"] != expected_awards:
            raise ValueError(f"{directory} missing participants/organiser inputs {counts}")
        if load == "burst" and any(int(r["issue_ms"]) != 5000 for r in ops if r["kind"] == "request"):
            raise ValueError(f"{directory} staggered burst")
        if load == "heavy" and window == 45_000 and counts["score"] != 8 * (n-1):
            raise ValueError(f"{directory} wrong heavy score count {counts}")
    # Cumulative one-second samples. Check each node individually before differencing.
    raw = read(directory / "counters.csv")
    obs = defaultdict(dict)
    for r in raw:
        ms, dev = int(r["time_ms"]), int(r["node"])
        if dev in obs[ms]:
            raise ValueError(f"{directory} duplicate counter")
        obs[ms][dev] = r
    if sorted(obs) != list(range(0, window + drain + 1, 1000)) or any(len(d) != n for d in obs.values()):
        raise ValueError(f"{directory} incomplete exposure")
    metrics = {}
    for kind in ("award","score","request"):
        subset = [r for r in ops if r["kind"] == kind]
        if subset:
            metrics[kind+"_locally_refused"] = sum(int(r["admitted"]) == 0 for r in subset)
            if kind == "award":
                metrics["award_issued"] = len(set(int(r["issue_ms"]) for r in subset))
    deltas = {}
    for key in ("offered_us","offered_frames","local","forwarded","raw_rx","dropped_radio","dropped_pool","dropped_egress","dropped_expiry"):
        prev = sum(float(r[key]) for r in obs[0].values())
        per_sec = []
        for ms in range(1000, window+1, 1000):
            cur = sum(float(r[key]) for r in obs[ms].values())
            if cur < prev:
                raise ValueError(f"{directory} counter {key} fell at {ms}")
            per_sec.append(cur-prev)
            prev = cur
        deltas[key] = sum(per_sec)
        if key == "offered_us":
            metrics["offered_pct"] = mean(per_sec) / 10000
            metrics["peak_offered_pct"] = max(per_sec) / 10000
    if deltas["local"] + deltas["forwarded"] != deltas["offered_frames"]:
        raise ValueError(f"{directory} offered frame accounting mismatch")
    metrics.update({k:v for k,v in deltas.items() if k.startswith("dropped_")})
    metrics["potential_receptions_pct"] = 100*deltas["raw_rx"] / ((n-1)*deltas["offered_frames"]) if deltas["offered_frames"] else None
    metrics["frames_s_per_device"] = deltas["offered_frames"] * 1000/(window*n)
    metrics["forwards_s_per_device"] = deltas["forwarded"] * 1000/(window*n)
    for key in ("queued_mesh", "queued_mesh_bytes", "queued_radio"):
        if key in raw[0]:
            metrics["max_sampled_"+key] = max(int(r[key]) for ms, nodes in obs.items() if 0 < ms <= window for r in nodes.values())
    if (directory / "radio_bins.csv").exists():
        sim_start = int(setup[0]["window_start_sim_ms"])
        if sim_start % 1000:
            raise ValueError(f"{directory} gameplay bins do not align with simulator seconds")
        bins = [r for r in read(directory / "radio_bins.csv") if sim_start <= int(r["t_ms"]) < sim_start+window]
        observed = [r for r in bins if r["tx_us"]]
        if len(observed) != n * (window // 1000):
            raise ValueError(f"{directory} incomplete PHY trace exposure {len(observed)}")
        metrics["over_devices_mean_busy_pct"] = sum(sum(float(r[k]) for k in ("tx_us","rx_us","cca_us")) for r in observed) / (window*10*n)
        sent = sum(int(r["phy_tx"]) for r in observed)
        good = sum(int(r["radio_rx"]) for r in observed)
        if sent and deltas["offered_frames"]:
            metrics["receiver_decode_pct_of_phy_tx"] = 100 * good / ((n-1) * sent)
            metrics["phy_tx_pct_of_offered"] = 100 * sent / deltas["offered_frames"]
        metrics["mac_queue_peak"] = max(int(r["mac_queue_peak"]) for r in observed)
        metrics["mac_expired"] = sum(int(r["mac_expired"]) for r in observed)
        metrics["mac_drop"] = sum(int(r["mac_drop"]) for r in observed)
        classes = defaultdict(Counter)
        for row in read(directory / "radio_classes.csv"):
            if sim_start <= int(row["t_ms"]) < sim_start+window:
                for key in ("bytes", "original", "forwarded", "offered_us"):
                    classes[int(row["tag"])][key] += int(row[key])
        class_frames = sum(c["original"] + c["forwarded"] for c in classes.values())
        if abs(class_frames - deltas["offered_frames"]) > 0.01 * max(1,class_frames):
            raise ValueError(f"{directory} class/firmware window totals disagree")
        class_air = sum(c["offered_us"] for c in classes.values())
        for name,tag in (("state",192),("uplink",193),("acknowledgement",194)):
            c = classes[tag]
            if class_air: metrics[name+"_share_of_offered_pct"] = 100*c["offered_us"]/class_air
            if c["original"] + c["forwarded"]: metrics[name+"_bytes_per_frame"] = c["bytes"]/(c["original"]+c["forwarded"])

    for k, latencies in groups.items():
        finished = [v for v in latencies if v is not None]
        metrics[k + "_n"] = len(latencies)
        metrics[k + "_unfinished"] = len(latencies)-len(finished)
        metrics[k + "_within_1s_pct"] = 100 * sum(v<=1000 for v in finished) / len(latencies)
        if finished:
            metrics[k+"_p90_ms"] = float(np.quantile(finished, 0.9))
    return [(n,load,seed,key,value) for key,value in metrics.items() if value is not None]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("raw", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    records, failures = [], []
    for cfg in sorted(args.raw.rglob("config.csv")):
        d=cfg.parent
        source = {r["key"]: r["value"] for r in read(cfg)}
        if source.get("scenario") != "scale":
            continue
        if not (d/"operations.csv").exists():
            failures.append(str(d.relative_to(args.raw)))
            continue
        records.extend(verify(d))
    seen=set()
    grouped = defaultdict(list)
    for n,load,seed,k,y in records:
        if (n,load,seed,k) in seen:
            raise ValueError(f"duplicate produced run {n,load,seed,k}")
        seen.add((n,load,seed,k))
        grouped[(n,load,k)].append(y)
    fields = ["devices","load","seed","metric","value"]
    write(args.out/"scale_checked_runs.csv",[dict(zip(fields,r)) for r in records],fields)
    summary=[]
    for (n,load,k),vals in sorted(grouped.items()):
        avg = mean(vals)
        half = student_t.ppf(0.975,len(vals)-1) * stdev(vals)/len(vals)**0.5 if len(vals)>1 else None
        summary.append(dict(devices=n,load=load,metric=k,runs=len(vals),mean=avg,
                            lo95=avg-half if half is not None else "",hi95=avg+half if half is not None else ""))
    write(args.out/"scale_checked_summary.csv",summary,["devices","load","metric","runs","mean","lo95","hi95"])
    population_metrics=defaultdict(lambda: defaultdict(dict))
    for n,load,seed,k,y in records:
        population_metrics[(n,k)][load][seed] = y
    contrasts=[]
    for (n,k), loads in sorted(population_metrics.items()):
        for lhs,rhs in (("heavy","ordinary"),("burst","ordinary"),("ordinary","idle")):
            both = sorted(loads[lhs].keys() & loads[rhs].keys())
            if not both: continue
            delta = [loads[lhs][i]-loads[rhs][i] for i in both]
            avg=mean(delta)
            half=student_t.ppf(0.975,len(delta)-1)*stdev(delta)/(len(delta)**0.5) if len(delta)>1 else None
            contrasts.append(dict(devices=n,metric=k,left=lhs,right=rhs,pairs=len(delta),difference=avg,
                                  lo95=avg-half if half is not None else "",hi95=avg+half if half is not None else ""))
    write(args.out/"scale_paired_loads.csv",contrasts,["devices","metric","left","right","pairs","difference","lo95","hi95"])
    (args.out/"scale_incomplete_runs.json").write_text(json.dumps(failures,indent=2)+"\n")
    print(f"{len(seen)} verified run estimates; {len(failures)} incomplete runs")


if __name__ == "__main__":
    main()
