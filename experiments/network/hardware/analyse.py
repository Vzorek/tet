"""Summarise independent simulation runs and hardware time blocks, and regenerate both figures."""
import argparse
import csv
import json
from collections import defaultdict
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

def write(path, records):
    with path.open("w") as f:
        writer=csv.DictWriter(f, fieldnames=records[0]); writer.writeheader(); writer.writerows(records)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--datasets",nargs="+",type=Path,required=True)
    parser.add_argument("--out",type=Path,required=True)
    args=parser.parse_args(); args.out.mkdir(exist_ok=True,parents=True)
    groups=defaultdict(list)
    for dataset in args.datasets:
        manifest=json.loads((dataset/"status.json").read_text())
        if len(manifest)!=40 or any(t["status"]!="complete" for t in manifest):
            raise ValueError(f"{dataset}: incomplete run series, see status.json")
        for r in csv.DictReader((dataset/"run.csv").open()):
            groups[r["backend"],r["topology"],int(r["period_ms"]),int(r["block"])].append(r)
    metrics=["request_pct","ack_pct","p50_ms","p90_ms"]
    blocks=[]; cells=defaultdict(list); by_block={}
    for (backend,topology,period,b), obs in sorted(groups.items()):
        rtts=[int(r["rtt_ms"]) for r in obs if r["rtt_ms"]]
        count=len(obs)
        assert count==6000//period and len(set(int(r["seq"]) for r in obs))==count
        nrequest=sum(bool(r["request_ms"]) for r in obs)
        nack2=sum(int(r["ack_by_2s"]) for r in obs)
        row=dict(backend=backend,topology=topology,period_ms=period,block=b,offers=count,
                 requests=nrequest,echoes=len(rtts),echoes_by_2s=nack2,
                 request_pct=nrequest*100/count,ack_pct=nack2*100/count,
                 p50_ms=np.quantile(rtts,.5) if rtts else np.nan,
                 p90_ms=np.quantile(rtts,.9) if rtts else np.nan)
        blocks.append(row); cells[backend,topology,period].append(row)
        by_block[backend,topology,period,b]=row
    by_second=defaultdict(list)
    for (backend,topology,period,b), obs in groups.items():
        first=int(obs[0]["offer_ms"])
        # Use the scheduled offer index; keep actual issue-clock offset as a separate outcome.
        for second in range(6):
            subset=[r for r in obs if int(r["seq"])*period//1000==second]
            rtts=[int(r["rtt_ms"]) for r in subset if r["rtt_ms"]]
            by_second[backend,topology,period,second].append(dict(
                offers=len(subset),echoes=sum(int(r["ack_by_2s"]) for r in subset),
                completed_rtts=rtts,
                max_offer_delay_ms=max(int(r["offer_ms"])-first-int(r["seq"])*period for r in subset)))
    timed=[]
    for (backend,topology,period,second), sample in sorted(by_second.items()):
        rtts=[t for b in sample for t in b["completed_rtts"]]
        timed.append(dict(backend=backend,topology=topology,period_ms=period,scheduled_second=second,
            offers=sum(b["offers"] for b in sample),echoes_by_2s=sum(b["echoes"] for b in sample),
            largest_successful_rtt_ms=max(rtts) if rtts else None,
            largest_offer_delay_ms=max(b["max_offer_delay_ms"] for b in sample)))
    write(args.out/"time-bins.csv",timed)
    write(args.out/"blocks.csv",blocks)
    rng=np.random.default_rng(20261215)
    boot=rng.integers(10,size=(20000,10))
    def summarize(values):
        values=np.asarray(values,dtype=float)
        if len(values)!=10 or not np.isfinite(values).all(): raise ValueError("unidentifiable block metric")
        ci=np.quantile(values[boot].mean(axis=1),[.025,.975])
        return values.mean(),ci[0],ci[1]
    summary=[]; lookup={}; paired=[]
    for (backend,top,period), group in cells.items():
        assert sorted(row["block"] for row in group)==list(range(1,11))
        for metric in metrics:
            mean,lo,hi=summarize([r[metric] for r in group])
            summary.append(dict(backend=backend,topology=top,period_ms=period,metric=metric,mean=mean,lo=lo,hi=hi))
            lookup[backend,top,period,metric]=(mean,lo,hi)
    for backend in sorted(set(k[0] for k in cells)):
        for period in (500,40):
            for metric in metrics:
                delta=[by_block[backend,"relay",period,b][metric] - by_block[backend,"direct",period,b][metric] for b in range(1,11)]
                mean,lo,hi=summarize(delta)
                paired.append(dict(backend=backend,period_ms=period,metric=metric,relay_minus_direct=mean,lo=lo,hi=hi))
    write(args.out/"summary.csv",summary); write(args.out/"paired.csv",paired)
    plt.rcParams.update({"font.family":"cmr10","font.size":8,"axes.formatter.use_mathtext":True,"axes.unicode_minus":False,"svg.fonttype":"path","svg.hashsalt":"tet-mesh-bench","pdf.fonttype":42,
                         "axes.spines.top":False,"axes.spines.right":False,"axes.linewidth":.6})
    fig,axes=plt.subplots(2,1,figsize=(127/25.4,87/25.4),sharex=True)
    order=[("direct",500),("relay",500),("direct",40),("relay",40)]
    for ax,metric,ylabel in zip(axes,["p90_ms","ack_pct"],["90th percentile RTT (ms)","No echo by 2 s (%)"]):
        for backend,marker,color,dx,label in [("ns3","s","#0072B2",-.075,"Schwi / ns-3"),("c3","o","#D55E00",.075,"ESP32-C3")]:
            for x,(top,period) in enumerate(order):
                m,lo,hi=lookup[backend,top,period,metric]
                if metric=="ack_pct": m,lo,hi=100-m,100-hi,100-lo
                artist=ax.errorbar(x+dx,m,yerr=[[max(0,m-lo)],[max(0,hi-m)]],color=color,fmt=marker,
                            markersize=4,capsize=2,linewidth=1,label=(label if x==0 else None),
                            markerfacecolor="white" if backend=="ns3" else color, zorder=3)
                artist.lines[0].set_clip_on(False)
        ax.set_ylabel(ylabel); ax.set_ylim(bottom=0); ax.grid(axis="y",color="#dddddd",linewidth=.4)
    axes[0].legend(loc="upper left",frameon=False,ncol=2)
    axes[1].set_xticks(range(4),["Direct\n2/s","Relay\n2/s","Direct\n25/s","Relay\n25/s"])
    fig.tight_layout(pad=.4)
    for fmt in ("pdf","svg"): fig.savefig(args.out/f"hardware-comparison.{fmt}")
if __name__=="__main__": main()
