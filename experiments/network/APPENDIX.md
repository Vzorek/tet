# Proposed thesis appendix

## A. Radio model, topology and measurement validation

Use the isolated-link figure to document which links enter the reference graph at the 50% threshold. Put the topology map alongside it when the methods chapter needs to show the edge-root location. The underlying graph and coordinate tables allow the reader to reproduce the mapping from metres to reference graph distance. Show observed traversals only for frames received by the target. [Single-link figure](calibration/isolated-link.pdf) · [Layouts](figures/main/mesh-topologies.pdf) · [Reference graph](calibration/reference_graph.csv) · [Frame and observer definitions](RADIO_MEASUREMENTS.md)

The independent checks matched offered frames, origin/relay classification and airtime across the runtime and radio observers. An optical display observation would add a different endpoint to the latency measurements. [Validation of all 360 runs](validation/production-checks.json) · [Detailed observer equivalence](validation/final-137/checksums.csv) · [Binary, source and library hashes](REVISIONS.json)

## B. First delivery, eventual recovery and TTL sweeps

Include the direction-specific figures and the five-policy table for both static and moving layouts. The 132 m endpoint is eleven links from the root in the reference graph. Its first uplink succeeded for 46.7% of offers, and the successful copies traversed 9.66 links on average. For fixed TTL 3, a small conditional delay omits the many actions that never completed. Present it beside the all-offer completion rate. [Line first frames](figures/main/first-packet-line.pdf) · [Grid first frames](figures/main/first-packet-grid.pdf) · [All policy estimates and recovery denominators](EXP1-2-RESULTS.md) · [Paired policy sweep](results/propagation_paired.csv)

## C. Crowd size, deadlines and queue measurements

Retain the complete 4 × 4 population/workload matrix and the conditional tail figure. The detailed table includes per-class denominators, actual sensed busy time, one-second peak offered airtime, frame sizes, queue occupancy and losses. The score delay distribution counts every offered score and makes the heavy-load tail visible. [Conditional tails](figures/main/density-tail.pdf) · [Score delay distribution](figures/main/score-delay-distribution.pdf) · [Scale tables](results/scale/scale_checked_summary.csv) · [Interpretation](E3-RESULTS.md)

## D. Download speed and competing traffic

Retain all four factor combinations, the lower-load timeline and the class-level queue audit. Include the pairs with the forwarding byte budget disabled. Their coincident trajectories and zero credit deferrals establish that this budget remained inactive under the two tested loads. [Ordinary transfer](figures/main/download-and-pause-ordinary.pdf) · [Paired contrasts](results/production/traffic_paired.csv) · [Class service and backlog](results/traffic_service.csv) · [Detailed traffic report](E4-RESULTS.md)

## E. Physical trial details

Keep per-block results, per-second delivery, role rotation and the receiver-side topology masks together. In the first four seconds of the heavy relay trials, the hardware completed 978/1,000 echoes and ns-3 completed 1,000/1,000. The experiments did not identify a cause for these early board losses. [Hardware report](hardware/REPORT.md) · [Temporal blocks](hardware/results/blocks.csv) · [Within-block counts](hardware/results/time-bins.csv) · [Physical reproduction](hardware/README.md)
