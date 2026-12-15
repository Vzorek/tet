"""Re-run the same simulations, saving post-window queue counters and checking every request record."""
import argparse
import csv
import subprocess
from collections import defaultdict
from pathlib import Path
from io import StringIO
from run import FIELDS, merge
p=argparse.ArgumentParser(description=__doc__)
p.add_argument("sim",type=Path)
p.add_argument("reference",type=Path)
p.add_argument("output",type=Path)
a=p.parse_args()
ref=defaultdict(list)
with a.reference.open() as f:
    for r in csv.DictReader(f):
        ref[int(r["block"]),r["topology"],int(r["period_ms"])].append([r[k] for k in FIELDS])
with a.output.open("w") as f:
    writer=csv.writer(f)
    writer.writerow(["block","topology","period_ms","role","mesh_transmitted","egress_dropped","pool_dropped","expired",
                     "duplicates","queued_packets_peak","radio_queue_overflow","accepted_radio_copies"])
    for (block,topology,period),expected in ref.items():
        run=subprocess.run([str(a.sim),str(block),topology,str(period)],text=True,capture_output=True,check=True)
        echo=StringIO()
        merge(run.stdout.splitlines(),csv.writer(echo),block,topology,period,"ns3")
        echo.seek(0)
        if list(csv.reader(echo))!=expected: raise ValueError(f"{block} {topology} {period}: observations changed")
        rows=[r.split()[1:] for r in run.stderr.splitlines() if r.startswith("STATS ")]
        assert len(rows)==3
        writer.writerows([block,topology,period,*r] for r in rows)
print("Matched every original request in",len(ref),"simulated trials")
