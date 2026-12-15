# Tet network performance evaluation

[Read the results](REPORT.md) · [Thesis figures and captions](FIGURES.md) · [Proposed appendix](APPENDIX.md) · [Reproduce the study](REPRODUCE.md)

The evaluation covers 360 production ns-3 runs across 36 configurations. A separate three-board comparison and its matched simulator runs contributed 6,480 request/echo attempts. Simulation runs are statistical units. The hardware uncertainty describes ten temporal blocks on the same three boards.

| Question | Results | Procedure |
| --- | --- | --- |
| Propagation and recovery | [Line and edge-root grid](EXP1-2-RESULTS.md) | [Workload and deadlines](PROPAGATION.md) |
| Adaptive TTL | [Static and moving policy comparisons](EXP1-2-RESULTS.md) | [Mobility and recovery criterion](PROPAGATION.md) |
| Crowd size and gameplay | [Density results](E3-RESULTS.md) | [Rates and populations](SCALE.md) |
| Traffic management | [Factorial results](E4-RESULTS.md) | [Transfer, pause and resume](TRAFFIC.md) |
| Physical comparison | [ESP32-C3 measurements](hardware/REPORT.md) | [Hardware and matching simulation](hardware/README.md) |

## Reproduction and data

The simulation dataset, `network-raw.tar.xz`, contains all 360 production run directories, pilots, worker logs and validation records. The [archive inventory and checksums](datasets/README.md) verify individual files. At 92 MB it is kept outside the repository: put it in `datasets/` first. The [board records](hardware/raw/c3/run.csv) and [matched probe runs](hardware/raw/sim/run.csv) are supplied separately. The expanded simulation files are available under `raw/` in the working copy. From a fresh checkout with the archive in place, extract the archived raw tree once before opening per-run links or rebuilding figures.

```sh
# From experiments/network in a fresh checkout
(cd datasets && sha256sum --check SHA256SUMS)
tar -xJf datasets/network-raw.tar.xz raw/
python3 analysis/summarise.py raw/production results/main
python3 analysis/plot.py raw/production results/main figures/main
```

[Pre-implementation methodology](METHODOLOGY.md) · [Source audit](SOURCE_AUDIT.md) · [Build and local execution](REPRODUCE.md) · [Worker execution](WORKERS.md) · [Measurement dictionary](RADIO_MEASUREMENTS.md) · [Analysis instructions](analysis/README.md) · [Link calibration](calibration/README.md).

The thesis snapshot used to define the evaluation is its `main.typ`, SHA-256 `7d131adeeaf6b1a8bedae7325c0ba6270e4ebdce373e03952f30ad1a0414a7be`. Its PDF is byte-identical to the published draft used in the initial audit. The source specifies a 127 mm text width and 11 pt New Computer Modern.

## Source revisions

| Component | Git commit |
| --- | --- |
| Tet baseline | c191de69fa92327ba6af632ea77b64a59d415300 |
| Bricks, including Disnet and Schwi | f33ea108c066bf7c2a2190baa22d56a2c20baf79 |
| ns-3.44 | 43dce6710b8df69685e3479c1d33a571dda714ea |
| mQuickJS | 7dbcb772e3370951dda120de9ce38a749b5ca6eb |

Build against Tet's Bricks pin. A neighbouring Bricks checkout at another revision changes the transport under test. The additional harness, instrumentation and treatments are supplied in this directory.

## Reading the measurements

For an uplink action, the player creates a request, the root applies a sequence, and the player eventually observes an acknowledgement. Each step has its own denominator and clock. A later successful retry can complete the operation after the original packet was lost. A receiving player's last state can also catch up after missing an intermediate update. Count reception of a specific frame only when that frame is directly observed.

Offered airtime sums the modelled transmission durations of submitted frames across devices. The aggregate can exceed one channel-second per second. A receiver's busy fraction measures the time the receiver sensed the medium or was transmitting or receiving. Report modelled physical distances in metres. A reference graph estimated from isolated-link reception is conditional on the specified frame size, reception threshold and radio model.

A finite window ending before completion produces an unfinished operation. Report that denominator alongside successful latencies. In an outdoor game, a late command, a missing acknowledgement and an unfinished background download have different consequences even if the same number of frames was lost.
