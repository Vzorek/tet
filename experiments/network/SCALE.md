# Dense crowds

The density sweep places one organiser at (5 m, 5 m) and the other 9, 24, 49 or 99 players uniformly in a 10 m square. Positions stay fixed during observation. The same seed gives each player the same position in every workload and in larger populations. The team assignment follows the Flag Race fixture. The specified density therefore increases with population. Comparing two population sizes estimates their combined effect.

The package and setup are preloaded. During common admission, the organiser awards both teams enough points to unlock the claim input. After admission the devices move to their square, each player picks up a flag, and the simulator runs for a further 10 seconds. Each device must be loaded and active, and every player must have reached the claim threshold before measurement begins. A run that fails preparation has its own acquisition and runner record. See [scenario source](src/scale.inc), [configurations](config/scale.json) and [common runtime](src/main.cpp).

## Workloads

Each observed run has 45 seconds of play and a 10-second drain. Every attempted operation remains in the output, including an action refused by a game guard or one that reaches its deadline. Player actions and organiser awards use the real package. The per-player phase of the first score and of the final claim comes from a dedicated player/seed generator. Inputs have 20 ms resolution.

| Workload | Game inputs during the observed interval |
| --- | --- |
| Idle | No player or organiser input. The prepared game stays active with its normal protocol traffic. |
| Ordinary | From 0 to 40 s, each player scores once per 30 s with a staggered phase. From 40 to just before 44 s, each player submits one finish claim. |
| Heavy | Same stages, with one score per 5 s during the first 40 s. This rate represents repeated interaction at a crowded station. |
| Burst | Every player claims simultaneously at 5 s. |
  
In ordinary, heavy and burst runs the organiser issues one award at 5, 15, 25 and 35 s. For the burst run the first award coincides with all player claims. Scheduled at the same simulated instant, these inputs reach the mesh according to each device's own firmware polling phase. Flag Race allows one team to win. The root journals later valid claims and acknowledges their sequences even when the game guard denies an additional win. The finish-stage request latency thus measures when an organiser's device records an attempt and when the player's outbox receives acknowledgement. A win notification from a different player's claim does not complete it.

## Raw records

- `operations.csv` contains one row per attempted player operation and one row per intended recipient of an organiser award. Times are integer milliseconds since observation began. Empty timestamps indicate unobserved completions at the end of the drain. `admitted` records a locally accepted game input.
- For a score, `sequence` is the writer's team-counter component after scoring. `root_ms` and `completed_ms` record the first sample in which the root held at least that value **for that writer**. A later update from the same writer may cover several scores. Other players' simultaneous updates cannot satisfy the probe.
- For a request, `sequence` is the sender's outbox sequence. `root_ms` records the first sample at which the root processed that sequence; `completed_ms` records the first sample at which that particular sender acknowledged it. For an award, `sequence` identifies the root timeline event and `completed_ms` the first sample at which the given receiver applied it. Qualify operation times by the 20 ms observation interval.
- `window_end_ms` is the absolute cutoff relative to the gameplay baseline. Every run includes the same 10-second drain, so actions issued earlier have a longer opportunity for eventual delivery. Equal-delay comparisons can use an explicit shorter endpoint such as receipt within 1 s from issuance.
- `scale_setup.csv` contains each device's geometry and preconditions. `counters.csv` exposes per-device cumulative counters. Subtract the baseline and exclude the drain when computing average and peak gameplay airtime or frame reception. A one-second peak is the sum of the increments within a single aligned second across the devices. It can miss shorter bursts. The proportion of other devices hearing an offered frame uses `sum(raw_rx)/(sum(offered_frames)*(devices-1))` across the measured interval, subject to frames crossing its boundaries.

The ordinary score cadence follows the existing crowd workload. It represents an assumed gameplay frequency. The high-load condition deliberately exceeds it by a factor of six. In a real field the operational limit may also depend on terrain, antennas, external traffic, game design and radio power.

For interpretation, use the fraction of all issued operations completing within one second and its uncertainty across seeds. An experimental service target of 90% within one second provides a reference for the smallest tested population that falls below it for each workload and kind of operation. This target is an analysis choice. The study has no human-subject estimate for the perceptual acceptability of one second. Distinguish a point estimate below the target from an interval that lies entirely below it.
