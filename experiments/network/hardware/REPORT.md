# Does the simulator reproduce a three-board relay?

On the ESP32-C3 bench, adding a relay increased the mean block-level median round-trip time from 48 to 72 ms at two requests per second. Every exchange completed. At 25 requests per second, the relay completed 94.13% and the 90th percentile among completed exchanges reached 380 ms. The corresponding simulated relay completed 95.40% with a 90th percentile of 422 ms. Both environments captured the load-dependent cost of forwarding through one device. The physical experiment also recorded early losses that the model did not reproduce. [Figure (PDF)](results/hardware-comparison.pdf) · [Figure (SVG)](results/hardware-comparison.svg) · [Summary](results/summary.csv)

## Treatment and measurement

An issuer sends a 32-byte targeted probe to an echoer. Both endpoints take part in Tet's current Disnet mesh with its real duplicate suppression, queues, forwarding limits and firmware poll cadence. The endpoint sends the echo at application delivery. Three ESP32-C3s ran on channel 6 at the bench’s 2 dBm setting. The matched Schwi/ns-3 ESP-NOW simulation used the same application, byte counts, queue configuration and logical receive masks. A low rate of 2 requests/s and a higher rate of 25 requests/s were each sustained for six seconds after three seconds of quiet. Ten simulator seeds and ten hardware temporal blocks each crossed all four conditions. In direct trials data took one traversal each way; in relay trials it took two. The per-request TTL checks verified these counts. [Procedure and revisions](README.md) · [Settings](trial.json) · [Shared probe](probe.hpp)

Each backend offered 3,240 requests in its main series. The issuer accepted all requests into its mesh and the echoer accepted every reply generated for a received request. An echo confirms both legs. RTT uses one device’s monotonic clock and includes local polling delays. All observed echoes arrived within two seconds. Missing echoes remained in the denominator. One-way request receipt and response completion are shown separately below. The initial console setup attempt timed out before issuing any requests. The repeated pilot and all 40 main hardware trials completed. [Board requests](raw/c3/run.csv) · [Simulated requests](raw/sim/run.csv) · [Pilot setup transcript](raw/pilot-c3/transcript.txt)

| Backend | Path | Offers/s | Requests received | Echoes within 2 s | Median RTT, ms | 90th percentile RTT, ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| ESP32-C3 | Direct | 2 | 120/120 | 120/120 | 48 | 48 [42, 54] |
| Schwi/ns-3 | Direct | 2 | 120/120 | 120/120 | 46 | 46 [40, 52] |
| ESP32-C3 | Relay | 2 | 120/120 | 120/120 | 72 | 72 [66, 78] |
| Schwi/ns-3 | Relay | 2 | 120/120 | 120/120 | 66 | 66 [60, 74] |
| ESP32-C3 | Direct | 25 | 1,500/1,500 | 1,500/1,500 | 48 | 48 [42, 54] |
| Schwi/ns-3 | Direct | 25 | 1,500/1,500 | 1,500/1,500 | 46 | 46 [40, 52] |
| ESP32-C3 | Relay | 25 | 1,454/1,500 | 1,412/1,500 | 72 | 380 [307, 424] |
| Schwi/ns-3 | Relay | 25 | 1,452/1,500 | 1,431/1,500 | 66 | 422 [420, 426] |

Latency estimates average the ten within-block percentiles among successful echoes. Brackets give 95% block-bootstrap intervals. Low-load waits are quantised by the device loops. Different loop phases can give different waits between blocks, while the periodic offers within one block repeatedly experience the same wait. At 25/s the paired increase in 90th percentile RTT from introducing the relay was 332 ms [263, 376] on the boards and 376 ms [370, 380] in simulation. The high-load relay two-second completion intervals were 92.80–95.13% and 94.87–95.80%, respectively. [Block values](results/blocks.csv) · [Paired contrasts](results/paired.csv)

## Why the tail grows

A request and its echo each require the relay to forward a 54-byte mesh datagram. At 25 attempts/s, forwarding every leg requires 2,700 B/s of relay service. The real radio forwarding allowance replenishes at 2,000 B/s, with an initial 3,000-byte burst. With all legs delivered promptly, excess demand would consume that burst in roughly 4.3 seconds. With 2 attempts/s, demand is 216 B/s. The limiter accounts in mesh datagram bytes. An airtime estimate would also need the lower-layer headers and timing.

In simulation the relay’s bounded egress queue discarded 68 frames over the high-load trials. Zero frames expired in the mesh and zero overflowed a radio ingress queue. The simulated deadline failures numbered 69. In seed 8, the middle device heard 297 of 298 frames sent by the outer devices, accounting for the remaining failure. Reading these counters after each run preserved every endpoint record across all 40 trials. The conditional 90th percentile for the simulated relay increased by 356 ms as the rate rose, while the median stayed at 66 ms. [Device counters](raw/sim/mesh-counters.csv) · [Reproduction and invariance check](diagnose.py)

Of 250 high-load requests scheduled in the final second across ten trials, 190 returned echoes on hardware and 184 in simulation. The first four seconds gave 978/1,000 on hardware and 1,000/1,000 in simulation. All 22 physical misses in those four seconds came from two blocks. As an example of why delivery and latency belong together, block 9 had the lowest hardware completion (134/150), yet its successful-echo 90th percentile was 94 ms. Most other physical blocks exceeded 400 ms. Earlier losses reduce the subsequent reply load and can shorten the tail among survivors. The board measurements did not identify the cause of the earlier losses. [Within-window counts](results/time-bins.csv) · [Block outcomes](results/blocks.csv)

## Implications and limits

A single relay in this strong-link setting supported occasional acknowledged actions with tens of milliseconds of additional waiting. Under deliberately concentrated traffic, even this three-device topology lost responses and produced waits of several hundred milliseconds. That is relevant to a station that relays messages for several players. The 25/s input is an aggregate stress workload. This isolated probe measures neither the rate of a particular game nor eventual recovery by Tet’s application protocols.

Logical receive masks preserve shared-medium carrier sensing and interference. A genuinely separated outer pair can behave differently. All physical repetitions used three boards at one installation in one session, with role rotation and random treatment order. The physical intervals describe variation among these temporal blocks. Board placement and external RF traffic were unmeasured, the simulator used strong idealised links and fixed-period loops, and the bench used low-power firmware. Agreement here supports using the simulator to examine relay queue pressure under the specified workload. Outdoor propagation range, absolute loss rates in other venues and asymmetric one-way latency remain unvalidated.

Use the figure in the thesis as an empirical check on the relay mechanism. Place the per-block distributions, paired contrasts, by-second counts and queue diagnosis in the appendix. The three original application images were restored after measurement and the flash tool verified each write before the lease ended. [Block estimates](results/blocks.csv) · [Paired contrasts](results/paired.csv) · [Time bins](results/time-bins.csv)
