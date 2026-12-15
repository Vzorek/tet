#!/usr/bin/env python3
"""Collect finished paired cases from the workers without transferring active or duplicate trials."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import tarfile
import tempfile
from workers import HERE, worker

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", nargs="+", required=True, help="the workers, as given to workers.py")
    parser.add_argument("--tag", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--config", nargs="+", required=True)
    parser.add_argument("--seeds", default=10, type=int, help="first N consecutive seeds starting at 1")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-z0-9-]+",args.tag) or args.seeds < 2:
        parser.error("invalid tag or seed count")
    remote = "/tmp/tet-network-" + args.tag
    hosts = args.host
    script = """from pathlib import Path
import json
ss={}
for f in Path("raw").glob("*/*/status.json"):
    row=json.loads(f.read_text())
    ss.setdefault(row["case"],{})[row["seed"]]=row["status"]
print(json.dumps(ss))
"""
    states = {}
    for host in hosts:
        states[host] = json.loads(worker(host, f"cd {remote} && python3 -", input=script,
                                         text=True,capture_output=True).stdout)
    cases = [item["id"] for cfg in args.config
             for item in json.loads((HERE / "config" / (cfg + ".json")).read_text())]
    dest = args.out.resolve()
    dest.mkdir(parents=True, exist_ok=True)
    new = []
    incomplete = []
    for case in cases:
        seeds = {str(i) for i in range(1,args.seeds+1)}
        done = set()
        for host in hosts:
            rows = states[host].get(case, {})
            if set(rows) & done:
                raise RuntimeError(f"duplicate workers for {case}")
            done.update(seed for seed, state in rows.items() if state != "running")
        if done != seeds:
            incomplete.append((case,len(done)))
        elif not all((dest / case / seed / "status.json").exists() for seed in seeds):
            new.append(case)
    if new:
        for host in hosts:
            with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
                tmp = Path(tmp)
                archive = tmp / "part.tar.gz"
                with archive.open("wb") as stream:
                    command = ["tar","-czf","-","-C",remote,"artifact-sha256.json",
                               *["raw/" + case for case in new]]
                    worker(host, shlex.join(command), stdout=stream)
                with tarfile.open(archive, "r:gz") as tf:
                    tf.extractall(tmp / "contents", filter="data")
                hashfile = tmp / "contents/artifact-sha256.json"
                previous = dest / "artifact-sha256.json"
                if previous.exists() and previous.read_bytes() != hashfile.read_bytes():
                    raise RuntimeError("deployments differ")
                if not previous.exists(): shutil.copyfile(hashfile,previous)
                hashes=json.loads(hashfile.read_text())
                for case in new:
                    (dest / case).mkdir(exist_ok=True)
                    for trial in (tmp / "contents/raw" / case).iterdir():
                        row = json.loads((trial / "status.json").read_text())
                        if row["hostname"].split(".")[0] != host.split("@")[-1].split(".")[0] or row["case"] != case or str(row["seed"]) != trial.name:
                            raise RuntimeError(f"unexpected identity in {trial}")
                        if row["status"]=="running" or row["binary_sha256"] != hashes["tet_network_eval"]:
                            raise RuntimeError(f"incomplete or mismatched trial {trial}")
                        out = dest / case / trial.name
                        if out.exists():
                            if (trial/"status.json").read_bytes() != (out/"status.json").read_bytes():
                                raise RuntimeError(f"conflicting duplicate {out}")
                        else:
                            trial.rename(out)
        print("collected",*new)
    print("still running or queued",incomplete)
    print("terminal trials",sum(1 for c in cases for f in (dest/c).glob("*/status.json")),
          "expected",len(cases)*args.seeds)

if __name__=="__main__":
    main()
