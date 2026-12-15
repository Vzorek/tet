#!/usr/bin/env python3
"""Verify the frozen campaign's identities, required raw files, and host assignments."""
import argparse
from collections import Counter
import csv
from datetime import datetime
import hashlib
import json
from pathlib import Path

HERE=Path(__file__).resolve().parents[1]
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw",type=Path,default=HERE/"raw/production")
    parser.add_argument("--out",type=Path,default=HERE/"results")
    parser.add_argument("--seeds",type=int,default=10)
    args=parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    artifact=json.loads((args.raw/"artifact-sha256.json").read_text())
    configs={}
    for family in ["propagation","ttl","scale","traffic"]:
        path=HERE/"config"/(family+".json")
        if hashlib.sha256(path.read_bytes()).hexdigest()!=artifact["config/"+path.name]:
            raise RuntimeError(f"deployed versus local configuration differs: {path.name}")
        configs.update({row["id"]:(family,row["args"]) for row in json.loads(path.read_text())})
    expected={(c,s) for c in configs for s in range(1,args.seeds+1)}
    seen=set()
    rows=[]
    for f in sorted(args.raw.glob("*/*/status.json")):
        row=json.loads(f.read_text())
        key=(row["case"],row["seed"])
        if key in seen or key not in expected: raise RuntimeError(f"unexpected trial {f}")
        seen.add(key)
        case,seed=key
        family,argv=configs[case]
        if (row["arguments"]!=argv or row["binary_sha256"]!=artifact["tet_network_eval"] or
            row["package_sha256"]!=artifact["packages/flag-race/package.bin"]):
            raise RuntimeError(f"deployed inputs differ: {f}")
        if row["status"]=="running": raise RuntimeError(f"incomplete {f}")
        if row["status"]=="ok":
            required=["acquisition.csv","window.csv","counters.csv","radio_messages.csv","radio_deliveries.csv",
                      "radio_bins.csv","radio_classes.csv","traffic_operations.csv" if family=="traffic" else "operations.csv"]
            if any(not (f.parent/name).is_file() or (f.parent/name).stat().st_size==0 for name in required):
                raise RuntimeError(f"missing measurement table: {f.parent}")
        rows.append(dict(family=family,case=case,seed=seed,hostname=row["hostname"],
                         status=row["status"],wall_seconds=row["wall_seconds"],started_utc=row["started_utc"],
                         finished_utc=row["finished_utc"]))
    if seen!=expected: raise RuntimeError(f"missing {sorted(expected-seen)}")
    rows.sort(key=lambda v:(v["case"],v["seed"]))
    with (args.out/"campaign_execution.csv").open("w") as out:
        writer=csv.DictWriter(out,fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    start=min(datetime.fromisoformat(r["started_utc"]) for r in rows)
    finish=max(datetime.fromisoformat(r["finished_utc"]) for r in rows)
    summary=dict(binary_sha256=artifact["tet_network_eval"],package_sha256=artifact["packages/flag-race/package.bin"],
                 trials=len(rows),cases=len(configs),runs_per_case=args.seeds,started_utc=start.isoformat(),
                 finished_utc=finish.isoformat(),campaign_wall_seconds=(finish-start).total_seconds(),
                 summed_process_wall_seconds=round(sum(r["wall_seconds"] for r in rows),3),
                 statuses=Counter(r["status"] for r in rows),hosts=Counter(r["hostname"] for r in rows),
                 families=Counter(r["family"] for r in rows))
    (args.out/"campaign_execution.json").write_text(json.dumps(summary,indent=2,sort_keys=True)+"\n")
    print(json.dumps(summary,sort_keys=True))

if __name__=="__main__":
    main()
