"""Join runtime actions to first mesh packets and integrate PHY exposures."""

from bisect import bisect_left
from collections import defaultdict
import csv
import numpy as np


def read(path):
    if path.exists():
        with path.open(newline="") as f:
            yield from csv.DictReader(f)


def integer(x):
    return int(x, 0) if isinstance(x, str) and x else 0


def initial_packets(folder, operations):
    if not (folder / "radio_messages.csv").exists():
        return
    msgs = defaultdict(list)
    for r in read(folder / "radio_messages.csv"):
        owner = integer(r.get("owner", ""))
        tag = integer(r["tag"])
        if tag == 82 and r.get("kind") not in (None, "1"):
            continue
        origin = integer(r["origin"])
        first, last = integer(r.get("first", "")), integer(r.get("last", ""))
        key = (tag, origin, integer(r["register_seq"]) if tag == 82 else owner)
        mid = (origin, integer(r["boot"]), integer(r["sequence"]))
        msgs[key].append((float(r["t_ms"]), mid, first, last))
    for values in msgs.values():
        values.sort()
    times = {key: [v[0] for v in group] for key, group in msgs.items()}
    received = {}
    for r in read(folder / "radio_deliveries.csv"):
        key = (integer(r["origin"]), integer(r["boot"]), integer(r["sequence"]), integer(r["node"]))
        value = (float(r["t_ms"]), integer(r["traversals"]))
        if key not in received or value < received[key]:
            received[key] = value
    root_observed = {
        r["id"]: float(r["observed_ms"])
        for r in operations
        if r["kind"] == "request" and r["observed_ms"]
    }
    for r in operations:
        op = r["kind"]
        source, target, seq = int(r["source"]), int(r["target"]), int(r["sequence"])
        issued = float(r["issued_ms"])
        start = issued
        # A first ACK is meaningful after root processing. Capture the first ACK
        # covering the sequence, including an ACK emitted within the polling tick.
        if op == "ack":
            start = max(start, root_observed.get(r["id"], float("inf")) - 20)
        key = {
            "award": (82, 0, int(r["register_seq"])),
            "request": (193, source, source),
            "ack": (194, 0, source),
        }[op]
        got = sent = hops = None
        deadline = float(r["deadline_ms"])
        if int(r["accepted"]) and key in msgs:
            pos = bisect_left(times[key], start)
            for i in range(pos, len(msgs[key])):
                tx, mid, lo, hi = msgs[key][i]
                if tx > deadline:
                    break
                if op == "request" and not lo <= seq <= hi:
                    continue
                if op == "ack" and hi < seq:
                    continue
                sent = tx
                value = received.get((*mid, target))
                if value and value[0] <= deadline:
                    got, hops = value
                break
        yield dict(
            id=r["id"],
            kind=op,
            source=source,
            target=target,
            phase=r["phase"],
            distance_m=float(r["distance_m"]),
            issued_ms=issued,
            first_submit_ms=sent,
            first_receive_ms=got,
            traversals=hops,
            deadline_ms=deadline,
        )


def phy_metrics(folder):
    window = next(read(folder / "window.csv"), None)
    if not window:
        return
    origin, finish = map(float, (window["sim_origin_ms"], window["sim_end_ms"]))
    # Full-second bins alone have a completely specified exposure at a phase boundary.
    phases = [
        (r["phase"], float(r["start_ms"]), float(r["end_ms"])) for r in read(folder / "phases.csv")
    ]
    if not phases:
        caps = defaultdict(list)
        for r in read(folder / "counters.csv"):
            if r["node"] == "0" and r["phase"] != "treatment_start":
                caps[r["phase"]].append(float(r["time_ms"]) + origin)
        ends = sorted((max(v), k) for k, v in caps.items() if max(v) > origin)
        then = origin
        for until, k in ends:
            phases.append((k, then, until))
            then = until
    results = defaultdict(lambda: defaultdict(lambda: defaultdict(float)))
    peaks = defaultdict(lambda: defaultdict(float))
    additive = (
        "original",
        "forwarded",
        "phy_tx",
        "tx_us",
        "rx_us",
        "cca_us",
        "radio_rx",
        "radio_missed",
        "mac_drop",
        "mac_expired",
        "offered_us",
    )
    for r in read(folder / "radio_bins.csv"):
        t = float(r["t_ms"])
        phase = next((name for name, a, b in phases if a <= t and t + 1000 <= min(b, finish)), None)
        if phase is None:
            continue
        node = r["node"]
        v = results[phase][node]
        v["samples"] += 1
        for key in additive:
            v[key] += float(r[key])
        peaks[phase]["mac_queue_peak"] = max(
            peaks[phase]["mac_queue_peak"], float(r["mac_queue_peak"])
        )
        busy = (float(r["tx_us"]) + float(r["rx_us"]) + float(r["cca_us"])) / 1e4
        peaks[phase]["peak_local_busy_pct"] = max(peaks[phase]["peak_local_busy_pct"], busy)
    for phase, nodes in results.items():
        for metric, value in peaks[phase].items():
            yield phase, "phy", "all", metric, value
        for key in additive:
            total = sum(v[key] for v in nodes.values())
            yield phase, "phy", "all", key, total
            if key in ("original", "forwarded", "mac_drop", "mac_expired", "radio_missed"):
                yield phase, "phy", "all", key + "_per_device", total / len(nodes)
        by_device = [
            (v["tx_us"] + v["rx_us"] + v["cca_us"]) / (1e4 * v["samples"]) for v in nodes.values()
        ]
        yield phase, "phy", "all", "local_busy_pct", np.mean(by_device)
        yield phase, "phy", "all", "full_seconds", min(v["samples"] for v in nodes.values())
        ptx = sum(v["phy_tx"] for v in nodes.values())
        if ptx and len(nodes) > 1:
            yield (
                phase,
                "phy",
                "all",
                "raw_receives_per_peer_tx_pct",
                100 * sum(v["radio_rx"] for v in nodes.values()) / (ptx * (len(nodes) - 1)),
            )
