# Propagation and TTL experiments

Every player has the flag-race package before joining. The root creates and starts the game in a compact assembly area. Two awards per team give players the ten points their adapter requires before it will enqueue a win claim. Admission, activation and point checks precede the measurement. The first request that meets the root win precondition wins. Later claims still exercise numbering, the uplink, root processing and acknowledgement. These measurements describe confirmation of a request, irrespective of its game outcome.

The runtime sends all normal background traffic. The experiment selects the effective TTL after preparation. In the fixed policies it overrides the outgoing mesh option on non-neighbourhood sends. The adaptive control uses firmware defaults. This is a per-origin setting and keeps mesh forwarding and duplicate suppression active. Player input order comes from a seeded generator independent of radio draws. It yields one uniformly shuffled round of all player indices and reshuffles for each subsequent round, with the same sequence in every policy. A root award and a claim falling on the same simulated second are posted at that same time, award first. The clock of the driver, including operation issue and deadline, is simulated time.

## Geometries and timings

The static line contains 12 devices, with the root at one end. The grid contains 50 devices at ten columns and five rows. Its root occupies the middle row of the first column. Both use a 12 m step and the 20 dBm, log-distance exponent 4.7, Nakagami m=1 radio. The node radios have individual poll phases within the 20 ms firmware loop. After admission the driver moves each device to its stationary site. The initial seconds therefore include the response to leaving assembly. The calibration files give the independently measured distance-to-reception relationship and the evaluation's reference adjacency criterion. A link below that criterion can still carry a frame.

In the 150 s propagation run, one player presses claim each second and the organiser awards every 20 s during the first 100 s. The remaining 50 s provide equal follow-up for every issued action. The 600 s static TTL comparison uses the same line. During the first 540 s one player presses claim every four seconds and the organiser awards every 40 s. There is 60 s of follow-up. The mobile comparison uses the same inputs and the same 12 devices over 2,040 s.

| Mobile phase | Time since preparation (s) | Positions |
|---|---:|---|
| gather | 0–480 | Players on a 2.4 m radius circle around the root |
| walk_out | 480–600 | Players walk towards their line positions |
| spread | 600–1,080 | Players on a 132 m line with 12 m spacing |
| walk_back | 1,080–1,200 | Players return to assembly |
| return | 1,200–2,040 | Players at their assembly positions |

Positions during walking update by linear interpolation at 1 s intervals. The root remains at the origin. Movement is deterministic across seeds and treatments. The outer player travels about 130 m in two minutes. Eight minutes at assembly permit eight downward probes after the default start at ten. Fourteen minutes at return permit fourteen decreases if the controller reached sixteen. The last minute has no additional inputs. Shortened pilot runs scale the phase lengths in proportion and provide at most one third of the run as follow-up. They check instrumentation and run cost.

## Outcomes and data dictionary

Each issued award contributes an opportunity per target. Each claim contributes a root-processing and a round-trip confirmation opportunity. Blank observation times include missed deadlines. Rejected actions stay in the denominator of offered application actions. At the end of each 20 ms poll interval the driver checks the chronological count of applied timeline events at the player, the last handled request sequence at the root, and the acknowledged outbox sequence at the player. These timestamps are upper bounds with up to 20 ms observation granularity. Latency is conditional on completion and uses simulated elapsed time from input. Observers in the mesh path record individual frame identities and first reception, with independent frame timestamps.

| File/column | Definition |
|---|---|
| operations.csv id, kind | One ID for an award across all targets or for a player request and its ack. Kinds are award, request and ack. |
| source, target | Device indices, root 0. For a round trip both endpoints are the originating player. |
| phase, distance_m | Phase and Euclidean player-to-root distance at issue. |
| issued_ms, observed_ms, deadline_ms | Absolute simulated clock. Blank observation if rejected or unfinished within its individual follow-up. |
| accepted, sequence | Actual input acceptance and sequence of its timeline event or outbox request. A rejected operation has sequence zero. |
| register_seq | Root register revision produced by an accepted award. |
| phases.csv | Each phase's start inclusive and end exclusive on the absolute simulated clock. |
| locations.csv | Device positions at start and at every change, in metres relative to the root. |
| counters.csv | Runtime and radio counters sampled every second. Subtract the initial per-device row before calculating measured traffic. |
| window.csv | Absolute origin and end. Add the origin to elapsed counters timestamps to join them to operations. |

For a player request, match source and sequence to the first original uplink frame whose first-to-last range includes that request. For an award, match the originating root's first register frame carrying that revision. A first-frame arrival is the target's accepted mesh delivery of the same (origin, boot, sequence). The separate application observer includes repairs, retries or later registers carrying the original event. When transmissions are batched, one frame may serve multiple operation opportunities. Source-originated retries create new mesh sequence numbers. Mesh forwards preserve the mesh identity. Raw on-air traversals derive from the decrease in the initial TTL on hardware-cost-one radio links.

For mobility, the operational recovery measure starts when walking ends. The outer third of players are ranked by intended spread position. Recovery occurs at the latest acknowledgement completing three consecutive such probes issued in the stationary phase, each confirmed within two seconds. A failed or rejected probe breaks the streak. Runs with no qualifying triple before the phase ends remain censored. Two seconds is an explicit interactive target for this evaluation. It has not been validated by a user study. Report the sample of probes and the censoring proportion alongside timing.

Run the supplementary site and on-air frame analysis from the repository root after combining the two worker shards:

```sh
python3 -B experiments/network/analysis/propagation_supplement.py \
    experiments/network/raw/production experiments/network/results
```

The program verifies that every observed acknowledgement follows root processing and that the paired treatments received identical offered inputs. It produces run-level estimates, matched policy differences and pointwise 95% Student intervals over independent seeds. Distance strata use the calibrated graph. Near and far each include four of the eleven players in the line study, with stable identities through mobility. Uplink pure retries carry only earlier event numbers; a mixed retry frame includes both earlier and new event numbers. Each retry creates a new mesh origin frame. Relay copies add no new request sequence.
