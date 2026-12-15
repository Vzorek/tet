#!/usr/bin/env python3
"""Regenerate the calibration summary from raw outcomes, then draw the appendix figure."""
import csv
import subprocess
import sys
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

here = Path(__file__).resolve().parent
subprocess.run([sys.executable, here / "summarise.py"], check=True)
with (here / "summary.csv").open() as stream:
    rows = [r for r in csv.DictReader(stream) if int(r["encoded_bytes"]) == 150]
def values(key):
    return [float(r[key]) for r in rows]

plt.rcParams.update({"font.family":"serif","font.serif":["cmr10","DejaVu Serif"],
                     "axes.formatter.use_mathtext":True,"font.size":9,"axes.labelsize":9,"axes.spines.right":False,
                     "axes.spines.top":False,"axes.linewidth":.65,"pdf.fonttype":42,
                     "svg.fonttype":"path","svg.hashsalt":"tet-network-calibration-v1"})
figure, ax = plt.subplots(figsize=(127/25.4,62/25.4))
figure.subplots_adjust(left=.14,right=.978,bottom=.22,top=.96)
dist = values("distance_m")
prob = values("mean_delivery")
ax.axhline(.5, color=".43", linestyle=(0,(4,3)), linewidth=.75)
ax.text(46,.52,"Reference edge criterion", fontsize=8, ha="right",va="bottom",color=".25")
ax.errorbar(dist,prob,yerr=[[p-lo for p,lo in zip(prob,values("ci95_low"))],
                            [hi-p for hi,p in zip(values("ci95_high"),prob)]],
            marker="o",ms=3,mec="#174463",mew=.7,mfc="white",color="#174463",
            linewidth=1.1,elinewidth=1,capsize=2,clip_on=False)
ax.set(xlim=(0,49),ylim=(0,1),xticks=[0,5,10,15,20,25,30,35,40,45],
       yticks=[0,.25,.5,.75,1], xlabel="Separation (m)",
       ylabel="Single-hop delivery probability")
ax.tick_params(length=3,width=.65)
for ext in ("pdf","svg"):
    figure.savefig(here / f"isolated-link.{ext}", metadata={"Creator":"Tet network evaluation"})
