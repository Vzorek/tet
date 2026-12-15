# Dense crowds and game responsiveness

The simultaneous finish-line request was the first condition to miss the study's target of 90% acknowledged within one second. At 25 devices, 92.5% met it (95% interval 90.2–94.9%). At 50 devices, 75.3% did (68.2–82.4%). At 100 devices, 12.9% did (8.6–17.3%), although every player's request eventually received its acknowledgement. This difference matters to an organiser deciding whether all players should press a button together. [Main figure](figures/main/density.pdf) · [Run-level estimates](results/scale/scale_checked_summary.csv)

## Setup and accounting

In each run the organiser occupied the centre of a 10 m square. The other devices had fixed, seed-matched positions. After verifying admission and preparing Flag Race, the simulator observed 45 s of play and 10 s of drain. Idle runs kept background traffic active. During ordinary or heavy play, each player scored every 30 or 5 s, respectively, and players submitted finish claims over four seconds near the end. In the burst condition all players claimed at 5 s. The organiser issued four awards in each active run. Timing uses the real runtime polled every 20 ms. The scored component belongs to the individual player. The request outcome tracks the same request sequence at the root and at the initiating player. [Protocol and definitions](SCALE.md) · [Runtime scenario](src/scale.inc) · Raw runs (`raw/production`)

All 160 runs completed, with ten independent seeds in each of 16 configurations. They included 2,438 ordinary and 14,480 heavy scores, 5,430 claims and 480 awards with 21,720 intended player receptions. All inputs were admitted, all scores reached the root, all claims reached the root and received an acknowledgement, and every intended player applied each award by the end of the drain. Every observed award reception also occurred within one second. Subsequent claims after the first winner can be acknowledged as processed even though the game guard denies an additional win. The pooled counts describe coverage. Each timing or percentage estimate below weights the ten runs equally. Parentheses give 95% Student intervals across runs. [Per-seed accounting](results/scale/scale_checked_runs.csv) · [Independent check](analysis/scale_check.py)

## How performance changed with population

The final two columns report the mean across runs of each run's 90th-percentile delay.

| Devices including organiser | Ordinary scores at root by 1 s | Heavy scores at root by 1 s | Burst claims ACKed by 1 s | Heavy score p90 (s) | Burst ACK p90 (s) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 10 | 100% | 100% | 95.6% | 0.060 | 0.367 |
| 25 | 100% | 99.8% | 92.5% | 0.460 | 0.541 |
| 50 | 99.8% | 95.5% | 75.3% | 0.831 | 1.167 |
| 100 | 92.4% | 57.3% | 12.9% | 1.811 | 3.520 |

At 100 devices, ordinary scoring still met the one-second target (92.4%, interval 90.8–94.0%). Heavy scoring missed it (57.3%, 55.7–58.9%). The seed-paired change was −35.1 percentage points (−37.4 to −32.7). Under heavy play, the score p90 reached 1.81 s (1.76–1.86). At the finish, 83.1% (73.0–93.3%) of ordinary-play claims and 30.8% (19.1–42.6%) of heavy-play claims received acknowledgements within one second. The ordinary estimate straddles the interpretation threshold in its interval. During the simultaneous burst, 77.8% (75.9–79.6%) reached the root within one second but only 12.9% had been acknowledged back to the player. The mean run p90 acknowledgement took 3.52 s (3.29–3.75). Application-level recovery preserved eventual completion in every measured case. [Latency percentiles](figures/main/density-tail.pdf) · [50-device score distributions](figures/main/score-delay-distribution.pdf) · [Paired workload estimates](results/scale/scale_paired_loads.csv)

## What occupied the network

At 100 devices, the 45-second mean offered airtime was 5.15% idle, 77.26% ordinary, 50.07% burst and 100.37% heavy. The corresponding fractions of time that a typical device's PHY spent transmitting, receiving or sensing a busy medium were 4.35%, 39.71%, 14.05% and 61.86%. Aligned one-second peak offered airtime in the burst averaged **703.5%** (692.3–714.8%). That quantity sums airtime demanded by senders, including transmissions that overlap or expire in queues. The quiet remainder of the run lowers its mean. [Airtime and local utilisation](figures/main/density.pdf) · [PHY definitions](RADIO_MEASUREMENTS.md)

The 100-device burst produced 6.05 frame submissions per device per second, of which 5.14 were relays. Uplink frames accounted for 62.2% of offered airtime and acknowledgements for another 19.1%. Across all devices, the ns-3 MAC expired a mean 3,818 frames per run (3,538–4,098). The largest MAC queue reached a mean of 50.8 packets (48.0–53.6). Only 86.0% of submitted frames went on air within the observation window. Across all intended receiver opportunities, 22.3% of on-air frames were decoded. The mesh reported 48.1 egress drops per run (24.9–71.3), zero mesh-lifetime expiries and zero firmware radio-queue overflow. The firmware receive queue's highest sampled depth averaged 17.8 frames (16.1–19.5), with 48 slots available. These separate observations locate pressure in radio contention, reception and the downstream MAC queue. Repeated mesh copies, cumulative acknowledgements and retries still allowed the logical actions to finish. An example run's frame classes and MAC state can be checked directly. 100-device burst raw records (`raw/production/scale-100-burst/1`) · [All-run estimates](results/scale/scale_checked_summary.csv)

Increasing the scoring rate from ordinary to heavy at 100 devices raised total demand despite **fewer** frame submissions per device per second (6.21 to 4.94). The recorded state-carrier frames grew from 189 to 737 encoded bytes on average. Their share of offered airtime grew from 55.3% to 66.3%. Frame counts alone would conceal this additional load. 100-device ordinary records (`raw/production/scale-100-ordinary/1`) · 100-device heavy records (`raw/production/scale-100-heavy/1`) · [Per-class estimates](results/scale/scale_checked_summary.csv)

The one-second target is an experimental choice. This dense, connected layout reveals an operational limit for coordinated actions between the tested populations of 25 and 50 and for heavy scoring between 50 and 100. It cannot identify an exact population cutoff. The square has a fixed area, so population and density change together. Flag Race uses a partial root, and short scoring rounds followed by a finish burst amplify workload differences. Other games, longer sustained loads, spatially separated groups or outdoor interference can change these limits. Use the density figure in the thesis body and keep the latency-distribution and per-seed tables in the appendix. [Main figure SVG](figures/main/density.svg) · [Experimental assumptions](SCALE.md)

From this directory, reproduce the independent checks and all estimates cited here with:

```sh
python3 analysis/scale_check.py raw/production results/scale
```
