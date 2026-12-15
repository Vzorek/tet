# Isolated single-hop calibration

The line and grid experiments use a 12 m station spacing. This calibration determines which neighbours commonly hear a single transmission when the medium is idle. It supports a reference graph for interpreting the application experiments. It also measures how frequently frames cross longer physical distances.

## Protocol

One transmitter broadcasts with Schwi's ns-3 ESP-NOW v2 MAC on channel 1, 802.11b at 1 Mbit/s, long preamble, 20 dBm transmit power, a 7 dB receiver noise figure and −101 dBm nominal sensitivity. The log-distance model uses the free-space reference loss at 1 m and exponent 4.7. Nakagami fading has shape parameter 1 at all distances. The 18 receivers are silent. All receivers hear the same source frame when their individually simulated links allow it. Devices and receiver positions remain fixed for each run.

The pinned Disnet encoder writes a valid TTL-1 neighbourhood datagram with no final targets, a 16-byte mesh header, a unique sequence number and a synthetic payload. Each run uses one complete encoded length, 42, 150 or 1,000 bytes. These sizes probe sensitivity to length. The backend adds the genuine ESP-NOW and MAC framing. No application or relay traffic is present. This experiment evaluates a radio link separately from the end-to-end Tet runtime experiments.

Each run sends its first frame at 1 s and then sends one frame every 30 ms, for 500 independent transmission attempts per distance. The terminal observation is one second after the last interval expires. Each encoded size runs in a fresh process with Schwi seed 202612 (ns-3 seed 202613) and ns-3 run numbers 1 through 10. Run numbers identify independent replications. Frame sizes share the same run and receiver arrangement for paired comparison. The radio configuration and workload are fixed across all ten runs. A 50-frame pilot is retained separately and excluded from the final analysis. See [configuration](config.json), [source](isolated_link.cpp) and [full run-level outcomes](raw.csv).

## Results

For the reference length of 150 bytes, an axial neighbour at 12 m received 92.38% of isolated transmissions (95% interval 91.49–93.27%). A diagonal neighbour at 16.97 m received 67.94% (66.81–69.07%). A station two axial steps away at 24 m still received 13.24% (12.24–14.24%). At 30 m, 17 of 5,000 attempts arrived, or 0.34% (0.19–0.49%). No 150-byte frames arrived at 33.94, 36 or 48 m in these runs. With Rayleigh fading, finite observations give no hard disconnection radius. [Run-level estimates](summary.csv)

The reference graph joins stations whose mean isolated 150-byte reception probability reaches 50%. The outermost qualifying sampled distance was 19 m (52.16%, 50.56–53.76%). At 20 m the mean was 42.90% (40.96–44.84%). The adjacent, diagonal and two-step distances were all explicitly sampled. On the 10 × 5 grid with a central edge root, the resulting graph includes horizontal, vertical and diagonal neighbours. On the 12-node line it includes adjacent stations. Outlying direct receptions, packet suppression, congestion and queueing allow actual traversals to differ from these shortest paths. The node-indexed reference is supplied by physical coordinate. [Reference graph](reference_graph.csv)

The reception bitmaps for the three sizes matched throughout the paired sweep. A diagnostic replay with Schwi's RAM event logging enabled compared every outcome to the model's default −82 dBm minimum RSSI for preamble detection. Of 270,000 frame–receiver opportunities across sizes, all 116,808 above or at that threshold succeeded and all 153,192 below it failed. Enabling logging preserved every original bitmap. The channel assigns one receive power per frame. Isolated receptions in these runs were fully explained by preamble detection, before payload length could distinguish them. Simultaneous traffic introduces collisions and longer periods of exposure to interference. [Audit script](check_size.py) · [Threshold audit](rssi_audit.csv)

The backend sets the channel, PHY and preamble detector in Bricks `schwi/src/ns3_radio.cpp`. ns-3.44 defines the default detection threshold in `src/wifi/model/threshold-preamble-detection-model.cc`, the once-per-frame receive power in `src/wifi/model/yans-wifi-channel.cc` and the 1 Mbit/s payload success model in `src/wifi/model/non-ht/dsss-error-rate-model.cc`. The chosen propagation parameters describe a modelled outdoor game environment. No outdoor radio-range measurements were used to fit them here.

## Appendix figure

Suggested caption. **Single-hop reception in the simulated field (127 mm figure width).** Each point shows the mean fraction of isolated 150-byte Disnet frames received at the specified distance. Error bars give two-sided 95% Student-t intervals across ten independent ns-3 runs, each with 500 transmissions. The dashed line marks the 50% criterion for a reference edge. Of the sampled distances, 19 m was the largest to qualify. Points at zero or one can have zero observed between-run variation. [PDF](isolated-link.pdf) · [SVG](isolated-link.svg) · [Raw measurements](raw.csv) · [Figure script](plot.py)

## Reproduction

Use the revisions listed in the [evaluation README](../README.md). Set `BRICKS_ROOT` to the clean pinned Bricks source checkout, and `NS3_PREFIX` to the ns-3.44 install prefix. The calculation uses Python 3, SciPy and Matplotlib with its bundled Computer Modern Roman font (cmr10). The plot is 127 × 62 mm to fit the published thesis text width. For example, from this directory:

```sh
cmake -S . -B /tmp/tet-network-link-calibration-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBRICKS_ROOT="$BRICKS_ROOT" -DCMAKE_PREFIX_PATH="$NS3_PREFIX"
cmake --build /tmp/tet-network-link-calibration-build -j2
python3 run.py /tmp/tet-network-link-calibration-build/isolated_link --pilot
python3 run.py /tmp/tet-network-link-calibration-build/isolated_link
python3 check_size.py /tmp/tet-network-link-calibration-build/isolated_link
python3 plot.py
```

[Raw data](raw.csv) contain one row per run, encoded length and receiver distance. The final field is a string of 500 characters, one per scheduled sequence, with 1 for reception and 0 for an undelivered frame. [Pilot data](pilot.csv) use the same schema with 50 positions. The 18 distances within a run share a transmitter and random run. Each confidence interval uses ten per-run fractions as its observations. The limits are clipped to [0,1] and are pointwise across distances. At the observed boundaries a collapsed t interval reflects a lack of between-run variation.
